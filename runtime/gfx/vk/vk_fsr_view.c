// FidelityFX owns one temporal history per camera until the last submission referencing it completes.
#include <float.h>
#include <stdlib.h>
#include "vk_fsr_internal.h"

typedef struct {
    ViewRetired retired;
    FsrContext context;
    VkExtent2D render, output;
    unsigned flags;
    int finished;
    bool reset, abandoned;
    char error[FSR_ERROR_SIZE];
} FsrCamera;
static ViewRetired *retired;
// The replay thread owns both pointers. Only the worker writes context, error and finished until joined.
static FsrCamera *building;
static PlatThread *builder;

static bool equal(VkExtent2D a, VkExtent2D b) { return a.width == b.width && a.height == b.height; }

static bool mask(const ViewSurface *s, VkExtent2D render, VkImage output) {
    return !s->image || (s->format == VK_FORMAT_R8_UNORM && s->image != output &&
                         vk_view_whole(s, render, VK_IMAGE_ASPECT_COLOR_BIT));
}

// doc: docs/dev/reference/vk-backend.md#fidelityfx-vulkan
static int accepts(const ViewInput *v) {
    if (!vk_fsr_ready() || !v->submission) return 0;
    VkExtent2D render = v->color.rect.extent;
    VkImage dst = v->output.image;
    bool color_ok = v->domain == VIEW_LINEAR ? v->color.format == VK_FORMAT_R16G16B16A16_SFLOAT :
                    v->perceptual_srgb && (v->color.format == VK_FORMAT_R8G8B8A8_UNORM ||
                                            v->color.format == VK_FORMAT_R16G16B16A16_SFLOAT);
    VkFormat output = vk_fsr_output_format() == VK_FORMAT_R32G32B32A32_SFLOAT ?
                      VK_FORMAT_R32G32B32A32_SFLOAT : v->color.format;
    return color_ok && v->output.format == output &&
           vk_view_whole(&v->color, render, VK_IMAGE_ASPECT_COLOR_BIT) &&
           vk_view_whole(&v->depth, render, VK_IMAGE_ASPECT_DEPTH_BIT) && v->depth.format == VK_FORMAT_D32_SFLOAT &&
           vk_view_whole(&v->motion, render, VK_IMAGE_ASPECT_COLOR_BIT) &&
           (v->motion.format == VK_FORMAT_R16G16_SFLOAT || v->motion.format == VK_FORMAT_R32G32_SFLOAT) &&
           vk_view_whole(&v->output, v->output.rect.extent, VK_IMAGE_ASPECT_COLOR_BIT) &&
           dst != v->color.image && dst != v->depth.image && dst != v->motion.image &&
           (v->exposure_mode == VIEW_AUTO_EXPOSURE ||
            (vk_view_whole(&v->exposure, (VkExtent2D){1, 1}, VK_IMAGE_ASPECT_COLOR_BIT) &&
             v->exposure.format == VK_FORMAT_R32_SFLOAT && v->exposure.image != dst)) &&
           mask(&v->reactive, render, dst) && mask(&v->transparency, render, dst);
}

static FsrCamera *new_camera(VkExtent2D render, VkExtent2D output, unsigned flags) {
    FsrCamera *camera = calloc(1, sizeof *camera);
    if (camera) {
        camera->reset = true;
        camera->render = render;
        camera->output = output;
        camera->flags = flags;
    }
    return camera;
}

static int camera_init(const ViewInput *v, void **state) {
    VkExtent2D render;
    if (!vk_fsr_render_size(v->output.rect.extent, &render)) return 0;
    if (!equal(render, v->color.rect.extent)) {
        rt_log("fsr: scene is %ux%u, AMD requires %ux%u", v->color.rect.extent.width, v->color.rect.extent.height,
               render.width, render.height);
        return 0;
    }
    unsigned flags = v->domain == VIEW_LINEAR ? FFX_HDR : FFX_NONLINEAR;
    if (v->depth_direction == VIEW_NEAR_AT_ONE) flags |= FFX_INVERTED;
    if (v->planes == VIEW_INFINITE_FAR) flags |= FFX_INFINITE;
    if (v->exposure_mode == VIEW_AUTO_EXPOSURE) flags |= FFX_AUTO_EXPOSURE;
    *state = new_camera(render, v->output.rect.extent, flags);
    if (!*state) rt_log("fsr: out of memory creating camera history");
    return *state != NULL;
}

static void build_camera(void *arg) {
    FsrCamera *camera = arg;
    vk_fsr_create(&camera->context, camera->flags, camera->render, camera->output, camera->error);
    __atomic_store_n(&camera->finished, 1, __ATOMIC_RELEASE);
}

static void free_camera(FsrCamera *camera) {
    vk_fsr_destroy(&camera->context);
    free(camera);
}

void vk_fsr_join_camera(void) {
    if (!builder) return;
    plat_thread_join(builder);
    if (building->abandoned) free_camera(building);
    building = NULL;
    builder = NULL;
}

static int start_builder(FsrCamera *camera) {
    builder = plat_thread_start(build_camera, camera, 1 << 20, "fsr-camera");
    if (!builder) return 0;
    building = camera;
    return 1;
}

// doc: docs/dev/reference/vk-backend.md#the-per-view-contract
static void *prepare(VkExtent2D render, VkExtent2D output) {
    if (building || !vk_fsr_ready()) return NULL;
    FsrCamera *camera = new_camera(render, output, FFX_HDR | FFX_AUTO_EXPOSURE | FFX_INFINITE);
    if (camera && start_builder(camera)) return camera;
    free(camera);
    rt_log("fsr: initial preparation unavailable, starting at first use");
    return NULL;
}

static int prepared(void *state) {
    FsrCamera *camera = state;
    if (!__atomic_load_n(&camera->finished, __ATOMIC_ACQUIRE)) return 0;
    if (building == camera) vk_fsr_join_camera();
    return camera->context.handle && !camera->error[0];
}

// Serialise vendor creations without stalling replay. A pending camera borrows no images between frames.
static int pending(void *state) {
    FsrCamera *camera = state;
    if (building && __atomic_load_n(&building->finished, __ATOMIC_ACQUIRE)) vk_fsr_join_camera();
    if (building == camera) return 1;
    if (camera->context.handle || camera->error[0]) return 0;
    if (building) return 1;
    if (start_builder(camera)) return 1;
    vk_fsr_refuse("could not start FidelityFX camera thread");
    return 0;
}

static FfxResource resource(const ViewSurface *s, unsigned format, unsigned usage) {
    if (!s->image) return (FfxResource){0};
    return (FfxResource){(void *)s->image, FFX_TEXTURE2D, format, s->extent.width, s->extent.height,
                         1, 1, 0, usage, usage == FFX_STORAGE ? FFX_UAV : FFX_COMPUTE_READ};
}

// doc: docs/dev/reference/vk-backend.md#fidelityfx-vulkan
static int evaluate(void *state, VkCommandBuffer cb, const ViewInput *v) {
    FsrCamera *camera = state;
    if (camera->error[0]) return vk_fsr_refuse(camera->error);
    if (!camera->context.handle) return 0;
    unsigned rgba = v->color.format == VK_FORMAT_R8G8B8A8_UNORM ? FFX_RGBA8 : FFX_RGBA16F;
    unsigned output = v->output.format == VK_FORMAT_R32G32B32A32_SFLOAT ? FFX_RGBA32F : rgba;
    FfxDispatch d = {.h = {FFX_DISPATCH}, .cb = cb,
        .color = resource(&v->color, rgba, 0), .depth = resource(&v->depth, FFX_R32F, FFX_DEPTH),
        .motion = resource(&v->motion, v->motion.format == VK_FORMAT_R16G16_SFLOAT ? FFX_RG16F : FFX_RG32F, 0),
        .reactive = resource(&v->reactive, FFX_R8, 0), .transparency = resource(&v->transparency, FFX_R8, 0),
        .output = resource(&v->output, output, FFX_STORAGE),
        .jitter = {v->jitter[0], v->jitter[1]}, .motion_scale = {v->motion_scale[0], v->motion_scale[1]},
        .render_size = v->color.rect.extent, .output_size = v->output.rect.extent,
        .delta_ms = v->delta_ms, .pre_exposure = v->pre_exposure, .reset = camera->reset,
        .sharpness = vk_fsr_sharpness(), .vertical_fov = v->vertical_fov, .meters = v->meters_per_unit,
        .flags = v->domain == VIEW_AFTER_TONE_MAP ? FFX_SRGB : 0};
    d.sharpen = d.sharpness > 0;
    if (v->exposure_mode == VIEW_EXPOSURE_IMAGE) d.exposure = resource(&v->exposure, FFX_R32F, 0);
    float far = v->planes == VIEW_INFINITE_FAR ? FLT_MAX : v->far_plane;
    d.near_plane = v->depth_direction == VIEW_NEAR_AT_ONE ? far : v->near_plane;
    d.far_plane = v->depth_direction == VIEW_NEAR_AT_ONE ? v->near_plane : far;
    vk_view_layouts(cb, v, true);
    int ok = vk_fsr_dispatch(&camera->context, &d);
    vk_view_layouts(cb, v, false);
    if (!ok) return 0;
    camera->reset = false;
    return 1;
}
static void reset(void *state) { ((FsrCamera *)state)->reset = true; }
static void retire(void *state, uint64_t fence) { vk_view_retire(&retired, &((FsrCamera *)state)->retired, fence); }
static void dispose(ViewRetired *node) {
    FsrCamera *camera = (FsrCamera *)node;
    if (camera == building) camera->abandoned = true;
    else free_camera(camera);
}
void vk_fsr_collect(uint64_t completed) {
    if (building && __atomic_load_n(&building->finished, __ATOMIC_ACQUIRE)) vk_fsr_join_camera();
    vk_view_collect(&retired, completed, dispose);
}

const ViewProvider vk_view_fsr = {
    .domains = (1u << VIEW_LINEAR) | (1u << VIEW_AFTER_TONE_MAP), .needs_history = 1,
    .requirements = VIEW_TEMPORAL_INPUTS | VIEW_NEEDS_FRAME_TIME | VIEW_NEEDS_PROJECTION | VIEW_NEEDS_WHOLE_IMAGES,
    .render_size = vk_fsr_render_size, .accepts = accepts, .init = camera_init, .evaluate = evaluate,
    .reset = reset, .destroy = retire, .pending = pending, .output_format = vk_fsr_output_format,
    .prepare = prepare, .prepared = prepared,
};
