// A draw whose shader samples the colour target it draws into. The console's GPU gives such a read the pixel as it was
// before the draw; Vulkan leaves it undefined (the target may be compressed, and tiles are written while others read).
// The target is copied first and the shader samples the copy. Replay thread only.
// doc: docs/dev/reference/vk-backend.md#a-draw-that-reads-its-own-target
#include <string.h>

#include "vk_exec.h"
#include "vk_post.h"
#include "vk_retire.h"
#include "vk_scale.h"

enum { COPIES = 4, ALIASES = 4 };

typedef struct {
    VkPostImage image;
    VkExtent2D size;
    VkFormat format;
    uint64_t job, used;   // the last job that read it; the order of use
    VkImage from;         // what it holds: this image's level and layer, as of this point of this recording
    uint32_t level, layer, settled;
    uint64_t serial;
    struct {
        VkFormat format;
        VkComponentMapping components;
        VkImageView view;
    } alias[ALIASES];
    unsigned count;
} Copy;

static struct {
    Copy copies[COPIES];
    uint64_t uses;
} fb;

int vk_feedback_same(const VkTexView *sampled, const VkTexView *target) {
    return sampled && target && sampled->image == target->image && sampled->aspect == VK_IMAGE_ASPECT_COLOR_BIT &&
           sampled->type == VK_IMAGE_VIEW_TYPE_2D && target->type == VK_IMAGE_VIEW_TYPE_2D && !sampled->image_3d &&
           sampled->levels == 1 && sampled->base_level == target->base_level &&
           sampled->base_layer == target->base_layer && sampled->samples == 1 && target->samples == 1;
}

static void release(Copy *c) {
    for (unsigned i = 0; i < c->count; i++) vk_retire_view(&c->alias[i].view, c->job);
    vk_retire_image(&c->image, c->job);
    memset(c, 0, sizeof *c);
}

static Copy *copy_for(VkRec *r, VkExtent2D size, VkFormat format) {
    Copy *c = &fb.copies[0];
    for (int i = 0; i < COPIES; i++) {
        Copy *at = &fb.copies[i];
        if (at->image.img && at->format == format && at->size.width == size.width && at->size.height == size.height)
            return at;
        if (at->used < c->used) c = at;
    }
    if (c->image.img) release(c);
    if (!vk_post_target(&c->image, size, format, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                        VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT)) return NULL;
    c->size = size, c->format = format;
    vk_post_start(r->cb, c->image.img, VK_IMAGE_ASPECT_COLOR_BIT);
    return c;
}

static VkImageView alias_of(Copy *c, const VkTexView *v) {
    for (unsigned i = 0; i < c->count; i++)
        if (c->alias[i].format == v->format && !memcmp(&c->alias[i].components, &v->components, sizeof v->components))
            return c->alias[i].view;
    VkImageViewUsageCreateInfo use = {VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO, NULL, VK_IMAGE_USAGE_SAMPLED_BIT};
    VkImageViewCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, &use, 0, c->image.img, VK_IMAGE_VIEW_TYPE_2D,
                                v->format, v->components, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    VkImageView view;
    if (c->count == ALIASES || vkCreateImageView(g_vk.dev, &ci, NULL, &view) != VK_SUCCESS) return VK_NULL_HANDLE;
    c->alias[c->count].format = v->format, c->alias[c->count].components = v->components;
    c->alias[c->count++].view = view;
    return view;
}

VkImageView vk_feedback_view(VkRec *r, const VkTexView *v, const VkTexView *target) {
    VkImage from = v->image;
    VkExtent2D size = {v->width, v->height};
    uint32_t level = v->base_level, layer = v->base_layer;
    if (vk_scale_source(v, &from, &size)) level = layer = 0;   // the scene at the upscaler's smaller size
    // The lights of a scene are up to 24 such draws in a row. Without a barrier between them the console does not
    // promise that one sees what another wrote: they share the copy made for the first.
    for (int i = 0; i < COPIES; i++) {
        Copy *c = &fb.copies[i];
        if (c->image.img && c->from == from && c->level == level && c->layer == layer && c->serial == r->serial &&
            c->settled == r->settled && c->format == target->format && c->job == r->job->seq) return alias_of(c, v);
    }
    // A copy keeps bits: the image takes the target view's format, the sampled view its own over the same bits.
    vk_exec_end_pass(r);
    Copy *c = copy_for(r, size, target->format);
    VkImageView view = c ? alias_of(c, v) : VK_NULL_HANDLE;
    if (!view) {
        vk_exec_once("feedback copy", "vk exec: no copy of a %ux%u target its own draw reads: it reads the target",
                     size.width, size.height);
        return VK_NULL_HANDLE;
    }
    VkImageCopy part = {{VK_IMAGE_ASPECT_COLOR_BIT, level, layer, 1}, {0},
                        {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0}, {size.width, size.height, 1}};
    vkCmdCopyImage(r->cb, from, VK_IMAGE_LAYOUT_GENERAL, c->image.img, VK_IMAGE_LAYOUT_GENERAL, 1, &part);
    vk_exec_barrier(r->cb);
    c->job = r->job->seq, c->used = ++fb.uses;
    c->from = from, c->level = level, c->layer = layer, c->settled = r->settled, c->serial = r->serial;
    vk_trace_log("  its own colour target %ux%u is copied for the draw to read", size.width, size.height);
    return view;
}

void vk_feedback_destroy(void) {
    if (fb.uses) rt_log("vk exec: %llu copies of a colour target for its own draw to read", (unsigned long long)fb.uses);
    for (int i = 0; i < COPIES; i++)
        if (fb.copies[i].image.img) release(&fb.copies[i]);
    memset(&fb, 0, sizeof fb);
}
