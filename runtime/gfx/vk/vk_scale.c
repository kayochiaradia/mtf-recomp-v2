// Keep guest memory and the window at output resolution. The scene's private MRTs have the precise size
// approved by the selected provider. Samples inside the view use matching aliases of those same smaller images.
// doc: docs/dev/reference/vk-backend.md#the-scene-producer
#include <math.h>
#include <string.h>
#include "vk_post.h"
#include "vk_retire.h"
#include "vk_scale.h"

enum { LIGHT = 2, DEPTH = 4, TARGETS = 5, VIEWS = 12 };
typedef struct {
    VkImage original;
    VkPostImage image;
    VkFormat format;
    VkImageAspectFlags aspects;
    struct {
        VkComponentMapping components;
        VkFormat format;
        VkImageAspectFlags aspect;
        VkImageViewType type;
        VkImageView view;
    } alias[VIEWS];
    unsigned count;
} Target;

static struct {
    Target targets[TARGETS];
    VkExtent2D render, display;
    uint64_t job, scaled, draws;
    float x, y;
    int active;
} scale;

// The last job that used the targets goes on with them; they are destroyed once it completed (vk_retire.c).
static void release(void) {
    for (int i = 0; i < TARGETS; i++) {
        Target *t = &scale.targets[i];
        for (unsigned j = 0; j < t->count; j++) vk_retire_view(&t->alias[j].view, scale.job);
        vk_retire_image(&t->image, scale.job);
    }
    memset(scale.targets, 0, sizeof scale.targets);
    scale.render = (VkExtent2D){0};
    scale.active = 0, scale.job = 0;
}

static int allocate(VkRec *r, const SceneFrame *f, const VkTexView **views) {
    int reuse = !memcmp(&scale.render, &f->render, sizeof scale.render);
    for (int i = 0; i < TARGETS; i++) reuse &= views[i]->format == scale.targets[i].format;
    if (reuse) return 1;
    if (scale.job && scale.job == r->job->seq) return 0;
    VkFormatProperties props;
    vkGetPhysicalDeviceFormatProperties(g_vk.pd, views[DEPTH]->format, &props);
    VkFormatFeatureFlags blit = VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT;
    if ((props.optimalTilingFeatures & blit) != blit) {   // the capability table's depth-blit row (vk-caps.md)
        vk_exec_once("scaled depth", "vk scene: depth format %d cannot be restored after scaling on this device "
                     "(no blit, capability row depth-blit): with the upscaler's quality below native the scene is the "
                     "game's own, at the output size and without jitter", (int)views[DEPTH]->format);
        return 0;
    }
    release();
    for (int i = 0; i < TARGETS; i++) {
        Target *t = &scale.targets[i];
        const VkTexView *v = views[i];
        t->format = v->format;
        t->aspects = v->aspect | (v->stencil ? VK_IMAGE_ASPECT_STENCIL_BIT : 0);
        VkImageUsageFlags usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
            VK_IMAGE_USAGE_TRANSFER_DST_BIT | (i == DEPTH ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT :
                                                            VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
        if (!vk_post_target(&t->image, f->render, t->format, usage, v->aspect,
                            i == DEPTH ? 0 : VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT)) {
            release();
            vk_exec_once("scene MRT", "vk scene: no memory for %ux%u reduced targets", f->render.width, f->render.height);
            return 0;
        }
    }
    for (int i = 0; i < TARGETS; i++)
        vk_post_start(r->cb, scale.targets[i].image.img, scale.targets[i].aspects);
    scale.render = f->render;
    rt_log("vk scene: rasterizing geometry at %ux%u, post and interface at %ux%u", f->render.width, f->render.height,
           f->color.rect.extent.width, f->color.rect.extent.height);
    return 1;
}

// doc: docs/dev/reference/vk-backend.md#the-scene-producer
int vk_scale_compatible(const VkRec *r, const SceneFrame *f) {
    // The crowd is drawn before anything that reads c5: its frames get their camera some draws later, as at native size.
    if ((f->camera_state != SCENE_CAMERA_OK && f->camera_state != SCENE_NO_C5_WRITER) || !f->color.image ||
        f->color.format != VK_FORMAT_B10G11R11_UFLOAT_PACK32 || !f->cleared || !f->render.width ||
        f->color.rect.offset.x || f->color.rect.offset.y || r->color[4] || !r->color[LIGHT] ||
        r->color[LIGHT]->image != f->color.image) return 0;
    VkExtent2D display = f->color.rect.extent;
    if (display.width == f->render.width && display.height == f->render.height) return 0;
    const VkTexView *views[] = {r->color[0], r->color[1], r->color[2], r->color[3], r->depth};
    for (int i = 0; i < TARGETS; i++) {
        const VkTexView *v = views[i];
        if (!v || v->base_layer || v->base_level || v->samples != 1 || v->layers != 1 ||
            v->width != display.width || v->height != display.height) return 0;
    }
    return 1;
}

// All five attachments have just been cleared. Copy each aspect once, preserving depth and stencil.
// doc: docs/dev/reference/vk-backend.md#the-scene-producer
int vk_scale_begin(VkRec *r, const SceneFrame *f) {
    VkExtent2D display = f->color.rect.extent;
    const VkTexView *views[] = {r->color[0], r->color[1], r->color[2], r->color[3], r->depth};
    vk_exec_end_pass(r);
    if (!allocate(r, f, views)) return 0;
    scale.display = display;
    scale.x = (float)f->render.width / display.width;
    scale.y = (float)f->render.height / display.height;
    scale.job = r->job->seq;
    for (int i = 0; i < TARGETS; i++) {
        Target *t = &scale.targets[i];
        t->original = views[i]->image;
        for (unsigned mask = t->aspects; mask; mask &= mask - 1) {
            VkImageSubresourceLayers layer = {mask & (0u - mask), 0, 0, 1};
            VkImageCopy copy = {layer, {0}, layer, {0}, {f->render.width, f->render.height, 1}};
            vkCmdCopyImage(r->cb, t->original, VK_IMAGE_LAYOUT_GENERAL, t->image.img, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
        }
    }
    vk_exec_barrier(r->cb);
    scale.active = 1;
    scale.scaled++;
    return 1;
}

static Target *lookup(const VkTexView *v) {
    if (!v || v->base_layer || v->base_level || v->layers != 1 || v->samples != 1) return NULL;
    for (int i = 0; i < TARGETS; i++)
        if (scale.targets[i].original == v->image) return &scale.targets[i];
    return NULL;
}

VkImageView vk_scale_sample(const VkTexView *v) {
    Target *t = scale.active ? lookup(v) : NULL;
    if (!t) return v->view;
    for (unsigned i = 0; i < t->count; i++)
        if (t->alias[i].format == v->format && t->alias[i].aspect == v->aspect && t->alias[i].type == v->type &&
            !memcmp(&t->alias[i].components, &v->components, sizeof v->components)) return t->alias[i].view;
    VkImageViewUsageCreateInfo sample = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO,
                                        .usage = VK_IMAGE_USAGE_SAMPLED_BIT};
    VkImageViewCreateInfo info = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .pNext = &sample,
        .image = t->image.img, .viewType = v->type, .format = v->format, .components = v->components,
        .subresourceRange = {v->aspect, 0, 1, 0, 1}};
    unsigned i = t->count;
    if (i == VIEWS || vkCreateImageView(g_vk.dev, &info, NULL, &t->alias[i].view) != VK_SUCCESS) {
        vk_exec_once("scaled view", "vk scene: reduced attachment cannot make a sampled alias");
        return v->view;
    }
    t->alias[i].components = v->components;
    t->alias[i].format = v->format, t->alias[i].aspect = v->aspect, t->alias[i].type = v->type;
    t->count++;
    return t->alias[i].view;
}

int vk_scale_source(const VkTexView *v, VkImage *image, VkExtent2D *size) {
    const Target *t = scale.active ? lookup(v) : NULL;
    if (!t) return 0;
    *image = t->image.img, *size = scale.render;
    return 1;
}

static int on_scene(const VkRec *r) {
    return scale.active && r->depth && r->depth->image == scale.targets[DEPTH].original;
}

// The camera and the later full-screen light pass reconstruct normalized coordinates from FragCoord.
// Both store a reciprocal source size. Only upload a private copy when both components match this exact view.
int vk_scale_camera(const VkRec *r, const VkBinding *b, VkRange range, uint8_t data[1024]) {
    if (!on_scene(r) || !range.addr || b->written) return 0;
    unsigned at;
    if (b->bank == 5 && range.size == 1024) at = 0x2c0;
    else if (b->bank == 4 && range.size == 512) at = 0x50;
    else return 0;
    uint64_t available;
    const uint8_t *src = gfx_gpu_to_host(range.addr, &available);
    if (!src || available < range.size) return 0;
    float inv[2];
    memcpy(inv, src + at, sizeof inv);
    if (!vk_scale_inverse(inv, scale.display, scale.render)) return 0;
    memcpy(data, src, (size_t)range.size);
    memcpy(data + at, inv, sizeof inv);
    return 1;
}

VkImageView vk_scale_depth(VkImageView original) { return scale.active ? scale.targets[DEPTH].image.view : original; }
VkImageView vk_scale_light(VkImageView original) { return scale.active ? scale.targets[LIGHT].image.view : original; }

void vk_scale_rendering(VkRec *r, VkRenderingInfo *info, VkRenderingAttachmentInfo color[8],
                        VkRenderingAttachmentInfo *depth, VkRenderingAttachmentInfo *stencil) {
    if (!on_scene(r)) return;
    scale.job = r->job->seq;
    info->renderArea.extent = scale.render;
    for (unsigned i = 0; i < info->colorAttachmentCount; i++) {
        Target *t = lookup(r->color[i]);
        if (t) color[i].imageView = t->image.view;
    }
    depth->imageView = stencil->imageView = scale.targets[DEPTH].image.view;
}

void vk_scale_viewports(VkRec *r) {
    if (!on_scene(r)) return;
    for (unsigned i = 0; i < r->nvp; i++) {
        VkViewport *v = &r->vp[i];
        v->x *= scale.x, v->width *= scale.x;
        v->y *= scale.y, v->height *= scale.y;
    }
    scale.draws++;
}

static int32_t edge(int64_t coord, uint32_t from, uint32_t to) {
    if (coord <= 0) return 0;
    if (coord >= from) return (int32_t)to;
    return (int32_t)((coord * to + from / 2) / from);
}

VkRect2D vk_scale_rect(VkRect2D rect, VkExtent2D from, VkExtent2D to) {
    int32_t x = edge(rect.offset.x, from.width, to.width), y = edge(rect.offset.y, from.height, to.height);
    int32_t x1 = edge((int64_t)rect.offset.x + rect.extent.width, from.width, to.width);
    int32_t y1 = edge((int64_t)rect.offset.y + rect.extent.height, from.height, to.height);
    return (VkRect2D){{x, y}, {(uint32_t)(x1 - x), (uint32_t)(y1 - y)}};
}

int vk_scale_inverse(float inv[2], VkExtent2D display, VkExtent2D render) {
    if (!(fabsf(inv[0] * display.width - 1) < 1e-5f && fabsf(inv[1] * display.height - 1) < 1e-5f)) return 0;
    inv[0] = 1.0f / render.width, inv[1] = 1.0f / render.height;
    return 1;
}

// doc: docs/dev/reference/vk-backend.md#texture-detail-in-the-reduced-view
float vk_scale_bias(VkExtent2D display, VkExtent2D render) {
    if (!display.width || !render.width || render.width >= display.width) return 0;
    return log2f((float)render.width / display.width);
}

float vk_scale_texture_bias(const VkRec *r, const VkTexView *v) {
    return on_scene(r) && v->levels > 1 && !v->depth && !v->integer ? vk_scale_bias(scale.display, scale.render) : 0;
}

VkRect2D vk_scale_scissor(const VkRec *r, VkRect2D rect) {
    return on_scene(r) ? vk_scale_rect(rect, scale.display, scale.render) : rect;
}

// doc: docs/dev/reference/vk-backend.md#the-scene-producer
int vk_scale_output(ViewSurface *out) {
    if (!scale.active) return 0;
    const Target *t = &scale.targets[LIGHT];
    *out = (ViewSurface){.image = t->image.img, .view = t->image.view, .format = t->format,
                         .extent = scale.render, .rect = {{0, 0}, scale.render}, .aspect = VK_IMAGE_ASPECT_COLOR_BIT};
    return 1;
}

// Restore the depth seen by scene shading and any subsequent 3D HUD element. They retain the game's sizes.
void vk_scale_finish(VkRec *r, const SceneFrame *f) {
    if (!scale.active) return;
    Target *t = &scale.targets[DEPTH];
    VkOffset3D src = {(int)scale.render.width, (int)scale.render.height, 1};
    VkOffset3D dst = {(int)scale.display.width, (int)scale.display.height, 1};
    for (unsigned mask = t->aspects; mask; mask &= mask - 1) {
        VkImageSubresourceLayers layer = {mask & (0u - mask), 0, 0, 1};
        VkImageBlit blit = {layer, {{0}, src}, layer, {{0}, dst}};
        vkCmdBlitImage(r->cb, t->image.img, VK_IMAGE_LAYOUT_GENERAL, f->depth.image, VK_IMAGE_LAYOUT_GENERAL, 1,
                       &blit, VK_FILTER_NEAREST);
    }
    vk_exec_barrier(r->cb);
    scale.job = r->job->seq;
    scale.active = 0;
}

void vk_scale_present(void) { scale.active = 0; }

int vk_scale_original(VkImage image) {
    for (int i = 0; scale.active && image && i < TARGETS; i++)
        if (scale.targets[i].original == image) return 1;
    return 0;
}
void vk_scale_stop(void) {
    if (scale.scaled) rt_log("vk scene: %llu reduced views, %llu draws at render resolution",
                             (unsigned long long)scale.scaled, (unsigned long long)scale.draws);
    if (scale.render.width) release();
    memset(&scale, 0, sizeof scale);
}
