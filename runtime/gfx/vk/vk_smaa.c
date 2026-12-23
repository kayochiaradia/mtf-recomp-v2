// Spatial anti-aliasing on the composed frame or before the HUD. Optional depth-based scene shading.
#include <string.h>

#include "base/cfg.h"
#include "base/cfg_hooks.h"
#include "vk_exec.h"
#include "vk_post.h"
#include "vk_retire.h"
#include "vk_scene.h"
#include "smaa/AreaTex.h"
#include "smaa/SearchTex.h"
#include "smaa/programs.h"

enum { EDGE, WEIGHT, BLEND, PASSES };
enum { OFF, LOW, MEDIUM, HIGH };
static struct {
    VkDescriptorSetLayout bindings;
    VkPipelineLayout layout;
    VkPipeline edge[3], weight[3], blend;
    VkSampler linear;
    VkPostImage area, search, work[PASSES];
    uint32_t width, height, failed_w, failed_h;
    uint64_t last_job;
    int tried[3], layout_attempted, initialized, available, uploaded;
} smaa;
static struct {
    VkPostImage source, mask;
    // A frame can span several submissions. Keep identities only, never a pointer into a previous job.
    VkImage color, depth;
    uint32_t zt;
    VkSampler point;
    VkPipeline ao, filter;
    uint32_t width, height;
    uint64_t last_job;
    int attempted, applied;
} scene;
// The replay thread owns this state for the whole frame, including all submissions before present.
static struct {
    int native;
    VkPipe *stencil;
    VkGfxKey key;
    uint64_t volumes, replaced, applied, sources, composites, wide, shared, projected;
} occlusion;
static int wanted, active, before_ui, gtao;
// The frame's choice of effects: read at its first use and kept to its picture (vk_quality_frame_end), so that the
// scene composite and the present of one frame agree when the menu changes a setting between them. Replay thread only.
// doc: docs/dev/reference/vk-backend.md#optional-scene-quality
static struct { int sampled, gtao, level, early; } chosen;

static void choose(void) {
    if (chosen.sampled) return;
    chosen.gtao = __atomic_load_n(&gtao, __ATOMIC_RELAXED);
    chosen.level = vk_smaa_level();
    chosen.early = chosen.level && __atomic_load_n(&before_ui, __ATOMIC_RELAXED);
    chosen.sampled = 1;
}

void vk_quality_frame_end(void) { chosen.sampled = 0; }

static void toggle(void *ctx, const char *key, const char *value) {
    (void)key;
    __atomic_store_n((int *)ctx, !strcmp(value, "1"), __ATOMIC_RELAXED);
}

int vk_scene_smaa(void) { return __atomic_load_n(&before_ui, __ATOMIC_RELAXED) && vk_smaa_level(); }
int vk_scene_gtao(void) { return __atomic_load_n(&gtao, __ATOMIC_RELAXED); }

int vk_smaa_active(void) { return __atomic_load_n(&active, __ATOMIC_RELAXED); }

static void setting(void *ctx, const char *key, const char *value) {
    (void)ctx, (void)key;
    int level = !strcmp(value, "high") ? HIGH : !strcmp(value, "medium") ? MEDIUM : !strcmp(value, "low") ? LOW : OFF;
    __atomic_store_n(&wanted, level, __ATOMIC_RELAXED);
}

int vk_smaa_level(void) { return vk_aa_disabled() ? OFF : __atomic_load_n(&wanted, __ATOMIC_RELAXED); }

void vk_smaa_settings(void) {
    toggle(&before_ui, NULL, cfg_str("smaa-scene"));
    toggle(&gtao, NULL, cfg_str("gtao"));
    cfg_watch("smaa-scene", toggle, &before_ui);
    cfg_watch("gtao", toggle, &gtao);
    setting(NULL, NULL, cfg_choice("smaa"));
    cfg_watch("smaa", setting, NULL);
}

static int shared_layout(void) {
    if (smaa.layout_attempted) return smaa.layout != VK_NULL_HANDLE;
    smaa.layout_attempted = 1;
    VkDescriptorSetLayoutBinding bindings[4];
    for (uint32_t i = 0; i < 4; i++)
        bindings[i] = (VkDescriptorSetLayoutBinding){i, i == 3 ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE :
            VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL};
    VkDescriptorSetLayoutCreateInfo descriptors = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 4, .pBindings = bindings};
    VkPushConstantRange metrics = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 4 * sizeof(float)};
    VkPipelineLayoutCreateInfo layout = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1,
        .pSetLayouts = &smaa.bindings, .pushConstantRangeCount = 1, .pPushConstantRanges = &metrics};
    if (vkCreateDescriptorSetLayout(g_vk.dev, &descriptors, NULL, &smaa.bindings) != VK_SUCCESS ||
        vkCreatePipelineLayout(g_vk.dev, &layout, NULL, &smaa.layout) != VK_SUCCESS) {
        smaa.layout = VK_NULL_HANDLE;
        rt_log("vk scene: compute layout unavailable");
        return 0;
    }
    return 1;
}

static int init(void) {
    VkSamplerCreateInfo sampler = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .minFilter = VK_FILTER_LINEAR,
        .magFilter = VK_FILTER_LINEAR, .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE};
    if (!shared_layout() || vkCreateSampler(g_vk.dev, &sampler, NULL, &smaa.linear) != VK_SUCCESS) return 0;
    VkImageUsageFlags lookup = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (!vk_post_make(&smaa.area, AREATEX_WIDTH, AREATEX_HEIGHT, VK_FORMAT_R8G8_UNORM, lookup) ||
        !vk_post_make(&smaa.search, SEARCHTEX_WIDTH, SEARCHTEX_HEIGHT, VK_FORMAT_R8_UNORM, lookup)) return 0;
    return 1;
}

// Setup prepares all presets. The game requests the ones it needs.
static int programs(int level) {
    int i = level - 1;
    if (!shared_layout()) return 0;
    if (smaa.tried[i]) return smaa.edge[i] && smaa.weight[i] && smaa.blend;
    smaa.tried[i] = 1;
    const uint32_t *e[] = {edges_low, edges_medium, edges_high}, *w[] = {weights_low, weights_medium, weights_high};
    const size_t es[] = {sizeof edges_low, sizeof edges_medium, sizeof edges_high};
    const size_t ws[] = {sizeof weights_low, sizeof weights_medium, sizeof weights_high};
    smaa.edge[i] = vk_post_compute(smaa.layout, e[i], es[i]);
    smaa.weight[i] = vk_post_compute(smaa.layout, w[i], ws[i]);
    if (!smaa.blend) smaa.blend = vk_post_compute(smaa.layout, blend, sizeof blend);
    if (smaa.edge[i] && smaa.weight[i] && smaa.blend) return 1;
    rt_log("vk SMAA: preset %d unavailable, showing the original frame", level);
    return 0;
}

// The job that last used the targets may be the one being recorded: they go when it completes, never waited for.
static void release_work(void) {
    for (int i = 0; i < PASSES; i++) vk_retire_image(&smaa.work[i], smaa.last_job);
    smaa.width = smaa.height = 0;
    smaa.last_job = 0;
}

static int workspace(VkCommandBuffer cb, uint32_t w, uint32_t h) {
    if (smaa.width == w && smaa.height == h) return 1;
    if (smaa.failed_w == w && smaa.failed_h == h) return 0;
    release_work();
    for (int i = 0; i < PASSES; i++) {
        VkImageUsageFlags usage = VK_IMAGE_USAGE_STORAGE_BIT | (i == BLEND ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT :
                                                                 VK_IMAGE_USAGE_SAMPLED_BIT);
        if (!vk_post_make(&smaa.work[i], w, h, VK_FORMAT_R8G8B8A8_UNORM, usage)) {
            release_work();
            smaa.failed_w = w, smaa.failed_h = h;
            rt_log("vk SMAA: cannot allocate %ux%u targets; showing the original frame", w, h);
            return 0;
        }
    }
    for (int i = 0; i < PASSES; i++) vk_post_start(cb, smaa.work[i].img, VK_IMAGE_ASPECT_COLOR_BIT);
    smaa.width = w, smaa.height = h;
    smaa.failed_w = smaa.failed_h = 0;
    return 1;
}

static void lookup(VkCommandBuffer cb, VkJob *job, VkImage image, const void *bytes, size_t size, uint32_t w, uint32_t h) {
    VkBuffer buffer;
    VkDeviceSize offset;
    memcpy(vk_arena_get(job->arena, size, 4, &buffer, &offset), bytes, size);
    vk_post_start(cb, image, VK_IMAGE_ASPECT_COLOR_BIT);
    VkBufferImageCopy copy = {.bufferOffset = offset, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                              .imageExtent = {w, h, 1}};
    vkCmdCopyBufferToImage(cb, buffer, image, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
}

static void dispatch(VkCommandBuffer cb, VkJob *job, int pass, VkPipeline program, const VkImageView inputs[3]) {
    int ao = program == scene.ao || program == scene.filter;
    uint32_t w = ao ? scene.width : smaa.width, h = ao ? scene.height : smaa.height;
    VkImageView destination = !ao ? smaa.work[pass].view :
                              program == scene.ao ? scene.mask.view : scene.source.view;
    VkSampler sampler = ao ? scene.point : smaa.linear;
    VkDescriptorSet set = vk_job_descriptor_set(job, smaa.bindings);
    VkDescriptorImageInfo images[4];
    VkWriteDescriptorSet writes[4];
    for (uint32_t i = 0; i < 4; i++) {
        images[i] = (VkDescriptorImageInfo){i == 3 ? VK_NULL_HANDLE : sampler,
            i == 3 ? destination : inputs[i], VK_IMAGE_LAYOUT_GENERAL};
        writes[i] = (VkWriteDescriptorSet){.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set,
            .dstBinding = i, .descriptorCount = 1, .descriptorType = i == 3 ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE :
            VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &images[i]};
    }
    vkUpdateDescriptorSets(g_vk.dev, 4, writes, 0, NULL);
    float metrics[] = {1.f / w, 1.f / h, (float)w, (float)h};
    if (program == scene.ao && vk_scene_ao_metrics(vk_scene_frame(), vk_scene_on ? scene.depth : VK_NULL_HANDLE,
                                                   w, h, metrics)) occlusion.projected++;
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, program);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, smaa.layout, 0, 1, &set, 0, NULL);
    vkCmdPushConstants(cb, smaa.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof metrics, metrics);
    vkCmdDispatch(cb, (w + 7) / 8, (h + 7) / 8, 1);
    vk_exec_barrier(cb);
}

static int ready(void) {
    if (!smaa.initialized) {
        smaa.initialized = 1;
        smaa.available = init();
        if (!smaa.available) rt_log("vk SMAA: initialization failed; showing the original frame");
    }
    return smaa.available;
}

// doc: docs/dev/reference/vk-present.md#spatial-anti-aliasing
static int smooth(VkCommandBuffer cb, VkJob *job, VkImage frame, VkImageView *view, VkFormat format,
                   uint32_t w, uint32_t h, int level) {
    vk_post_join();
    if (!programs(level) || !ready() || (smaa.last_job == job->seq && (smaa.width != w || smaa.height != h)) ||
        !workspace(cb, w, h)) {
        __atomic_store_n(&active, OFF, __ATOMIC_RELAXED);
        return 0;
    }
    smaa.last_job = job->seq;
    if (!*view && !vk_post_view(frame, format, view)) {
        smaa.available = 0;
        __atomic_store_n(&active, OFF, __ATOMIC_RELAXED);
        rt_log("vk SMAA: frame view unavailable; showing the original frame");
        return 0;
    }
    if (!smaa.uploaded) {
        lookup(cb, job, smaa.area.img, areaTexBytes, AREATEX_SIZE, AREATEX_WIDTH, AREATEX_HEIGHT);
        lookup(cb, job, smaa.search.img, searchTexBytes, SEARCHTEX_SIZE, SEARCHTEX_WIDTH, SEARCHTEX_HEIGHT);
        vk_exec_barrier(cb);
        smaa.uploaded = 1;
    }
    if (vk_smaa_active() != level) {
        const char *names[] = {"off", "low", "medium", "high"};
        rt_log("vk SMAA: %s, %ux%u", names[level], w, h);
        __atomic_store_n(&active, level, __ATOMIC_RELAXED);
    }
    const VkImageView edge_in[] = {*view, smaa.area.view, smaa.search.view};
    const VkImageView weight_in[] = {smaa.work[EDGE].view, smaa.area.view, smaa.search.view};
    const VkImageView blend_in[] = {*view, smaa.work[WEIGHT].view, smaa.search.view};
    dispatch(cb, job, EDGE, smaa.edge[level - 1], edge_in);
    dispatch(cb, job, WEIGHT, smaa.weight[level - 1], weight_in);
    dispatch(cb, job, BLEND, smaa.blend, blend_in);
    VkImageSubresourceLayers layer = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    VkOffset3D end = {(int32_t)w, (int32_t)h, 1};
    VkImageBlit back = {layer, {{0}, end}, layer, {{0}, end}};
    vkCmdBlitImage(cb, smaa.work[BLEND].img, VK_IMAGE_LAYOUT_GENERAL, frame, VK_IMAGE_LAYOUT_GENERAL, 1, &back, VK_FILTER_NEAREST);
    vk_exec_barrier(cb);
    return 1;
}

static void release_scene(void) {
    vk_retire_image(&scene.source, scene.last_job);
    vk_retire_image(&scene.mask, scene.last_job);
    scene.width = scene.height = 0;
    scene.last_job = 0;
}

// Layouts, samplers and programs only. Images and the two lookup uploads belong to replay.
int vk_smaa_prepare(int level, int ao) {
    int ready = !level || programs(level);
    if (ao && !scene.attempted && shared_layout()) {
        scene.attempted = 1;
        VkSamplerCreateInfo info = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
            .minFilter = VK_FILTER_NEAREST, .magFilter = VK_FILTER_NEAREST};
        if (vkCreateSampler(g_vk.dev, &info, NULL, &scene.point) == VK_SUCCESS)
            scene.ao = vk_post_compute(smaa.layout, ambient_occlusion, sizeof ambient_occlusion);
        if (scene.ao) scene.filter = vk_post_compute(smaa.layout, ambient_filter, sizeof ambient_filter);
        if (!scene.filter) rt_log("vk scene: GTAO pipeline unavailable");
    }
    return ready && (!ao || scene.filter);
}

static int prepare_scene(VkRec *r, int *ao) {
    vk_post_join();
    if (!shared_layout()) return 0;
    if (*ao) vk_smaa_prepare(0, 1);
    if (!scene.filter) *ao = 0;
    uint32_t w = r->width, h = r->height;
    VkImageUsageFlags usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                              VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT;
    if (scene.width != w || scene.height != h) {
        if (scene.last_job == r->job->seq) return 0;
        release_scene();
        if (!vk_post_make(&scene.source, w, h, VK_FORMAT_R8G8B8A8_UNORM, usage)) {
            release_scene();
            vk_exec_once("scene memory", "vk scene: cannot allocate scene copy");
            return 0;
        }
        scene.width = w, scene.height = h;
        vk_post_start(r->cb, scene.source.img, VK_IMAGE_ASPECT_COLOR_BIT);
    }
    if (*ao && !scene.mask.img) {
        if (vk_post_make(&scene.mask, w, h, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT))
            vk_post_start(r->cb, scene.mask.img, VK_IMAGE_ASPECT_COLOR_BIT);
        else {
            vk_post_free(&scene.mask);
            vk_exec_once("ao memory", "vk scene: cannot allocate GTAO target");
            *ao = 0;
        }
    }
    scene.last_job = r->job->seq;
    return 1;
}

// doc: docs/dev/reference/vk-backend.md#optional-scene-quality
void vk_quality_clear(VkImage depth) {
    if (!depth || scene.depth == depth) {
        scene.zt = 0;
        occlusion.stencil = NULL;
        occlusion.native = 0;
    }
}

int vk_quality_gtao(void) {
    choose();
    return chosen.gtao;
}

int vk_quality_effects(void) {
    choose();
    return chosen.gtao || chosen.early;
}

static const VkTexView *scene_depth(uint32_t width, uint32_t height) {
    const VkTexView *z = scene.zt ? vk_tex_view(scene.zt, "sampler2D", "ambient occlusion") : NULL;
    return z && z->image == scene.depth && z->aspect == VK_IMAGE_ASPECT_DEPTH_BIT &&
           z->width == width && z->height == height ? z : NULL;
}

// doc: docs/dev/reference/vk-backend.md#optional-scene-quality
// A volume first marks stencil and then darkens the surface. Reuse its own no-colour pipeline for the
// second draw. Depth/stencil operations are dynamic, and the descriptors and all vertex inputs still match.
VkPipe *vk_quality_pass(VkRec *r, VkPipe *p, const VkGfxKey *k) {
    if (!vk_quality_gtao()) return p;
    if (p->roles & VK_AO_SOURCE) occlusion.sources++;
    if (p->roles & VK_AO_COMPOSITE) occlusion.composites++;
    if (p->roles & VK_AO_WIDE) occlusion.wide++;
    if (p->roles & VK_AO_BLUR) occlusion.shared++;
    if (!(p->roles & VK_AO_VOLUME)) return p;
    if (!r->depth || !r->color[1] || !scene.zt || r->depth->image != scene.depth ||
        r->color[1]->image != scene.color) return p;
    if (!(k->channel_mask & 255)) {
        occlusion.key = *k;
        occlusion.stencil = p;
        return p;
    }
    occlusion.volumes++;
    VkPipe *sibling = occlusion.stencil;
    occlusion.stencil = NULL;
    VkGfxKey masked = *k;
    masked.channel_mask &= ~255u;
    masked.blend_enable = 0;
    memset(masked.blend, 0, sizeof masked.blend);
    int ao = 1;
    if (!occlusion.native && sibling && sibling->layout == p->layout && !memcmp(&masked, &occlusion.key, sizeof masked) &&
        !r->color[2] && k->stencil_fmt && vk_state_field(VKS_DS_STENCIL_TEST, g_st.ds) &&
        !vk_state_field(VKS_DS_DEPTH_WRITE, g_st.ds) && scene_depth(r->width, r->height)) {
        if (scene.width != r->width || scene.height != r->height || !scene.mask.img) {
            vk_exec_end_pass(r);
            if (!prepare_scene(r, &ao)) ao = 0;
        }
        if (ao) {
            occlusion.replaced++;
            vk_exec_once("ao volume", "vk scene: GTAO replaces native occlusion colour, retaining stencil");
            return sibling;
        }
    }
    occlusion.native = 1;
    return p;
}

void vk_quality_draw(VkRec *r, int composite) {
    const VkTexView *c = r->color[0], *z = r->depth;
    if (!composite) {
        // Opaque geometry fills four targets. The HDR attachment becomes target zero in later passes.
        if (r->color[2]) c = r->color[2];
        if (!c || c->format != VK_FORMAT_B10G11R11_UFLOAT_PACK32) return;
    }
    const SceneFrame *view = vk_scene_frame();
    const VkViewport *vp = !composite && vk_scene_on && z && z->image == view->depth.image ? &view->viewport : r->vp;
    uint32_t w = r->width, h = r->height;
    if (!c || c->samples != 1 || c->layers != 1 || c->base_level || c->base_layer || c->width != w ||
        c->height != h || !r->nvp || vp->x != 0 || vp->width != (float)w ||
        !((vp->y == 0 && vp->height == (float)h) || (vp->y == (float)h && vp->height == -(float)h))) return;
    if (!composite) {
        if (z && z->depth && z->width == w && z->height == h && !z->base_level && !z->base_layer &&
            z->layers == 1 && z->samples == 1 && vp->minDepth == 0 && vp->maxDepth == 1 &&
            vk_state_compare((int)vk_state_field(VKS_DS_DEPTH_FUNC, g_st.ds)) == VK_COMPARE_OP_LESS) {
            scene.color = c->image;
            scene.depth = z->image;
            scene.zt = g_st.zt;
        }
        return;
    }
    VkRect2D sc = r->recorded_scissors[0];
    if (sc.offset.x || sc.offset.y || sc.extent.width < w || sc.extent.height < h || r->color[1] ||
        !r->post_input || (c->format != VK_FORMAT_R8G8B8A8_UNORM && c->format != VK_FORMAT_R8G8B8A8_SRGB)) return;
    choose();
    int level = !vk_scene_resolved() && chosen.early ? chosen.level : 0;
    const VkTexView *depth = NULL;
    if (vk_quality_gtao() && !occlusion.native && r->post_input == scene.color && (!z || z->image == scene.depth))
        depth = scene_depth(w, h);
    vk_trace_log("scene post: depth view %u, HDR match %d, depth sampled %d", scene.zt,
                 r->post_input == scene.color, depth != NULL);
    int ao = depth != NULL;
    if (vk_quality_gtao() && !ao && !occlusion.native) vk_exec_once("ao depth", "vk scene: no matching depth, skipping GTAO");
    if (!ao && !level) return;
    vk_exec_end_pass(r);
    if (!prepare_scene(r, &ao) || (!ao && !level)) return;
    VkImageSubresourceLayers layer = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    VkImageCopy copy = {layer, {0}, layer, {0}, {w, h, 1}};
    VkCommandBuffer cb = r->cb;
    // Raw copies preserve the encoded bytes of the game's sRGB attachment.
    vkCmdCopyImage(cb, c->image, VK_IMAGE_LAYOUT_GENERAL, scene.source.img, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
    vk_exec_barrier(cb);
    VkPostImage *out = &scene.source;
    if (ao) {
        VkImageView inputs[] = {depth->view, depth->view, depth->view};
        dispatch(cb, r->job, 0, scene.ao, inputs);
        // dispatch ends with the write-to-read barrier. The filter samples the
        // mask only and applies the result to the corresponding source pixel.
        inputs[0] = scene.mask.view;
        dispatch(cb, r->job, 0, scene.filter, inputs);
        occlusion.applied++;
        vk_exec_once("ao active", "vk scene: GTAO on %ux%u", w, h);
    }
    if (level && smooth(cb, r->job, out->img, &out->view, VK_FORMAT_R8G8B8A8_UNORM, w, h, level)) {
        scene.applied = 1;
        vk_exec_once("smaa scene", "vk scene: SMAA before UI on %ux%u", w, h);
    }
    vkCmdCopyImage(cb, out->img, VK_IMAGE_LAYOUT_GENERAL, c->image, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
    vk_exec_barrier(cb);
}

// doc: docs/dev/reference/vk-present.md#spatial-anti-aliasing
void vk_smaa_record(VkCommandBuffer cb, VkJob *job, VkImage picture, VkImageView *view, VkFormat format, uint32_t w,
                    uint32_t h) {
    choose();
    int level = vk_scene_present_resolved() ? 0 : chosen.level, early = chosen.early;
    if (!chosen.gtao && scene.width) {
        if (!early) release_scene();
        else vk_retire_image(&scene.mask, scene.last_job);
    }
    if (!chosen.level && smaa.width) release_work();
    if (!scene.applied) {
        if (level && !early) smooth(cb, job, picture, view, format, w, h, level);
        else __atomic_store_n(&active, OFF, __ATOMIC_RELAXED);
    }
    scene.applied = 0;
}

void vk_smaa_stop(void) {
    if (occlusion.applied || occlusion.volumes)
        rt_log("vk scene: GTAO %llu composites, replaced %llu of %llu native volumes, SSAO %llu sources %llu composites, "
               "wide AO %llu, shared blur %llu", (unsigned long long)occlusion.applied,
               (unsigned long long)occlusion.replaced, (unsigned long long)occlusion.volumes,
               (unsigned long long)occlusion.sources, (unsigned long long)occlusion.composites,
               (unsigned long long)occlusion.wide, (unsigned long long)occlusion.shared);
    if (occlusion.applied)
        rt_log("vk scene: GTAO used the matching projection for %llu of %llu composites",
               (unsigned long long)occlusion.projected, (unsigned long long)occlusion.applied);
    memset(&occlusion, 0, sizeof occlusion);
    chosen.sampled = 0;
    release_scene();
    vkDestroyPipeline(g_vk.dev, scene.filter, NULL);
    vkDestroyPipeline(g_vk.dev, scene.ao, NULL);
    vkDestroySampler(g_vk.dev, scene.point, NULL);
    memset(&scene, 0, sizeof scene);
    if (!smaa.layout_attempted) return;
    release_work();
    vk_post_free(&smaa.area);
    vk_post_free(&smaa.search);
    for (int i = 0; i < 3; i++) {
        vkDestroyPipeline(g_vk.dev, smaa.edge[i], NULL);
        vkDestroyPipeline(g_vk.dev, smaa.weight[i], NULL);
    }
    vkDestroyPipeline(g_vk.dev, smaa.blend, NULL);
    vkDestroySampler(g_vk.dev, smaa.linear, NULL);
    vkDestroyPipelineLayout(g_vk.dev, smaa.layout, NULL);
    vkDestroyDescriptorSetLayout(g_vk.dev, smaa.bindings, NULL);
    __atomic_store_n(&active, OFF, __ATOMIC_RELAXED);
    memset(&smaa, 0, sizeof smaa);
}
