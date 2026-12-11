// A super-sampling handle contains the history of exactly one camera.
#include <stdlib.h>
#include "vk_dlss_internal.h"

typedef struct Camera {
    NgxParams *params;
    NgxHandle *feature;
    int reset;
    uint64_t fence;
    struct Camera *next;
} Camera;

static Camera *retired;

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

static int camera_init(const ViewInput *v, void **state) {
    VkExtent2D render;
    if (!vk_dlss_render_size(v->output.rect.extent, &render)) return 0;
    if (!equal(v->color.rect.extent, render)) {
        rt_log("dlss: scene %ux%u does not match NGX render size %ux%u", v->color.rect.extent.width,
               v->color.rect.extent.height, render.width, render.height);
        return 0;
    }
    Camera *camera = calloc(1, sizeof *camera);
    if (!camera) { vk_dlss_refuse("out of memory allocating camera history"); return 0; }
    *state = camera;
    camera->reset = 1;
    NgxResult r = vk_dlss_api()->allocate(&camera->params);
    if (r != NGX_SUCCESS || !camera->params) { vk_dlss_error("allocate camera parameters", r); return 0; }
    return 1;
}

static int create(Camera *camera, VkCommandBuffer cb, const ViewInput *v) {
    static const char *const hints[] = {"DLSS.Hint.Render.Preset.Performance", "DLSS.Hint.Render.Preset.Balanced",
        "DLSS.Hint.Render.Preset.Quality", "DLSS.Hint.Render.Preset.UltraPerformance", NULL, "DLSS.Hint.Render.Preset.DLAA"};
    NgxParams *p = camera->params;
    int flags = 1 | 2;  // HDR scene and render-resolution vectors
    if (v->depth_direction == VIEW_NEAR_AT_ONE) flags |= 8;
    if (v->exposure_mode == VIEW_AUTO_EXPOSURE) flags |= 64;
    ngx_int(p, "DLSS.Feature.Create.Flags", flags);
    ngx_int(p, "DLSS.Enable.Output.Subrects", 1);
    ngx_uint(p, "CreationNodeMask", 1);
    ngx_uint(p, "VisibilityNodeMask", 1);
    ngx_uint(p, "Width", v->color.rect.extent.width);
    ngx_uint(p, "Height", v->color.rect.extent.height);
    ngx_uint(p, "OutWidth", v->output.rect.extent.width);
    ngx_uint(p, "OutHeight", v->output.rect.extent.height);
    ngx_int(p, "PerfQualityValue", vk_dlss_mode());
    if (vk_dlss_preset()) ngx_uint(p, hints[vk_dlss_mode()], vk_dlss_preset());
    NgxResult r = vk_dlss_api()->create(cb, 1, p, &camera->feature);
    if (r != NGX_SUCCESS || !camera->feature) { vk_dlss_error("create super sampling", r); return 0; }
    return 1;
}

static NgxImage image(const ViewSurface *s, bool writable) {
    return (NgxImage){s->view, s->image, {s->aspect, s->mip, 1, s->layer, 1}, s->format,
                      s->extent.width, s->extent.height, 0, writable};
}

// doc: docs/dev/reference/vk-backend.md#temporal-inputs
static int evaluate(void *state, VkCommandBuffer cb, const ViewInput *v) {
    Camera *camera = state;
    if (!camera->feature && !create(camera, cb, v)) return 0;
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

static void reset(void *state) { ((Camera *)state)->reset = 1; }

static void retire(void *state, uint64_t fence) {
    Camera *camera = state;
    camera->fence = fence;
    camera->next = retired;
    retired = camera;
}

void vk_dlss_collect(uint64_t completed) {
    Camera **link = &retired;
    while (*link) {
        Camera *camera = *link;
        if (camera->fence > completed) { link = &camera->next; continue; }
        *link = camera->next;
        if (camera->feature) vk_dlss_api()->release(camera->feature);
        if (camera->params) vk_dlss_api()->dispose(camera->params);
        free(camera);
    }
}

const ViewProvider vk_view_dlss = {
    .domains = 1u << VIEW_LINEAR, .needs_history = 1,
    .requirements = VIEW_NEEDS_COLOR | VIEW_NEEDS_DEPTH | VIEW_NEEDS_STORAGE | VIEW_NEEDS_MOTION | VIEW_NEEDS_JITTER |
                    VIEW_NEEDS_DEPTH_DIRECTION | VIEW_NEEDS_EXPOSURE,
    .render_size = vk_dlss_render_size, .accepts = accepts, .init = camera_init, .evaluate = evaluate,
    .reset = reset, .destroy = retire,
};
