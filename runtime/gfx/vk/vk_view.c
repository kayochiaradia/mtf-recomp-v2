// A provider instance belongs to one camera. Its caller closes it when the view leaves or the back end stops.
// doc: docs/dev/reference/vk-backend.md#the-per-view-contract
#include <math.h>
#include <string.h>

#include "vk_record.h"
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

// At most one optional context. Its size comes from the provider. Do not borrow a window surface or
// advance a camera history while the menu is visible.
// doc: docs/dev/reference/vk-backend.md#the-per-view-contract
int vk_view_prepare(ViewSession *s, const ViewProvider *p, VkExtent2D output) {
    VkExtent2D render;
    if (s->first.provider || !p->prepare || !p->prepared || !p->render_size || !output.width || !output.height ||
        !p->render_size(output, &render)) return 0;
    void *state = p->prepare(render, output);
    if (!state) return 0;
    s->first = (ViewPreparation){p, state, render, output};
    return 1;
}

static void discard_first(ViewSession *s) {
    if (s->first.provider) s->first.provider->destroy(s->first.state, 0);
    s->first = (ViewPreparation){0};
}

// Only a complete, independently supported scene can claim a ready context. A mismatch or failed
// prediction takes the ordinary path and never disables the provider.
// doc: docs/dev/reference/vk-backend.md#the-per-view-contract
static void *take_first(ViewSession *s, const ViewProvider *p, const ViewInput *v) {
    ViewPreparation *first = &s->first;
    if (!first->provider) return NULL;
    if (p != first->provider || v->domain != VIEW_LINEAR || v->depth_direction != VIEW_NEAR_AT_ZERO ||
        v->exposure_mode != VIEW_AUTO_EXPOSURE ||
        ((p->requirements & VIEW_NEEDS_PROJECTION) && v->planes != VIEW_INFINITE_FAR) ||
        memcmp(&first->render, &v->color.rect.extent, sizeof first->render) ||
        memcmp(&first->output, &v->output.rect.extent, sizeof first->output) || !p->prepared(first->state)) {
        rt_log("vk views: first context unused, expected %ux%u -> %ux%u, actual %ux%u -> %ux%u "
               "(linear %d, near at zero %d, automatic exposure %d, infinite far %d)",
               first->render.width, first->render.height, first->output.width, first->output.height,
               v->color.rect.extent.width, v->color.rect.extent.height, v->output.rect.extent.width,
               v->output.rect.extent.height, v->domain == VIEW_LINEAR, v->depth_direction == VIEW_NEAR_AT_ZERO,
               v->exposure_mode == VIEW_AUTO_EXPOSURE, v->planes == VIEW_INFINITE_FAR);
        discard_first(s);
        return NULL;
    }
    rt_log("vk views: using prepared context for %ux%u -> %ux%u", first->render.width, first->render.height,
           first->output.width, first->output.height);
    void *state = first->state;
    *first = (ViewPreparation){0};
    return state;
}

// Brief cutaways interrupt the full-size view for a fraction of a second. Keep only that context,
// never a borrowed image or a camera still being built. An idle context is unusable until its last
// submission has completed. A reset is mandatory even if the caller reports a continuous view.
// doc: docs/dev/reference/vk-backend.md#the-per-view-contract
static void leave(ViewSession *s, ViewHistory *h) {
    if (!h->provider) return;
    if (s->window.width && h->provider->needs_history && h->camera && h->last_submission &&
        h->family == VIEW_SCENE && !memcmp(&h->sizes[5], &s->window, sizeof s->window)) {
        release(&s->idle);
        s->idle = *h;
        s->remaining = VK_VIEW_KEEP_FRAMES;
        *h = (ViewHistory){0};
    } else release(h);
}

static int matches(const ViewHistory *h, const ViewProvider *p, const ViewInput *v,
                   const VkExtent2D sizes[6], const VkFormat formats[3]) {
    return h->provider == p && h->camera == v->camera && h->domain == v->domain && h->family == v->family &&
        (!(p->requirements & VIEW_NEEDS_PROJECTION) || h->planes == (int)v->planes) &&
        h->exposure_mode == (int)v->exposure_mode && h->depth_direction == v->depth_direction &&
        h->clip_minus_one == v->clip_minus_one && !memcmp(h->sizes, sizes, sizeof h->sizes) &&
        !memcmp(h->formats, formats, sizeof h->formats);
}

static int evaluate(ViewSession *s, ViewHistory *h, const ViewProvider *p, VkCommandBuffer cb, const ViewInput *v) {
    if (!vk_view_supported(p, v)) {
        release(h);
        return 0;
    }
    VkExtent2D sizes[] = {v->color.extent, v->color.rect.extent, v->depth.extent, v->depth.rect.extent,
                          v->output.extent, v->output.rect.extent};
    VkFormat formats[] = {v->color.format, v->depth.format, v->output.format};
    int reset = v->cut == VIEW_FIRST_AFTER_CUT;
    if (!matches(h, p, v, sizes, formats)) {
        if (memcmp(&h->sizes[5], &v->output.rect.extent, sizeof s->window)) leave(s, h);
        else release(h);
        if (s->idle.provider && !memcmp(&v->output.rect.extent, &s->window, sizeof s->window)) {
            if (s->idle.last_submission <= s->completed && matches(&s->idle, p, v, sizes, formats)) {
                *h = s->idle;
                s->idle = (ViewHistory){0};
                s->reused++;
                reset = 1;
            } else release(&s->idle);
            s->remaining = 0;
        }
    }
    if (!h->provider) {
        h->state = take_first(s, p, v);
        if (!h->state && !p->init(v, &h->state)) {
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
    if (reset) p->reset(h->state);
    if (p->pending && p->pending(h->state)) { s->pending++; h->seen = 1; return 0; }
    h->last_submission = v->submission;
    vk_record_hold(cb);   // the provider records with entry points of its own
    int ok = p->evaluate(h->state, cb, v);
    vk_record_release(cb);
    if (ok) {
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
        int ok = evaluate(s, &temporary, p, cb, v);
        release(&temporary);
        return ok;
    }
    ViewHistory *empty = NULL;
    for (unsigned i = 0; i < VK_VIEW_LIMIT; i++) {
        ViewHistory *h = &s->views[i];
        if (h->provider && h->camera == v->camera && h->family == v->family)
            return !h->evaluated && evaluate(s, h, p, cb, v);
        if (!h->provider && !empty) empty = h;
    }
    return empty && evaluate(s, empty, p, cb, v);
}

void vk_view_end_frame(ViewSession *s) {
    if (s->remaining && (--s->remaining == 0 || memcmp(&s->idle.sizes[5], &s->window, sizeof s->window))) {
        release(&s->idle);
        s->remaining = 0;
    }
    for (unsigned i = 0; i < VK_VIEW_LIMIT; i++) {
        if (!s->views[i].seen && !s->held) leave(s, &s->views[i]);
        s->views[i].seen = s->views[i].evaluated = 0;
    }
}

void vk_view_close(ViewSession *s) {
    discard_first(s);
    release(&s->idle);
    s->remaining = 0;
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

// doc: docs/dev/reference/vk-backend.md#temporal-inputs
int vk_view_whole(const ViewSurface *s, VkExtent2D size, VkImageAspectFlags aspect) {
    return s->image && s->view && s->whole_image && s->aspect == aspect && !s->mip && !s->layer &&
           !s->rect.offset.x && !s->rect.offset.y && s->extent.width == size.width &&
           s->extent.height == size.height && s->rect.extent.width == size.width && s->rect.extent.height == size.height;
}
// AMD and Intel require shader-read-only inputs and a GENERAL storage output during dispatch.
// doc: docs/dev/reference/vk-backend.md#temporal-inputs
void vk_view_layouts(VkCommandBuffer cb, const ViewInput *v, int entering) {
    const ViewSurface *inputs[] = {&v->color, &v->depth, &v->motion,
        v->exposure_mode == VIEW_EXPOSURE_IMAGE ? &v->exposure : NULL, &v->reactive, &v->transparency, &v->output};
    VkImageMemoryBarrier2 barriers[7];
    unsigned count = 0;
    for (unsigned i = 0; i < sizeof inputs / sizeof *inputs; i++) {
        const ViewSurface *s = inputs[i];
        if (!s || !s->image) continue;
        unsigned j = 0;
        while (j < count && barriers[j].image != s->image) j++;
        if (j < count) continue;   // the producer can supply a single image for both masks
        int output = s == &v->output;
        VkImageLayout layout = output ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        VkAccessFlags2 access = output ? (VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT | VK_ACCESS_2_SHADER_STORAGE_READ_BIT) : VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
        VkAccessFlags2 any = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
        barriers[count++] = (VkImageMemoryBarrier2){.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
            .srcStageMask = entering ? VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT : VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
            .dstStageMask = entering ? VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT : VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
            .srcAccessMask = entering ? any : access, .dstAccessMask = entering ? access : any,
            .oldLayout = entering ? VK_IMAGE_LAYOUT_GENERAL : layout, .newLayout = entering ? layout : VK_IMAGE_LAYOUT_GENERAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = s->image, .subresourceRange = {s->aspect, 0, 1, 0, 1}};
    }
    VkDependencyInfo dep = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                            .imageMemoryBarrierCount = count, .pImageMemoryBarriers = barriers};
    vkCmdPipelineBarrier2(cb, &dep);
}
