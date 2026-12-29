// Frame generation by optical flow: the motion between the game's last two pictures and the pictures between them, on
// any Vulkan 1.3 GPU. Adapted from mkw-recomp's vk_framegen.c (MIT, Copyright (c) 2026 Adrià), whose search and
// synthesis follow SkyboundTotk's rx_framegen.cpp (MIT, Copyright (c) 2026 NotRexed); THIRD_PARTY_NOTICES.md.
// doc: docs/dev/reference/vk-framegen.md#how-it-works
#include "vk_framegen.h"

#include "framegen/programs.h"
#include "vk_exec.h"
#include "vk_post.h"

enum { LEVELS = 3, BLOCK = 16, BINDINGS = 5, SETS = 16 };
enum { LUMA, FLOW_COARSE, FLOW_FINE, FLOW_FULL, MEDIAN, SYNTH, PASSES };

typedef struct { VkPostImage picture, luma[LEVELS]; } Taken;   // full size, a quarter, a sixteenth
typedef struct { uint32_t bad, cells; } Match;                 // fg_flow.comp's counts at full size

static struct {
    VkDescriptorSetLayout bindings;
    VkDescriptorPool pool;
    VkDescriptorSet set[SETS];
    VkPipelineLayout layout;
    VkSampler linear;
    VkPipeline pass[PASSES];
    VkBuf match;
    Taken taken[2];
    VkPostImage found[LEVELS], smooth[LEVELS];   // vectors before and after the median
    VkPostImage made[VK_FG_MAX - 1];
    uint32_t w, h, failed_w, failed_h;
    uint64_t failed_ns;
    VkFormat fmt;
    unsigned cur, sets;
    int tried, ready, have_last, compared;
    uint64_t pairs, pictures, cuts;
} fg;

static VkPipeline program(const uint32_t *words, size_t bytes, const int32_t *constants, uint32_t count) {
    VkSpecializationMapEntry entry[8];
    for (uint32_t i = 0; i < count; i++) entry[i] = (VkSpecializationMapEntry){i, i * 4, 4};
    VkSpecializationInfo spec = {count, entry, count * 4, constants};
    VkShaderModuleCreateInfo mi = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = bytes, .pCode = words};
    VkShaderModule shader;
    if (vkCreateShaderModule(g_vk.dev, &mi, NULL, &shader) != VK_SUCCESS) return VK_NULL_HANDLE;
    VkComputePipelineCreateInfo info = {.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .layout = fg.layout,
        .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                  .module = shader, .pName = "main", .pSpecializationInfo = count ? &spec : NULL}};
    VkPipeline result = vk_pipe_post_compute(&info);
    vkDestroyShaderModule(g_vk.dev, shader, NULL);
    return result;
}

static int layouts(void) {
    VkDescriptorSetLayoutBinding b[BINDINGS];
    for (uint32_t i = 0; i < BINDINGS; i++)
        b[i] = (VkDescriptorSetLayoutBinding){i, i < 3 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER :
            i == 3 ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL};
    VkDescriptorSetLayoutCreateInfo di = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                          .bindingCount = BINDINGS, .pBindings = b};
    VkPushConstantRange push = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 16};
    VkPipelineLayoutCreateInfo li = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1,
        .pSetLayouts = &fg.bindings, .pushConstantRangeCount = 1, .pPushConstantRanges = &push};
    VkDescriptorPoolSize size[] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 3 * SETS},
                                   {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, SETS}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, SETS}};
    VkDescriptorPoolCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = SETS,
                                     .poolSizeCount = 3, .pPoolSizes = size};
    VkSamplerCreateInfo si = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .minFilter = VK_FILTER_LINEAR,
        .magFilter = VK_FILTER_LINEAR, .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE};
    if (vkCreateDescriptorSetLayout(g_vk.dev, &di, NULL, &fg.bindings) != VK_SUCCESS ||
        vkCreatePipelineLayout(g_vk.dev, &li, NULL, &fg.layout) != VK_SUCCESS ||
        vkCreateDescriptorPool(g_vk.dev, &pi, NULL, &fg.pool) != VK_SUCCESS ||
        vkCreateSampler(g_vk.dev, &si, NULL, &fg.linear) != VK_SUCCESS) return 0;
    VkDescriptorSetLayout all[SETS];
    for (int i = 0; i < SETS; i++) all[i] = fg.bindings;
    VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, fg.pool, SETS, all};
    return vkAllocateDescriptorSets(g_vk.dev, &ai, fg.set) == VK_SUCCESS;
}

// The programs, made the first time frame generation is on.
static int init(void) {
    if (fg.tried) return fg.ready;
    fg.tried = 1;
    // Search constants: CELL, HALF, RADIUS, START, STEP, FULL, SPARSE (fg_flow.comp), mkw-recomp's.
    static const int32_t coarse[] = {2, 4, 8, 0, 1, 0, 0}, fine[] = {4, 4, 3, 1, 1, 0, 1}, full[] = {16, 4, 2, 1, 2, 1, 0};
    uint64_t begin = plat_now_ns();
    const char *missing = !g_vk.caps.feat.shaderStorageImageExtendedFormats ? "shaderStorageImageExtendedFormats" :
        !vk_buf_make(&fg.match, sizeof(Match), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                     VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, "frame generation") ||
        !layouts() ? "memory for its layouts" : NULL;
    if (!missing) {
        fg.pass[LUMA] = program(fg_luma, sizeof fg_luma, NULL, 0);
        fg.pass[FLOW_COARSE] = program(fg_flow, sizeof fg_flow, coarse, 7);
        fg.pass[FLOW_FINE] = program(fg_flow, sizeof fg_flow, fine, 7);
        fg.pass[FLOW_FULL] = program(fg_flow, sizeof fg_flow, full, 7);
        fg.pass[MEDIAN] = program(fg_median, sizeof fg_median, NULL, 0);
        fg.pass[SYNTH] = program(fg_synth, sizeof fg_synth, NULL, 0);
        for (int i = 0; i < PASSES; i++) if (!fg.pass[i]) missing = "a compute program";
    }
    if (missing) rt_say("vk framegen: this GPU's driver gave no %s: the game's own frames are shown", missing);
    else rt_log("vk framegen: programs made in %.1f ms", (plat_now_ns() - begin) / 1e6);
    return fg.ready = !missing;
}

static void free_images(void) {
    for (int i = 0; i < 2; i++) {
        vk_post_free(&fg.taken[i].picture);
        for (int l = 0; l < LEVELS; l++) vk_post_free(&fg.taken[i].luma[l]);
    }
    for (int l = 0; l < LEVELS; l++) vk_post_free(&fg.found[l]), vk_post_free(&fg.smooth[l]);
    for (int i = 0; i < VK_FG_MAX - 1; i++) vk_post_free(&fg.made[i]);
    fg.w = fg.h = 0;
}

static uint32_t up(uint32_t n, uint32_t by) { return (n + by - 1) / by; }

// The images for this picture size. The present thread waits for each of its submissions, so the old ones are free.
static int images(VkCommandBuffer cb, const VkFgPicture *p) {
    if (fg.w == p->w && fg.h == p->h && fg.fmt == p->fmt) return 1;
    if (fg.failed_w == p->w && fg.failed_h == p->h && !vk_fg_retry(fg.failed_ns, plat_now_ns())) return 0;
    free_images();
    fg.have_last = 0;
    const VkImageUsageFlags work = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT;
    int ok = 1;
    for (int i = 0; ok && i < 2; i++) {
        ok = vk_post_make(&fg.taken[i].picture, p->w, p->h, p->fmt, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
        for (uint32_t l = 0, by = 1; ok && l < LEVELS; l++, by *= 4)
            ok = vk_post_make(&fg.taken[i].luma[l], up(p->w, by), up(p->h, by), VK_FORMAT_R16_SFLOAT, work);
    }
    for (uint32_t l = 0; ok && l < LEVELS; l++) {
        uint32_t cell = l == LEVELS - 1 ? 2 * BLOCK : BLOCK;
        ok = vk_post_make(&fg.found[l], up(p->w, cell), up(p->h, cell), VK_FORMAT_R16G16_SFLOAT, work) &&
             vk_post_make(&fg.smooth[l], up(p->w, cell), up(p->h, cell), VK_FORMAT_R16G16_SFLOAT, work);
    }
    for (int i = 0; ok && i < VK_FG_MAX - 1; i++)
        ok = vk_post_make(&fg.made[i], p->w, p->h, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    if (!ok) {
        free_images();
        // said once per size: it is tried again every ten seconds. doc: docs/dev/reference/vk-framegen.md#memory
        if (fg.failed_w != p->w || fg.failed_h != p->h)
            rt_say("vk framegen: no GPU memory for %ux%u: the game's own frames are shown until there is", p->w, p->h);
        fg.failed_w = p->w, fg.failed_h = p->h, fg.failed_ns = plat_now_ns();
        return 0;
    }
    for (int i = 0; i < 2; i++) {
        vk_post_start(cb, fg.taken[i].picture.img, VK_IMAGE_ASPECT_COLOR_BIT);
        for (int l = 0; l < LEVELS; l++) vk_post_start(cb, fg.taken[i].luma[l].img, VK_IMAGE_ASPECT_COLOR_BIT);
    }
    for (int l = 0; l < LEVELS; l++) {
        vk_post_start(cb, fg.found[l].img, VK_IMAGE_ASPECT_COLOR_BIT);
        vk_post_start(cb, fg.smooth[l].img, VK_IMAGE_ASPECT_COLOR_BIT);
    }
    for (int i = 0; i < VK_FG_MAX - 1; i++) vk_post_start(cb, fg.made[i].img, VK_IMAGE_ASPECT_COLOR_BIT);
    if (fg.failed_w) rt_log("vk framegen: the GPU has memory for the made pictures now");
    fg.w = p->w, fg.h = p->h, fg.fmt = p->fmt, fg.failed_w = fg.failed_h = 0;
    return 1;
}

static void dispatch(VkCommandBuffer cb, int pass, const VkPostImage *const in[3], const VkPostImage *out, uint32_t w,
                     uint32_t h, const void *push) {
    VkDescriptorSet set = fg.set[fg.sets++];
    VkDescriptorImageInfo image[4];
    VkDescriptorBufferInfo buffer = {fg.match.buf, 0, sizeof(Match)};
    VkWriteDescriptorSet write[BINDINGS];
    for (uint32_t i = 0; i < BINDINGS; i++) {
        if (i < 4) image[i] = (VkDescriptorImageInfo){i < 3 ? fg.linear : VK_NULL_HANDLE, i < 3 ? in[i]->view : out->view,
                                                      VK_IMAGE_LAYOUT_GENERAL};
        write[i] = (VkWriteDescriptorSet){.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = i,
            .descriptorCount = 1, .descriptorType = i < 3 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER :
            i == 3 ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
            .pImageInfo = i < 4 ? &image[i] : NULL, .pBufferInfo = i < 4 ? NULL : &buffer};
    }
    vkUpdateDescriptorSets(g_vk.dev, BINDINGS, write, 0, NULL);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, fg.pass[pass]);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, fg.layout, 0, 1, &set, 0, NULL);
    vkCmdPushConstants(cb, fg.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, 16, push);
    vkCmdDispatch(cb, up(w, 8), up(h, 8), 1);
}

static void take(VkCommandBuffer cb, const VkFgPicture *p, Taken *t) {
    VkImageSubresourceLayers layer = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    VkImageCopy whole = {layer, {0, 0, 0}, layer, {0, 0, 0}, {p->w, p->h, 1}};
    vkCmdCopyImage(cb, p->img, VK_IMAGE_LAYOUT_GENERAL, t->picture.img, VK_IMAGE_LAYOUT_GENERAL, 1, &whole);
    vk_exec_barrier(cb);
    for (uint32_t l = 0, by = 1; l < LEVELS; l++, by *= 4) {
        const VkPostImage *from = l ? &t->luma[l - 1] : &t->picture, *in[] = {from, from, from};
        const int32_t push[4] = {!l, l ? 4 : 1};
        dispatch(cb, LUMA, in, &t->luma[l], up(p->w, by), up(p->h, by), push);
        vk_exec_barrier(cb);
    }
}

static void motion(VkCommandBuffer cb, const Taken *a, const Taken *b) {
    static const int PASS[LEVELS] = {FLOW_FULL, FLOW_FINE, FLOW_COARSE};
    for (int l = LEVELS - 1; l >= 0; l--) {
        uint32_t cell = l == LEVELS - 1 ? 2 * BLOCK : BLOCK, w = up(fg.w, cell), h = up(fg.h, cell);
        // Mean luma difference per pixel of motion away from the start, and for the zero vector outside the search.
        const float push[4] = {(float)(1 << (2 * l)), 0.0001f, 0.003f};
        const VkPostImage *start = l == LEVELS - 1 ? &a->luma[l] : &fg.smooth[l + 1];
        const VkPostImage *in[] = {&a->luma[l], &b->luma[l], start};
        dispatch(cb, PASS[l], in, &fg.found[l], w, h, push);
        vk_exec_barrier(cb);
        const VkPostImage *vectors[] = {&fg.found[l], &fg.found[l], &fg.found[l]};
        dispatch(cb, MEDIAN, vectors, &fg.smooth[l], w, h, push);
        vk_exec_barrier(cb);
    }
}

// doc: docs/dev/reference/vk-framegen.md#how-it-works
unsigned vk_framegen_record(VkCommandBuffer cb, const VkFgPicture *game, unsigned factor) {
    fg.compared = 0;
    if (!init() || !images(cb, game)) return 0;
    fg.sets = 0;
    fg.cur ^= 1;
    const Taken *a = &fg.taken[fg.cur ^ 1], *b = &fg.taken[fg.cur];
    take(cb, game, &fg.taken[fg.cur]);
    int pair = fg.have_last;
    fg.have_last = 1;
    if (!pair || factor < 2) return 0;
    if (factor > VK_FG_MAX) factor = VK_FG_MAX;
    *(Match *)fg.match.a.map = (Match){0};   // the last submission was waited for, and this one is not submitted yet
    motion(cb, a, b);
    const VkPostImage *in[] = {&a->picture, &b->picture, &fg.smooth[0]};
    for (unsigned k = 1; k < factor; k++) {
        const float push[4] = {(float)k / (float)factor, 1.0f / (float)(BLOCK * up(fg.w, BLOCK)),
                               1.0f / (float)(BLOCK * up(fg.h, BLOCK))};
        dispatch(cb, SYNTH, in, &fg.made[k - 1], fg.w, fg.h, push);
    }
    vk_exec_barrier(cb);
    fg.compared = 1, fg.pairs++, fg.pictures += factor - 1;
    return factor - 1;
}

// doc: docs/dev/reference/vk-framegen.md#cuts-and-split-screen
int vk_framegen_cut(void) {
    if (!fg.compared) return 1;
    const Match m = *(const Match *)fg.match.a.map;
    int cut = m.cells && (uint64_t)m.bad * 2 > m.cells;
    if (cut) fg.cuts++;
    return cut;
}

VkFgPicture vk_framegen_made(unsigned k) {
    return (VkFgPicture){fg.made[k].img, VK_FORMAT_R8G8B8A8_UNORM, fg.w, fg.h};
}

int vk_framegen_unable(void) { return (fg.tried && !fg.ready) || fg.failed_w; }

void vk_framegen_reset(void) { fg.have_last = 0; }

void vk_framegen_stop(void) {
    free_images();
    for (int i = 0; i < PASSES; i++) vkDestroyPipeline(g_vk.dev, fg.pass[i], NULL), fg.pass[i] = VK_NULL_HANDLE;
    vkDestroySampler(g_vk.dev, fg.linear, NULL);
    vkDestroyDescriptorPool(g_vk.dev, fg.pool, NULL);
    vkDestroyPipelineLayout(g_vk.dev, fg.layout, NULL);
    vkDestroyDescriptorSetLayout(g_vk.dev, fg.bindings, NULL);
    if (fg.match.buf) vk_buf_free(&fg.match);
    fg.linear = VK_NULL_HANDLE, fg.pool = VK_NULL_HANDLE, fg.layout = VK_NULL_HANDLE, fg.bindings = VK_NULL_HANDLE;
    fg.tried = fg.ready = fg.have_last = fg.compared = 0;
    fg.failed_w = fg.failed_h = 0;
}

void vk_framegen_stats_log(void) {
    if (fg.pairs) rt_log("vk framegen: %llu pictures made between %llu pairs of the game's; %llu pairs were a cut",
                         (unsigned long long)fg.pictures, (unsigned long long)fg.pairs, (unsigned long long)fg.cuts);
    fg.pairs = fg.pictures = fg.cuts = 0;
}
