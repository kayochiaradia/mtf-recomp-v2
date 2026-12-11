// A provider instance belongs to one camera. Its caller closes it when the view leaves or the back end stops.
// doc: docs/dev/reference/vk-backend.md#the-per-view-contract
#include <math.h>
#include <string.h>

#include "vk_view.h"

ViewSurface vk_view_surface(const VkTexView *v, VkRect2D rect) {
    if (!v || v->image_3d || v->samples != 1 || v->levels != 1 || v->layers != 1) return (ViewSurface){0};
    return (ViewSurface){v->image, v->format, v->base_level, v->base_layer, {v->width, v->height}, rect, v->aspect, v->view};
}

static int inside(const ViewSurface *s) {
    VkRect2D r = s->rect;
    return s->image && s->format && r.offset.x >= 0 && r.offset.y >= 0 && r.extent.width && r.extent.height &&
           (uint64_t)r.offset.x + r.extent.width <= s->extent.width &&
           (uint64_t)r.offset.y + r.extent.height <= s->extent.height;
}

static VkFormat byte_format(VkFormat f) {
    if (f == VK_FORMAT_R8G8B8A8_SRGB) return VK_FORMAT_R8G8B8A8_UNORM;
    if (f == VK_FORMAT_B8G8R8A8_SRGB) return VK_FORMAT_B8G8R8A8_UNORM;
    return f;
}

static int copy_accepts(const ViewInput *v) {
    VkFormat f = byte_format(v->color.format);
    return (f == VK_FORMAT_R8G8B8A8_UNORM || f == VK_FORMAT_B8G8R8A8_UNORM ||
            f == VK_FORMAT_R16G16B16A16_SFLOAT) && f == byte_format(v->output.format) &&
           v->color.image != v->output.image && v->depth.image != v->output.image &&
           v->color.rect.extent.width == v->output.rect.extent.width &&
           v->color.rect.extent.height == v->output.rect.extent.height;
}

static int copy_init(const ViewInput *view, void **state) { *state = NULL; return 1; }
static void copy_reset(void *state) { (void)state; }
static void copy_destroy(void *state, uint64_t last_submission) { (void)state; (void)last_submission; }

// The caller orders producer, copy and next reader. Raw image transfer preserves stored sRGB bytes.
static int copy_color(void *state, VkCommandBuffer cb, const ViewInput *v) {
    const ViewSurface *s = &v->color, *d = &v->output;
    VkImageCopy region = {{VK_IMAGE_ASPECT_COLOR_BIT, s->mip, s->layer, 1}, {s->rect.offset.x, s->rect.offset.y, 0},
                          {VK_IMAGE_ASPECT_COLOR_BIT, d->mip, d->layer, 1}, {d->rect.offset.x, d->rect.offset.y, 0},
                          {s->rect.extent.width, s->rect.extent.height, 1}};
    vkCmdCopyImage(cb, s->image, VK_IMAGE_LAYOUT_GENERAL, d->image, VK_IMAGE_LAYOUT_GENERAL, 1, &region);
    return 1;
}

const ViewProvider vk_view_copy = {(1u << VIEW_LINEAR) | (1u << VIEW_AFTER_TONE_MAP), 0, copy_accepts,
                                   copy_init, copy_color, copy_reset, copy_destroy};

static void release(ViewHistory *h) {
    if (h->provider) h->provider->destroy(h->state, h->last_submission);
    *h = (ViewHistory){0};
}

// doc: docs/dev/reference/vk-backend.md#temporal-inputs
unsigned vk_view_missing(const ViewProvider *p, const ViewInput *v) {
    unsigned missing = 0;
    if (!inside(&v->motion) || !v->motion.view) missing |= VIEW_NEEDS_MOTION;
    if (!isfinite(v->motion_scale[0]) || !isfinite(v->motion_scale[1]) || !v->motion_scale[0] || !v->motion_scale[1])
        missing |= VIEW_NEEDS_MOTION_SCALE;
    if (v->motion_convention != VIEW_CURRENT_TO_PREVIOUS) missing |= VIEW_NEEDS_MOTION_CONVENTION;
    if (!inside(&v->color) || !v->color.view) missing |= VIEW_NEEDS_COLOR;
    if (!inside(&v->depth) || !v->depth.view) missing |= VIEW_NEEDS_DEPTH;
    if (!v->jitter_known || !isfinite(v->jitter[0]) || !isfinite(v->jitter[1])) missing |= VIEW_NEEDS_JITTER;
    if (v->depth_direction != VIEW_NEAR_AT_ZERO && v->depth_direction != VIEW_NEAR_AT_ONE)
        missing |= VIEW_NEEDS_DEPTH_DIRECTION;
    if (!(v->pre_exposure > 0) || !isfinite(v->pre_exposure)) missing |= VIEW_NEEDS_PRE_EXPOSURE;
    if (v->exposure_mode != VIEW_AUTO_EXPOSURE &&
        !(v->exposure_mode == VIEW_EXPOSURE_IMAGE && inside(&v->exposure) && v->exposure.view))
        missing |= VIEW_NEEDS_EXPOSURE;
    if (!v->camera) missing |= VIEW_NEEDS_CAMERA;
    if (v->cut != VIEW_CONTINUOUS && v->cut != VIEW_FIRST_AFTER_CUT) missing |= VIEW_NEEDS_CUT;
    if (v->domain == VIEW_DOMAIN_UNKNOWN || (unsigned)v->domain > VIEW_AFTER_TONE_MAP ||
        !(p->domains & (1u << v->domain))) missing |= VIEW_NEEDS_DOMAIN;
    if (!v->storage_output || !v->output.view || !inside(&v->output)) missing |= VIEW_NEEDS_STORAGE;
    if (!isfinite(v->delta_ms) || v->delta_ms <= 0) missing |= VIEW_NEEDS_FRAME_TIME;
    if (!isfinite(v->near_plane) || v->near_plane <= 0 ||
        !(v->planes == VIEW_INFINITE_FAR || (v->planes == VIEW_FINITE_FAR &&
          isfinite(v->far_plane) && v->far_plane > v->near_plane)) ||
        !isfinite(v->vertical_fov) || !(v->vertical_fov > 0 && v->vertical_fov < 3.14159265f) ||
        !isfinite(v->meters_per_unit) || v->meters_per_unit <= 0) missing |= VIEW_NEEDS_PROJECTION;
    if (!v->color.whole_image || !v->depth.whole_image || !v->motion.whole_image || !v->output.whole_image ||
        (v->exposure_mode == VIEW_EXPOSURE_IMAGE && !v->exposure.whole_image) ||
        (v->reactive.image && !v->reactive.whole_image) || (v->transparency.image && !v->transparency.whole_image))
        missing |= VIEW_NEEDS_WHOLE_IMAGES;
    unsigned required = VIEW_NEEDS_DOMAIN | p->requirements | (p->needs_history ? VIEW_NEEDS_CAMERA | VIEW_NEEDS_CUT : 0);
    if (required & VIEW_NEEDS_MOTION) required |= VIEW_NEEDS_MOTION_SCALE | VIEW_NEEDS_MOTION_CONVENTION;
    if (required & VIEW_NEEDS_EXPOSURE) required |= VIEW_NEEDS_PRE_EXPOSURE;
    return required & missing;
}

int vk_view_supported(const ViewProvider *p, const ViewInput *v) {
    return (unsigned)v->cut <= VIEW_FIRST_AFTER_CUT && (unsigned)v->depth_direction <= VIEW_NEAR_AT_ONE &&
           !vk_view_missing(p, v) &&
           v->color.aspect == VK_IMAGE_ASPECT_COLOR_BIT && v->output.aspect == VK_IMAGE_ASPECT_COLOR_BIT &&
           (v->depth.aspect & VK_IMAGE_ASPECT_DEPTH_BIT) && v->depth.image != v->color.image &&
           inside(&v->color) && inside(&v->depth) && inside(&v->output) && p->accepts(v);
}

static int evaluate(ViewHistory *h, const ViewProvider *p, VkCommandBuffer cb, const ViewInput *v) {
    if (!vk_view_supported(p, v)) {
        release(h);
        return 0;
    }
    VkExtent2D sizes[] = {v->color.extent, v->color.rect.extent, v->depth.extent, v->depth.rect.extent,
                          v->output.extent, v->output.rect.extent};
    VkFormat formats[] = {v->color.format, v->depth.format, v->output.format};
    if (h->provider != p || h->camera != v->camera || h->domain != v->domain || h->family != v->family ||
        (p->requirements & VIEW_NEEDS_PROJECTION && h->planes != (int)v->planes) ||
        h->exposure_mode != (int)v->exposure_mode || h->depth_direction != v->depth_direction || h->clip_minus_one != v->clip_minus_one ||
        memcmp(h->sizes, sizes, sizeof sizes) || memcmp(h->formats, formats, sizeof formats)) {
        release(h);
        if (!p->init(v, &h->state)) {
            if (h->state) p->destroy(h->state, 0);
            h->state = NULL;
            return 0;
        }
        h->exposure_mode = v->exposure_mode;
        h->planes = v->planes;
        h->depth_direction = v->depth_direction, h->clip_minus_one = v->clip_minus_one;
        h->provider = p, h->camera = v->camera, h->domain = v->domain, h->family = v->family;
        memcpy(h->sizes, sizes, sizeof sizes);
        memcpy(h->formats, formats, sizeof formats);
    }
    if (v->cut == VIEW_FIRST_AFTER_CUT) p->reset(h->state);
    if (p->pending && p->pending(h->state)) { h->seen = 1; return 0; }
    h->last_submission = v->submission;
    if (p->evaluate(h->state, cb, v)) {
        h->seen = h->evaluated = 1;
        return 1;
    }
    release(h);
    return 0;
}

// doc: docs/dev/reference/vk-backend.md#the-per-view-contract
int vk_view_evaluate(ViewSession *s, const ViewProvider *p, VkCommandBuffer cb, const ViewInput *v) {
    if (!v->camera) {
        ViewHistory temporary = {0};
        int ok = evaluate(&temporary, p, cb, v);
        release(&temporary);
        return ok;
    }
    ViewHistory *empty = NULL;
    for (unsigned i = 0; i < VK_VIEW_LIMIT; i++) {
        ViewHistory *h = &s->views[i];
        if (h->provider && h->camera == v->camera && h->family == v->family)
            return !h->evaluated && evaluate(h, p, cb, v);
        if (!h->provider && !empty) empty = h;
    }
    return empty && evaluate(empty, p, cb, v);
}

void vk_view_end_frame(ViewSession *s) {
    for (unsigned i = 0; i < VK_VIEW_LIMIT; i++) {
        if (!s->views[i].seen) release(&s->views[i]);
        s->views[i].seen = s->views[i].evaluated = 0;
    }
}

void vk_view_close(ViewSession *s) {
    for (unsigned i = 0; i < VK_VIEW_LIMIT; i++) release(&s->views[i]);
}

void vk_view_retire(ViewRetired **list, ViewRetired *camera, uint64_t fence) {
    camera->fence = fence;
    camera->next = *list;
    *list = camera;
}

void vk_view_collect(ViewRetired **list, uint64_t completed, void (*dispose)(ViewRetired *)) {
    while (*list) {
        ViewRetired *camera = *list;
        if (camera->fence > completed) { list = &camera->next; continue; }
        *list = camera->next;
        dispose(camera);
    }
}
