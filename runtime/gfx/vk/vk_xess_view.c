// One XeSS-SR history per camera. A builder owns the Intel context until the replay thread joins it.
// doc: docs/dev/reference/vk-backend.md#intel-xess
#include <stdlib.h>
#include "vk_xess_internal.h"

typedef struct {
    ViewRetired retired;
    XeInit init;
    void *context;
    PlatThread *worker;
    int finished, code, reset;
} Camera;
static ViewRetired *retired;
static Camera *building;

static int accepts(const ViewInput *v) {
    VkExtent2D render = v->color.rect.extent;
    VkImage output = v->output.image;
    return vk_xess_ready() && v->submission && v->exposure_mode == VIEW_AUTO_EXPOSURE &&
           v->motion_scale[0] == 1 && v->motion_scale[1] == 1 && v->pre_exposure == 1 &&
           v->jitter[0] >= -.5f && v->jitter[0] <= .5f && v->jitter[1] >= -.5f && v->jitter[1] <= .5f &&
           v->color.format == VK_FORMAT_R16G16B16A16_SFLOAT && v->output.format == v->color.format &&
           v->motion.format == VK_FORMAT_R16G16_SFLOAT && v->depth.format == VK_FORMAT_D32_SFLOAT &&
           vk_view_whole(&v->color, render, VK_IMAGE_ASPECT_COLOR_BIT) &&
           vk_view_whole(&v->motion, render, VK_IMAGE_ASPECT_COLOR_BIT) &&
           vk_view_whole(&v->depth, render, VK_IMAGE_ASPECT_DEPTH_BIT) &&
           vk_view_whole(&v->output, v->output.rect.extent, VK_IMAGE_ASPECT_COLOR_BIT) &&
           output != v->color.image && output != v->motion.image && output != v->depth.image;
}

static void build(void *arg) {
    Camera *camera = arg;
    const XeApi *api = vk_xess_api();
    int code = api->create(g_vk.inst, g_vk.pd, g_vk.dev, &camera->context);
    if (code >= 0 && camera->context) code = api->init(camera->context, &camera->init);
    camera->code = code;
    __atomic_store_n(&camera->finished, 1, __ATOMIC_RELEASE);
}

static Camera *new_camera(VkExtent2D display) {
    Camera *camera = calloc(1, sizeof *camera);
    if (camera) {
        camera->init = (XeInit){.output = display, .quality = vk_xess_quality(), .flags = XE_AUTO_EXPOSURE};
        camera->reset = 1;
    }
    return camera;
}

static int camera_init(const ViewInput *v, void **state) {
    VkExtent2D render, display = v->output.rect.extent;
    if (!vk_xess_render_size(display, &render) || render.width != v->color.rect.extent.width ||
        render.height != v->color.rect.extent.height) return 0;
    Camera *camera = new_camera(display);
    if (!camera) return vk_xess_refuse(GFX_UPSCALE_WHY_OTHER, "no memory for XeSS camera");
    if (v->depth_direction == VIEW_NEAR_AT_ONE) camera->init.flags |= XE_INVERTED;
    *state = camera;
    return 1;
}

void vk_xess_join_camera(void) {
    if (!building) return;
    plat_thread_join(building->worker);
    building->worker = NULL;
    building = NULL;
}

static int start_builder(Camera *camera) {
    camera->worker = plat_thread_start(build, camera, 2 << 20, "xess-camera");
    if (!camera->worker) return 0;
    building = camera;
    return 1;
}

// doc: docs/dev/reference/vk-backend.md#the-per-view-contract
static void *prepare(VkExtent2D render, VkExtent2D output) {
    (void)render;
    if (building || !vk_xess_ready()) return NULL;
    Camera *camera = new_camera(output);
    if (camera && start_builder(camera)) return camera;
    free(camera);
    rt_log("xess: initial preparation unavailable, starting at first use");
    return NULL;
}

static int prepared(void *state) {
    Camera *camera = state;
    if (!__atomic_load_n(&camera->finished, __ATOMIC_ACQUIRE)) return 0;
    if (building == camera) vk_xess_join_camera();
    return camera->code >= 0 && camera->context;
}

static int pending(void *state) {
    Camera *camera = state;
    if (building && __atomic_load_n(&building->finished, __ATOMIC_ACQUIRE)) vk_xess_join_camera();
    if (camera->worker) return 1;
    if (camera->finished) return 0;
    if (building) return 1;
    if (start_builder(camera)) return 1;
    return vk_xess_refuse(GFX_UPSCALE_WHY_OTHER, "could not start XeSS camera thread");
}

static XeImage image(const ViewSurface *s) {
    return (XeImage){s->view, s->image, {s->aspect, 0, 1, 0, 1}, s->format, s->extent};
}

// doc: docs/dev/reference/vk-backend.md#intel-xess
static int evaluate(void *state, VkCommandBuffer cb, const ViewInput *v) {
    Camera *camera = state;
    if (!vk_xess_ready()) return 0;
    if (camera->code < 0 || !camera->context) return vk_xess_error("XeSS camera setup", camera->code);
    XeDispatch dispatch = {.color = image(&v->color), .motion = image(&v->motion), .depth = image(&v->depth),
        .output = image(&v->output), .jitter = {v->jitter[0], v->jitter[1]}, .scale = 1,
        .reset = (uint32_t)camera->reset, .render = v->color.rect.extent};
    vk_view_layouts(cb, v, 1);
    int result = vk_xess_api()->execute(camera->context, cb, &dispatch);
    vk_view_layouts(cb, v, 0);
    if (result < 0) return vk_xess_error("XeSS execution", result);
    camera->reset = 0;
    return 1;
}

static void reset(void *state) { ((Camera *)state)->reset = 1; }
static void retire(void *state, uint64_t fence) { vk_view_retire(&retired, &((Camera *)state)->retired, fence); }

static void dispose(ViewRetired *item) {
    Camera *camera = (Camera *)item;
    if (camera->context) vk_xess_api()->destroy(camera->context);
    free(camera);
}

void vk_xess_collect(uint64_t completed) {
    if (building && !__atomic_load_n(&building->finished, __ATOMIC_ACQUIRE)) return;
    vk_xess_join_camera();
    vk_view_collect(&retired, completed, dispose);
}

const ViewProvider vk_view_xess = {
    .domains = 1u << VIEW_LINEAR, .needs_history = 1,
    .requirements = VIEW_TEMPORAL_INPUTS | VIEW_NEEDS_WHOLE_IMAGES,
    .render_size = vk_xess_render_size, .accepts = accepts, .init = camera_init, .evaluate = evaluate,
    .reset = reset, .destroy = retire, .pending = pending, .prepare = prepare, .prepared = prepared,
};
