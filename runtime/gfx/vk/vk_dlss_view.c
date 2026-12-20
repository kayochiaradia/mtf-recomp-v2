// A super-sampling handle contains the history of exactly one camera.
#include <stdlib.h>
#include "vk_dlss_internal.h"

typedef struct Camera {
    ViewRetired retired;
    NgxParams *params;
    NgxHandle *feature;
    VkExtent2D render, output;
    int flags, reset;
} Camera;

static ViewRetired *retired;
static Camera *prepared;   // published by a joined worker, consumed by at most one camera
static void dispose(ViewRetired *node);

static int equal(VkExtent2D a, VkExtent2D b) { return a.width == b.width && a.height == b.height; }

static int accepts(const ViewInput *v) {
    const ViewSurface *c = &v->color, *z = &v->depth, *m = &v->motion, *d = &v->output, *e = &v->exposure;
    return vk_dlss_ready() && c->view && z->view && d->view && v->storage_output && v->submission &&
           c->format == VK_FORMAT_R16G16B16A16_SFLOAT && d->format == c->format &&
           (z->format == VK_FORMAT_D32_SFLOAT || z->format == VK_FORMAT_D16_UNORM ||
            z->format == VK_FORMAT_D32_SFLOAT_S8_UINT || z->format == VK_FORMAT_D24_UNORM_S8_UINT) &&
           z->aspect == VK_IMAGE_ASPECT_DEPTH_BIT && m->aspect == VK_IMAGE_ASPECT_COLOR_BIT &&
           (m->format == VK_FORMAT_R16G16_SFLOAT || m->format == VK_FORMAT_R32G32_SFLOAT) &&
           equal(c->rect.extent, z->rect.extent) && equal(c->rect.extent, m->rect.extent) &&
           d->image != c->image && d->image != z->image && d->image != m->image &&
           (v->exposure_mode == VIEW_AUTO_EXPOSURE ||
            (e->format == VK_FORMAT_R32_SFLOAT && e->aspect == VK_IMAGE_ASPECT_COLOR_BIT &&
             equal(e->extent, (VkExtent2D){1, 1}) && e->image != d->image));
}

enum { LINEAR_WITH_MOTION = 1 | 2, INVERTED = 8, AUTO_EXPOSURE = 64 };

static NgxResult allocate(Camera *camera, VkExtent2D render, VkExtent2D output, int flags) {
    camera->render = render;
    camera->output = output;
    camera->flags = flags;
    camera->reset = 1;
    return vk_dlss_api()->allocate(&camera->params);
}

void vk_dlss_drop_camera(void) {
    if (prepared) dispose(&prepared->retired);
    prepared = NULL;
}

static int camera_init(const ViewInput *v, void **state) {
    vk_dlss_join();   // accepts already checked READY. A late size hint can still have a builder.
    VkExtent2D render;
    if (!vk_dlss_render_size(v->output.rect.extent, &render)) return 0;
    if (!equal(v->color.rect.extent, render)) {
        rt_log("dlss: scene %ux%u does not match NGX render size %ux%u", v->color.rect.extent.width,
               v->color.rect.extent.height, render.width, render.height);
        return 0;
    }
    int flags = LINEAR_WITH_MOTION;
    if (v->depth_direction == VIEW_NEAR_AT_ONE) flags |= INVERTED;
    if (v->exposure_mode == VIEW_AUTO_EXPOSURE) flags |= AUTO_EXPOSURE;
    if (prepared && prepared->flags == flags && equal(prepared->render, render) &&
        equal(prepared->output, v->output.rect.extent)) {
        *state = prepared;
        prepared = NULL;
        rt_log("dlss: first camera took the prepared feature");
        return 1;
    }
    Camera *camera = calloc(1, sizeof *camera);
    if (!camera) { vk_dlss_refuse("out of memory allocating camera history"); return 0; }
    *state = camera;
    vk_dlss_lock();
    vk_dlss_drop_camera();   // a different depth convention, exposure or rectangle
    NgxResult r = allocate(camera, render, v->output.rect.extent, flags);
    vk_dlss_unlock();
    if (r != NGX_SUCCESS || !camera->params) { vk_dlss_error("allocate camera parameters", r); return 0; }
    return 1;
}

static NgxResult create(Camera *camera, VkCommandBuffer cb) {
    static const char *const hints[] = {"DLSS.Hint.Render.Preset.Performance", "DLSS.Hint.Render.Preset.Balanced",
        "DLSS.Hint.Render.Preset.Quality", "DLSS.Hint.Render.Preset.UltraPerformance", NULL, "DLSS.Hint.Render.Preset.DLAA"};
    NgxParams *p = camera->params;
    ngx_int(p, "DLSS.Feature.Create.Flags", camera->flags);
    ngx_int(p, "DLSS.Enable.Output.Subrects", 1);
    ngx_uint(p, "CreationNodeMask", 1);
    ngx_uint(p, "VisibilityNodeMask", 1);
    ngx_uint(p, "Width", camera->render.width);
    ngx_uint(p, "Height", camera->render.height);
    ngx_uint(p, "OutWidth", camera->output.width);
    ngx_uint(p, "OutHeight", camera->output.height);
    ngx_int(p, "PerfQualityValue", vk_dlss_mode());
    if (vk_dlss_preset()) ngx_uint(p, hints[vk_dlss_mode()], vk_dlss_preset());
    return vk_dlss_api()->create(cb, 1, p, &camera->feature);
}

// NGX requires a recording command buffer. Only the submit shares the graphics queue. Waiting for
// this buffer's fence on the probe thread leaves replay free to record its own submissions.
// doc: docs/dev/reference/vk-backend.md#ngx-abi
static int build(Camera *camera) {
    VkCommandPool pool;
    VkCommandPoolCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT, .queueFamilyIndex = g_vk.qfam};
    if (vkCreateCommandPool(g_vk.dev, &pi, NULL, &pool) != VK_SUCCESS) return 0;
    VkCommandBuffer cb;
    VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, pool,
                                       VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL,
                                   VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    VkFence fence = VK_NULL_HANDLE;
    VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    int ok = 0;
    if (vkAllocateCommandBuffers(g_vk.dev, &ai, &cb) == VK_SUCCESS &&
        vkBeginCommandBuffer(cb, &bi) == VK_SUCCESS && create(camera, cb) == NGX_SUCCESS && camera->feature &&
        vkEndCommandBuffer(cb) == VK_SUCCESS && vkCreateFence(g_vk.dev, &fi, NULL, &fence) == VK_SUCCESS) {
        VkCommandBufferSubmitInfo cmd = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, NULL, cb};
        VkSubmitInfo2 sub = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2, .commandBufferInfoCount = 1,
                             .pCommandBufferInfos = &cmd};
        plat_mutex_lock(&g_qlock);
        VkResult r = vkQueueSubmit2(g_vk.queue, 1, &sub, fence);
        plat_mutex_unlock(&g_qlock);
        if (r == VK_SUCCESS) {
            VK_CHECK(vkWaitForFences(g_vk.dev, 1, &fence, VK_TRUE, UINT64_MAX));
            ok = 1;
        }
    }
    vkDestroyFence(g_vk.dev, fence, NULL);
    vkDestroyCommandPool(g_vk.dev, pool, NULL);
    return ok;
}

// No history exists yet. Failure to prepare the hinted size leaves on-demand creation available.
// doc: docs/dev/reference/vk-backend.md#ngx-abi
void vk_dlss_prepare_camera(VkExtent2D render, VkExtent2D output) {
    uint64_t start = plat_now_ns();
    Camera *candidate = calloc(1, sizeof *candidate);
    if (candidate && allocate(candidate, render, output, LINEAR_WITH_MOTION | AUTO_EXPOSURE) == NGX_SUCCESS &&
        candidate->params && build(candidate)) {
        prepared = candidate;
        rt_log("dlss: prepared %ux%u -> %ux%u in %.1f ms in the background", render.width, render.height,
               output.width, output.height, (plat_now_ns() - start) / 1e6);
    } else {
        if (candidate) dispose(&candidate->retired);
        rt_log("dlss: optional preparation failed, trying again on the first matching scene");
    }
}

static NgxImage image(const ViewSurface *s, bool writable) {
    return (NgxImage){s->view, s->image, {s->aspect, s->mip, 1, s->layer, 1}, s->format,
                      s->extent.width, s->extent.height, 0, writable};
}

// doc: docs/dev/reference/vk-backend.md#temporal-inputs
static int record(Camera *camera, VkCommandBuffer cb, const ViewInput *v) {
    if (!camera->feature) {
        NgxResult result = create(camera, cb);
        if (result != NGX_SUCCESS || !camera->feature) { vk_dlss_error("create super sampling", result); return 0; }
    }
    NgxParams *p = camera->params;
    NgxImage color = image(&v->color, false), depth = image(&v->depth, false), motion = image(&v->motion, false);
    NgxImage output = image(&v->output, true), exposure = image(&v->exposure, false);
    ngx_pointer(p, "Color", &color);
    ngx_pointer(p, "Depth", &depth);
    ngx_pointer(p, "MotionVectors", &motion);
    ngx_pointer(p, "Output", &output);
    ngx_pointer(p, "ExposureTexture", v->exposure_mode == VIEW_EXPOSURE_IMAGE ? &exposure : NULL);
    ngx_float(p, "DLSS.Pre.Exposure", v->pre_exposure);
    ngx_float(p, "DLSS.Exposure.Scale", 1);
    ngx_float(p, "MV.Scale.X", v->motion_scale[0]);
    ngx_float(p, "MV.Scale.Y", v->motion_scale[1]);
    ngx_float(p, "Jitter.Offset.X", v->jitter[0]);
    ngx_float(p, "Jitter.Offset.Y", v->jitter[1]);
    ngx_float(p, "Sharpness", 0);
    ngx_int(p, "Reset", camera->reset);
    ngx_uint(p, "DLSS.Input.Color.Subrect.Base.X", v->color.rect.offset.x);
    ngx_uint(p, "DLSS.Input.Color.Subrect.Base.Y", v->color.rect.offset.y);
    ngx_uint(p, "DLSS.Input.Depth.Subrect.Base.X", v->depth.rect.offset.x);
    ngx_uint(p, "DLSS.Input.Depth.Subrect.Base.Y", v->depth.rect.offset.y);
    ngx_uint(p, "DLSS.Input.MV.Subrect.Base.X", v->motion.rect.offset.x);
    ngx_uint(p, "DLSS.Input.MV.Subrect.Base.Y", v->motion.rect.offset.y);
    ngx_uint(p, "DLSS.Output.Subrect.Base.X", v->output.rect.offset.x);
    ngx_uint(p, "DLSS.Output.Subrect.Base.Y", v->output.rect.offset.y);
    ngx_uint(p, "DLSS.Render.Subrect.Dimensions.Width", v->color.rect.extent.width);
    ngx_uint(p, "DLSS.Render.Subrect.Dimensions.Height", v->color.rect.extent.height);
    NgxResult r = vk_dlss_api()->evaluate(cb, camera->feature, p, NULL);
    if (r != NGX_SUCCESS) { vk_dlss_error("evaluate super sampling", r); return 0; }
    camera->reset = 0;
    return 1;
}

static int evaluate(void *state, VkCommandBuffer cb, const ViewInput *v) {
    vk_dlss_lock();
    int ok = record(state, cb, v);
    vk_dlss_unlock();
    return ok;
}

static void reset(void *state) { ((Camera *)state)->reset = 1; }

static void retire(void *state, uint64_t fence) {
    Camera *camera = state;
    vk_view_retire(&retired, &camera->retired, fence);
}

static void dispose(ViewRetired *node) {
    Camera *camera = (Camera *)node;
    if (camera->feature) vk_dlss_api()->release(camera->feature);
    if (camera->params) vk_dlss_api()->dispose(camera->params);
    free(camera);
}

void vk_dlss_collect(uint64_t completed) {
    if (!retired) return;
    vk_dlss_lock();
    vk_view_collect(&retired, completed, dispose);
    vk_dlss_unlock();
}

const ViewProvider vk_view_dlss = {
    .domains = 1u << VIEW_LINEAR, .needs_history = 1,
    .requirements = VIEW_TEMPORAL_INPUTS,
    .render_size = vk_dlss_render_size, .accepts = accepts, .init = camera_init, .evaluate = evaluate,
    .reset = reset, .destroy = retire,
};
