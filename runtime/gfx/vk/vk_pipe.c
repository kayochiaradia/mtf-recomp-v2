// Pipelines: one per draw state that Vulkan 1.3 cannot change dynamically, made on first use on the replay thread,
// kept for the run and in the driver's pipeline cache on disk. doc: docs/dev/reference/vk-pipelines.md
//
// Everything Vulkan 1.3 can set at draw time is dynamic (viewports, scissors, cull mode, front face, topology within
// its class, depth and stencil tests, vertex strides, depth bias, blend constants, stencil masks and reference, line
// width, primitive restart, rasterizer discard). The key (VkGfxKey) holds the rest: the shaders, the vertex attribute
// formats the vertex shader reads, the attachments' formats, blending per target, the channel masks, the sample count
// and mask, alpha to coverage, depth clamp, the polygon mode, the point size and the device's depth range mode.
// A pipeline layout has one descriptor set: each stage's bindings in its own range (vk_shader.c renumbers them).
//
// Graphics pipelines are kept by translation (the made table): the key with each stage's translation number
// (VkShader.tid) for the game shader's id, so that one made ahead of its draw from the key list (vk_pipe_prewarm.c),
// before any of the game's shaders exists, is the one the draw finds. The draws' table (g_pipes, by the game's shader
// ids, the replay thread's alone) points into it. doc: docs/dev/reference/vk-pipelines.md#made-ahead
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <nmmintrin.h>

#include "base/cfg.h"
#include "vk_int.h"
#include "vk_court.h"

typedef struct PipeEntry { VkGfxKey key; uint64_t cs; VkPipe p; struct PipeEntry *next; } PipeEntry;
typedef struct LayoutEntry {
    VkShaderStageFlags push;   // the stage a viewport correction is pushed to (a vp_fix pipeline's layout); 0 none
    VkDescriptorSetLayout set;
    VkPipelineLayout layout;
    uint32_t nwrites;
    int push_descriptors;
    struct LayoutEntry *next;
    uint32_t binding[];   // count 1, no immutable samplers. Binding number, stage and type are the variable fields.
} LayoutEntry;

// A graphics pipeline by translation: being made by one thread (others wait), or made (its pipeline, or none when
// making it failed: retry when that was ahead of its draw, which then makes it itself). It owns the pipeline.
typedef struct MadeEntry {
    VkGfxKey key;                        // shader[]: translation numbers
    VkPipeline pipe;
    uint8_t making, ahead, used, retry;  // being made; made ahead of its draw; a draw took it; failed ahead
    struct MadeEntry *next;
} MadeEntry;

// A compute pipeline by translation: made ahead by the prewarm, or at the first dispatch of any game shader with that
// translation (its layout is by translation too). It owns the pipeline. retry: made ahead and failed, its dispatch makes it.
typedef struct CsEntry {
    uint64_t tid;
    VkPipeline pipe;
    uint8_t making, retry;
    struct CsEntry *next;
} CsEntry;

enum { BUCKETS = 4096 };
static PipeEntry *g_pipes[BUCKETS], *g_last_graphics;
static CsEntry *g_cs_tab[256];
static MadeEntry *g_made_tab[BUCKETS];
static LayoutEntry *g_layouts[BUCKETS];
static PlatMutex g_made_lock;            // g_made_tab, g_layouts, the counters of waits; never held while making one
static PlatCond g_made_cond;             // an entry was made
static uint64_t g_waits, g_wait_ns, g_wait_max, g_used;   // draws that waited for one being made ahead; took one
static VkPipelineCache g_cache;
// The replay thread's own pipelines: made, failed, their time and the longest (vk_pipe_stats). g_made_all counts
// every pipeline put into the cache, ahead too (the saver's).
static uint64_t g_made, g_made_all, g_failed, g_ns, g_max_ns, g_cache_loaded;
static char g_cache_path[1200];
static int g_saved;
// Pipelines are made into g_cache holding g_cache_use shared; a save copies the cache's data holding it exclusive, so
// no pipeline is being made into the cache while the driver reads it. Vulkan allows both at once, but Intel's Windows
// driver crashed on it (totk-pc-recomp issue 681): the lock is taken on every driver. Lock order: g_save_lock, then
// g_cache_use; the saver's g_saver_lock is never held across either.
static PlatRwLock g_cache_use;
static PlatMutex g_save_lock;            // one save at a time
static uint64_t g_last_new_ns;           // when the last pipeline was made (plat_now_ns)
static size_t g_cache_bytes;             // the cache's size and content as last read from the file or written to it
static uint64_t g_cache_hash;
// Creations the driver says its cache did not hold (or does not say), and those the last write covers.
static uint64_t g_missed, g_missed_written;

// CRC32C selects an in-memory bucket. Both tables compare the complete key before returning a pipeline.
// doc: docs/dev/reference/vk-pipelines.md#dynamic-state-and-the-key
static uint32_t key_hash(const VkGfxKey *key) {
    _Static_assert(sizeof *key % sizeof(uint64_t) == 0, "hash every byte of the graphics key");
    const uint8_t *bytes = (const uint8_t *)key;
    uint64_t crc = 0;
    for (size_t offset = 0; offset < sizeof *key; offset += sizeof(uint64_t)) {
        uint64_t word;
        memcpy(&word, bytes + offset, sizeof word);
        crc = _mm_crc32_u64(crc, word);
    }
    return (uint32_t)crc;
}

VkDescriptorType vk_pipe_desc_type(int kind) {
    switch (kind) {
    case VKB_UNIFORM_BANK:
    case VKB_VIEWPORT_FIX: return VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    case VKB_TEXTURE: return VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    case VKB_IMAGE: return VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    default: return VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;   // bank words, storage
    }
}

// The stage before the rasteriser: geometry, else tessellation evaluation, else vertex (NVN stage numbers).
static int last_raster_stage(VkShader *const st[6]) { return st[2] ? 2 : st[4] ? 4 : 0; }

// doc: docs/dev/reference/vk-caps.md#viewport-limits
// The stage a vp_fix pipeline pushes viewport 0's correction to (its last stage before the rasteriser); 0 for others.
static VkShaderStageFlags push_stage(const VkGfxKey *k, VkShader *const st[6]) {
    return k->vp_fix && st[0] ? vk_shader_vk_stage(last_raster_stage(st)) : 0;
}

// A program's layout depends on its descriptor interface and push range. Sharing identical layouts lets
// programs reuse either stage library and avoids a linear search through tens of thousands of programs.
// doc: docs/dev/reference/vk-pipelines.md#programs-from-the-game
static LayoutEntry *layout_for(VkShader *const st[6], VkShaderStageFlags push) {
    uint32_t sig[6 * VK_STAGE_BINDINGS], n = 0, hash = push;
    for (int k = 0; k < 6; k++)
        for (int i = 0; st[k] && i < st[k]->nbind; i++) {
            const VkBinding *b = &st[k]->bind[i];
            sig[n] = b->binding | ((uint32_t)st[k]->stage << 16) | ((uint32_t)vk_pipe_desc_type(b->kind) << 24);
            hash = _mm_crc32_u32(hash, sig[n++]);
        }
    size_t bytes = n * sizeof *sig;
    LayoutEntry **bucket = &g_layouts[hash & (BUCKETS - 1)];
    plat_mutex_lock(&g_made_lock);
    LayoutEntry *e = *bucket;
    while (e && (e->push != push || e->nwrites != n || memcmp(e->binding, sig, bytes))) e = e->next;
    if (!e) {
        VkDescriptorSetLayoutBinding b[6 * VK_STAGE_BINDINGS];
        for (uint32_t i = 0; i < n; i++)
            b[i] = (VkDescriptorSetLayoutBinding){sig[i] & 65535, (VkDescriptorType)(sig[i] >> 24), 1,
                                                   vk_shader_vk_stage((sig[i] >> 16) & 255), NULL};
        e = calloc(1, sizeof *e + bytes);
        if (!e) rt_fatal("vk pipe: no memory for a pipeline layout");
        memcpy(e->binding, sig, bytes);
        e->push = push;
        VkDescriptorSetLayoutCreateInfo si = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0, n, b};
        e->push_descriptors = n && n <= g_vk.caps.max_push_descriptors && vkCmdPushDescriptorSetKHR;
        if (e->push_descriptors) si.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
        VK_CHECK(vkCreateDescriptorSetLayout(g_vk.dev, &si, NULL, &e->set));
        VkPushConstantRange pc = {push, 0, VK_POSITION_FIX_BYTES};   // within the 128 bytes every device has
        VkPipelineLayoutCreateInfo li = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 1, &e->set,
                                         push ? 1u : 0u, push ? &pc : NULL};
        VK_CHECK(vkCreatePipelineLayout(g_vk.dev, &li, NULL, &e->layout));
        e->nwrites = n;
        e->next = *bucket, *bucket = e;
    }
    plat_mutex_unlock(&g_made_lock);
    return e;
}

static void fill_pipe(VkPipe *p, LayoutEntry *l, VkShader *const st[6]) {
    p->layout = l->layout, p->set_layout = l->set, p->nwrites = l->nwrites, p->push = l->push;
    p->push_descriptors = l->push_descriptors;
    for (int k = 0; k < 5; k++) p->stage[k] = st[k];
}

static VkPipelineShaderStageCreateInfo stage_info(VkShader *s, VkShaderModule m, VkSpecializationInfo *spec,
                                                  VkPipelineShaderStageRequiredSubgroupSizeCreateInfo *sub) {
    VkPipelineShaderStageCreateInfo i = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    i.stage = vk_shader_vk_stage(s->stage), i.module = m, i.pName = "main", i.pSpecializationInfo = spec;
    if (s->pin_warp32) {
        *sub = (VkPipelineShaderStageRequiredSubgroupSizeCreateInfo){
            VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO, NULL, 32};
        i.pNext = sub;
    }
    return i;
}

static void count_miss(VkResult r, const VkPipelineCreationFeedback *f) {
    const VkFlags hit = VK_PIPELINE_CREATION_FEEDBACK_VALID_BIT |
                        VK_PIPELINE_CREATION_FEEDBACK_APPLICATION_PIPELINE_CACHE_HIT_BIT;
    if (r == VK_SUCCESS && (f->flags & hit) != hit) __atomic_add_fetch(&g_missed, 1, __ATOMIC_RELAXED);
}

static VkResult cached_compute(const VkComputePipelineCreateInfo *info, VkPipeline *out) {
    VkPipelineCreationFeedback f = {0};
    VkPipelineCreationFeedbackCreateInfo fi = {VK_STRUCTURE_TYPE_PIPELINE_CREATION_FEEDBACK_CREATE_INFO, info->pNext, &f,
                                               0, NULL};
    VkComputePipelineCreateInfo ci = *info;
    ci.pNext = &fi;
    plat_rw_lock_shared(&g_cache_use);
    VkResult r = vkCreateComputePipelines(g_vk.dev, g_cache, 1, &ci, NULL, out);
    count_miss(r, &f);
    plat_rw_unlock_shared(&g_cache_use);
    return r;
}

static void cache_added(void) {
    __atomic_store_n(&g_last_new_ns, plat_now_ns(), __ATOMIC_RELAXED);
    __atomic_add_fetch(&g_made_all, 1, __ATOMIC_RELAXED);
}

// Host passes use the same driver cache and exclusion against saving, without creating guest key records.
// doc: docs/dev/reference/vk-pipelines.md#post-processing
VkPipeline vk_pipe_post_compute(const VkComputePipelineCreateInfo *info) {
    VkPipeline result = VK_NULL_HANDLE;
    VkResult r = cached_compute(info, &result);
    if (r != VK_SUCCESS) {
        rt_log("vk pipe: post-processing pipeline unavailable: %s", vk_result_name(r));
        return VK_NULL_HANDLE;
    }
    cache_added();
    return result;
}

// After making a pipeline. ahead: on a prewarm thread (counted there; its failure is made again by the draw);
// otherwise on the replay thread (its own counts, a hitch past 17 ms).
static void timed(uint64_t t0, VkResult r, const char *what, const char *key, int ahead) {
    uint64_t ns = plat_now_ns() - t0;
    if (r == VK_SUCCESS) cache_added();
    if (ahead) {
        if (r != VK_SUCCESS)
            rt_log("vk pipe: making a %s pipeline (%s) ahead of its draw failed: %s; its draw makes it", what, key,
                   vk_result_name(r));
        return;
    }
    g_ns += ns;
    if (ns > g_max_ns) g_max_ns = ns;
    if (r == VK_SUCCESS) {
        g_made++;
        if (ns > 17000000) rt_log("vk pipe: a %s pipeline (%s) took %.1f ms to make: a hitch", what, key, ns / 1e6);
    } else {
        g_failed++;
        rt_log("vk pipe: making a %s pipeline (%s) failed: %s; its draws are skipped", what, key, vk_result_name(r));
    }
}

// doc: docs/dev/reference/vk-caps.md#clip-depth
unsigned vk_pipe_position_fixes(const VkGfxKey *k) {
    unsigned fixes = k->vp_fix ? VK_POSITION_XY : 0;
    if (k->depth_minus_one && !g_vk.caps.depth_clip_control) fixes |= VK_POSITION_Z;
    return fixes;
}

void vk_pipe_integer_attributes(const VkGfxKey *k, const VkShader *vs, VkSpirvChange *c) {
    for (uint32_t loc = 0; loc < 16; loc++) {
        if (!(vs->inputs_mask >> loc & 1)) continue;
        uint32_t w = k->vattr[loc];
        int kind = vk_format_int_kind(vk_state_vertex_format((int)vk_state_field(VKS_VATTR_FORMAT, (const uint8_t *)&w)));
        c->uint_in |= (kind == 1) << loc, c->sint_in |= (uint32_t)(kind == 2) << loc;
    }
}

// Only the last stage can correct Position. Earlier stages pass the game's coordinates on unchanged.
static VkShaderModule stage_module(int i, VkShader *const st[6], const VkGfxKey *k, const VkProgramRec *program) {
    static int init_in = -1;   // --vk-unwritten-inputs: a demoted input reads (0, 0, 0, 1), as on the console
    int in = __atomic_load_n(&init_in, __ATOMIC_RELAXED);   // the replay and the prewarm's threads
    if (in < 0) __atomic_store_n(&init_in, in = (int)cfg_int("vk-unwritten-inputs"), __ATOMIC_RELAXED);
    VkSpirvChange c = {.init_in = (uint32_t)in};
    if (i == last_raster_stage(st)) c.fix_position = vk_pipe_position_fixes(k);
    if (i == 0) {   // integer attribute formats: integer inputs
        if (program) c.uint_in = program->uint_inputs & st[0]->inputs_mask;
        else vk_pipe_integer_attributes(k, st[0], &c);
    } else if (i == 2 && st[2]->passthrough) {   // copies of the generics the stage before writes (and the next reads)
        const VkShader *prev = st[4] ? st[4] : st[0];
        uint32_t written = prev->outputs_generic, read = st[1] ? st[1]->inputs_mask : 0;
        c.demote_in = ~written, c.demote_out = ~(written | read);
    } else if (i == 1) {   // inputs no stage before writes; outputs to targets that are not set (dropped, as on NVN)
        const VkShader *prev = st[2] ? st[2] : st[4] ? st[4] : st[0];
        uint32_t written = prev->outputs_generic | (st[2] && st[2]->passthrough ? st[1]->inputs_mask : 0);
        c.demote_in = st[1]->inputs_mask & ~written;
        for (uint32_t t = 0; !program && t < 8; t++)
            if ((st[1]->outputs_mask >> (4 * t) & 15) && !k->color_fmt[t]) c.demote_out |= 1u << t;
    }
    return vk_shader_module(st[i], &c);
}

// The vertex input: the attributes the vertex shader reads; one without a format reads (0, 0, 0, 1) from the default binding (16, or a free one on a device with 16: vk-caps.md#vertex-bindings).
typedef struct { VkVertexInputAttributeDescription at[32]; VkVertexInputBindingDescription bd[17]; } VertexInput;

static VkPipelineVertexInputStateCreateInfo vertex_input(const VkGfxKey *k, const VkShader *vs, VertexInput *v) {
    VkVertexInputAttributeDescription *at = v->at;
    VkVertexInputBindingDescription *bd = v->bd;
    uint32_t nat = 0, nbd = 0, used_streams = 0, need_default = 0, no_default = 0;
    uint32_t maxb = g_vk.caps.limits.maxVertexInputBindings;
    uint32_t def = vk_state_default_binding(vk_state_used_streams(k), maxb);
    for (uint32_t loc = 0; loc < 16; loc++) {
        if (!(vs->inputs_mask >> loc & 1)) continue;
        uint32_t w = k->vattr[loc];
        uint32_t fmt = vk_state_field(VKS_VATTR_FORMAT, (const uint8_t *)&w);
        VkFormat vf = vk_state_vertex_format((int)fmt);
        if (!fmt || !vf) {
            if (fmt) rt_log("vk pipe: vertex attribute %u has format %s, which has no Vulkan vertex format: it reads "
                            "(0, 0, 0, 1)", loc, vk_format_name((int)fmt));
            if (def >= maxb) {   // no free binding: the attribute is left undescribed (said below)
                no_default = 1;
                continue;
            }
            at[nat++] = (VkVertexInputAttributeDescription){loc, def, VK_FORMAT_R32G32B32A32_SFLOAT, 0};
            need_default = 1;
            continue;
        }
        uint32_t stream = vk_state_field(VKS_VATTR_STREAM, (const uint8_t *)&w);
        at[nat++] = (VkVertexInputAttributeDescription){loc, stream, vf, vk_state_field(VKS_VATTR_OFFSET, (const uint8_t *)&w)};
        used_streams |= 1u << stream;
    }
    for (uint32_t s = 0; s < 16; s++)
        if (used_streams >> s & 1)
            bd[nbd++] = (VkVertexInputBindingDescription){s, 0, k->vinstance >> s & 1 ? VK_VERTEX_INPUT_RATE_INSTANCE
                                                                                      : VK_VERTEX_INPUT_RATE_VERTEX};
    if (no_default)
        rt_log("vk pipe: every one of this device's %u vertex bindings carries a stream: an attribute without a format "
               "has no place to read (0, 0, 0, 1) from: left undescribed", maxb);
    if (need_default) bd[nbd++] = (VkVertexInputBindingDescription){def, 0, VK_VERTEX_INPUT_RATE_INSTANCE};
    return (VkPipelineVertexInputStateCreateInfo){VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, NULL, 0, nbd,
                                                  bd, nat, at};
}

VkResult vk_pipe_create_cached(const VkGraphicsPipelineCreateInfo *ci, VkPipeline *out) {
    VkPipelineCreationFeedback f = {0};
    VkPipelineCreationFeedbackCreateInfo fi = {VK_STRUCTURE_TYPE_PIPELINE_CREATION_FEEDBACK_CREATE_INFO, ci->pNext, &f,
                                               0, NULL};
    VkGraphicsPipelineCreateInfo with = *ci;
    with.pNext = &fi;
    plat_rw_lock_shared(&g_cache_use);
    VkResult r = vkCreateGraphicsPipelines(g_vk.dev, g_cache, 1, &with, NULL, out);
    count_miss(r, &f);
    plat_rw_unlock_shared(&g_cache_use);
    if (r == VK_SUCCESS && (ci->flags & VK_PIPELINE_CREATE_LIBRARY_BIT_KHR)) cache_added();
    return r;
}

typedef struct {
    const VkProgramRec *record;
    int restore, status;
} ProgramBuild;

static VkPipeline make_graphics(const VkGfxKey *k, VkShader *const st[6], VkPipelineLayout layout, int ahead,
                                const VkShaderModule *replacement, ProgramBuild *program) {
    VkPipelineShaderStageCreateInfo stages[5];
    VkPipelineShaderStageRequiredSubgroupSizeCreateInfo sub[5];
    VkSpecializationMapEntry me = {0, 0, 4};
    VkSpecializationInfo spec = {1, &me, 4, &k->point_size};
    uint32_t ns = 0;
    for (int i = 0; i < 5; i++) {
        if (!st[i]) continue;
        VkShaderModule m = replacement ? replacement[i] : stage_module(i, st, k, program ? program->record : NULL);
        if (!m) {
            if (program) program->status = -1;
            return VK_NULL_HANDLE;   // vk_shader.c said why
        }
        stages[ns] = stage_info(st[i], m, i == 0 ? &spec : NULL, &sub[ns]), ns++;
    }
    VertexInput vin;
    VkPipelineVertexInputStateCreateInfo vi = {0};
    if (!program) vi = vertex_input(k, st[0], &vin);
    VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, NULL, 0,
                                                 (VkPrimitiveTopology)k->topology_class};
    VkPipelineTessellationStateCreateInfo ts = {VK_STRUCTURE_TYPE_PIPELINE_TESSELLATION_STATE_CREATE_INFO, NULL, 0,
                                                k->patch_points ? k->patch_points : 3};
    VkPipelineViewportDepthClipControlCreateInfoEXT clip = {
        VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_DEPTH_CLIP_CONTROL_CREATE_INFO_EXT, NULL, VK_TRUE};
    VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    if (k->depth_minus_one && g_vk.caps.depth_clip_control) vp.pNext = &clip;
    static const VkPolygonMode PM[3] = {VK_POLYGON_MODE_POINT, VK_POLYGON_MODE_LINE, VK_POLYGON_MODE_FILL};
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.depthClampEnable = k->depth_clamp, rs.polygonMode = PM[k->polygon_mode < 3 ? k->polygon_mode : 2];
    rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = (VkSampleCountFlagBits)(k->samples ? k->samples : 1);
    ms.pSampleMask = &k->sample_mask, ms.alphaToCoverageEnable = k->a2c;
    VkPipelineDepthStencilStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    ds.maxDepthBounds = 1.0f;
    VkPipelineColorBlendAttachmentState cb[8];
    uint32_t ncolor = 0;
    for (uint32_t t = 0; t < 8; t++)
        if (k->color_fmt[t]) ncolor = t + 1;
    for (uint32_t t = 0; t < ncolor; t++) {
        const uint8_t *b = k->blend[t];
        int on = (k->blend_enable >> t & 1) && !(k->color_int >> t & 1) && k->color_fmt[t];
        cb[t] = (VkPipelineColorBlendAttachmentState){
            (VkBool32)on, vk_state_blend_factor(b[0]), vk_state_blend_factor(b[1]), vk_state_blend_op(b[4]),
            vk_state_blend_factor(b[2]), vk_state_blend_factor(b[3]), vk_state_blend_op(b[5]),
            (VkColorComponentFlags)(k->channel_mask >> (4 * t) & 15)};
    }
    VkPipelineColorBlendStateCreateInfo bs = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    bs.logicOpEnable = k->logic_op != 3 && g_vk.caps.logic_op, bs.logicOp = vk_state_logic_op(k->logic_op);
    bs.attachmentCount = ncolor, bs.pAttachments = cb;
    static const VkDynamicState DYN[] = {
        VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT, VK_DYNAMIC_STATE_SCISSOR_WITH_COUNT, VK_DYNAMIC_STATE_CULL_MODE,
        VK_DYNAMIC_STATE_FRONT_FACE, VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY, VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE,
        VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE, VK_DYNAMIC_STATE_DEPTH_COMPARE_OP, VK_DYNAMIC_STATE_DEPTH_BOUNDS_TEST_ENABLE,
        VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE, VK_DYNAMIC_STATE_STENCIL_OP, VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE,
        VK_DYNAMIC_STATE_RASTERIZER_DISCARD_ENABLE, VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE,
        VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE, VK_DYNAMIC_STATE_LINE_WIDTH, VK_DYNAMIC_STATE_DEPTH_BIAS,
        VK_DYNAMIC_STATE_BLEND_CONSTANTS, VK_DYNAMIC_STATE_DEPTH_BOUNDS, VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK,
        VK_DYNAMIC_STATE_STENCIL_WRITE_MASK, VK_DYNAMIC_STATE_STENCIL_REFERENCE};
    VkPipelineDynamicStateCreateInfo dy = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, NULL, 0,
                                           sizeof DYN / sizeof *DYN, DYN};
    VkPipelineRenderingCreateInfo ri = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    ri.colorAttachmentCount = ncolor, ri.pColorAttachmentFormats = (const VkFormat *)k->color_fmt;
    ri.depthAttachmentFormat = (VkFormat)k->depth_fmt, ri.stencilAttachmentFormat = (VkFormat)k->stencil_fmt;
    VkGraphicsPipelineCreateInfo ci = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &ri};
    ci.stageCount = ns, ci.pStages = stages, ci.pVertexInputState = &vi, ci.pInputAssemblyState = &ia;
    ci.pTessellationState = st[3] || st[4] ? &ts : NULL, ci.pViewportState = &vp, ci.pRasterizationState = &rs;
    ci.pMultisampleState = &ms, ci.pDepthStencilState = &ds, ci.pColorBlendState = &bs, ci.pDynamicState = &dy;
    ci.layout = layout;
    if (program) {
        if (program->restore) ci.flags |= VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT;
        return vk_lib_prepare(&ci, &program->status);
    }
    VkShaderModule scene = VK_NULL_HANDLE;
    if (k->fxaa_off) {
        scene = vk_fxaa_scene_module();
        if (!scene) return VK_NULL_HANDLE;
        stages[1].module = scene;   // VS and FS are the first two stages of the scene composite
    }
    VkPipeline pipe = VK_NULL_HANDLE;
    uint64_t t0 = plat_now_ns();
    if (!ahead && !replacement && g_vk.caps.fast_link && vk_lib_compatible(k) && vk_lib_usable())
        pipe = vk_lib_link(&ci);
    VkResult r = pipe ? VK_SUCCESS : vk_pipe_create_cached(&ci, &pipe);
    if (scene) vkDestroyShaderModule(g_vk.dev, scene, NULL);
    char name[64];
    snprintf(name, sizeof name, "vs %.12s fs %.12s", st[0]->key, st[1] ? st[1]->key : "-");
    timed(t0, r, "graphics", name, ahead);
    if (scene && !ahead && r == VK_SUCCESS)
        rt_log("vk pipe: made the local scene sampler outside the game pipeline list (%s)", name);
    if (r == VK_SUCCESS) vk_name(VK_OBJECT_TYPE_PIPELINE, (uint64_t)pipe, "%s", name);
    return r == VK_SUCCESS ? pipe : VK_NULL_HANDLE;
}

// The shader subsets use no vertex layout or render target. Prepare the common non-MSAA state from
// the program. A draw must match both rewritten module handles and all relevant fixed state to link.
// doc: docs/dev/reference/vk-pipelines.md#programs-from-the-game
int vk_pipe_program(const VkProgramRec *program, VkShader *const st[6], int restore) {
    VkGfxKey k = {.samples = 1, .sample_mask = 1, .polygon_mode = 2, .depth_minus_one = 1, .point_size = 1.0f,
                  .logic_op = 3, .patch_points = 3, .topology_class = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    if (st[3]) k.topology_class = VK_PRIMITIVE_TOPOLOGY_PATCH_LIST;
    VkPipelineLayout layout = layout_for(st, 0)->layout;
    ProgramBuild work = {program, restore, 1};
    // Patch size belongs to the pre-raster subset. Retain the worst result of both observed sizes.
    if (st[3]) {
        k.patch_points = 1;
        make_graphics(&k, st, layout, 1, NULL, &work);
        k.patch_points = 4;
    }
    make_graphics(&k, st, layout, 1, NULL, &work);
    return work.status;
}

// No entry in the disk list. These short-lived variants use our fragment shader and the original vertex layout.
// doc: docs/dev/reference/vk-backend.md#previous-position-vertex-variant
VkPipeline vk_pipe_motion(const VkGfxKey *original, VkShader *vs, VkPipelineLayout layout, VkShaderModule vertex,
                          VkShaderModule fragment) {
    VkShader fs = {.stage = 1, .key = "object-motion"};
    VkShader *st[6] = {vs, &fs};
    const VkShaderModule modules[5] = {vertex, fragment};
    return make_graphics(original, st, layout, 1, modules, NULL);
}

static MadeEntry *made_find(const VkGfxKey *tk, uint64_t h) {   // g_made_lock held
    for (MadeEntry *e = g_made_tab[h & (BUCKETS - 1)]; e; e = e->next)
        if (!memcmp(&e->key, tk, sizeof *tk)) return e;
    return NULL;
}

static void made_done(MadeEntry *e, VkPipeline p, int ahead) {
    plat_mutex_lock(&g_made_lock);
    e->pipe = p, e->making = 0, e->retry = ahead && !p;
    plat_cond_broadcast(&g_made_cond);
    plat_mutex_unlock(&g_made_lock);
}

// The pipeline of translation key tk for a draw (the replay thread): made before or ahead, waited for while a prewarm
// thread makes it, or made here.
static VkPipeline made_for_draw(const VkGfxKey *tk, VkShader *const st[6], VkPipelineLayout layout) {
    uint64_t h = key_hash(tk), waited = 0;
    plat_mutex_lock(&g_made_lock);
    MadeEntry *e = made_find(tk, h);
    if (e && e->making) {
        uint64_t t0 = plat_now_ns();
        while (e->making) plat_cond_wait(&g_made_cond, &g_made_lock);
        waited = plat_now_ns() - t0;
        g_waits++, g_wait_ns += waited;
        if (waited > g_wait_max) g_wait_max = waited;
    }
    VkPipeline p = VK_NULL_HANDLE;
    int make = !e || e->retry;
    if (!make) {
        g_used += e->ahead && !e->used;
        e->used = 1, p = e->pipe;
    } else {
        if (!e && (e = calloc(1, sizeof *e))) e->key = *tk, e->next = g_made_tab[h & (BUCKETS - 1)], g_made_tab[h & (BUCKETS - 1)] = e;
        if (e) e->making = 1, e->retry = 0, e->ahead = 0, e->used = 1;
    }
    plat_mutex_unlock(&g_made_lock);
    if (waited > 17000000)
        rt_log("vk pipe: a draw waited %.1f ms for its pipeline (vs %.12s fs %.12s) being made ahead: a hitch",
               waited / 1e6, st[0]->key, st[1] ? st[1]->key : "-");
    if (!make) return p;
    if (!e) rt_fatal("vk pipe: no memory for a pipeline's entry");
    p = make_graphics(tk, st, layout, 0, NULL, NULL);
    made_done(e, p, 0);
    return p;
}

int vk_pipe_make_ahead(const VkGfxKey *tk, VkShader *const st[6], uint64_t *ns) {
    LayoutEntry *l = layout_for(st, push_stage(tk, st));
    uint64_t h = key_hash(tk);
    plat_mutex_lock(&g_made_lock);
    MadeEntry *e = made_find(tk, h);
    if (e) {
        plat_mutex_unlock(&g_made_lock);
        return 0;
    }
    if ((e = calloc(1, sizeof *e)))
        e->key = *tk, e->making = 1, e->ahead = 1, e->next = g_made_tab[h & (BUCKETS - 1)], g_made_tab[h & (BUCKETS - 1)] = e;
    plat_mutex_unlock(&g_made_lock);
    if (!e) return -1;
    uint64_t t0 = plat_now_ns();
    VkPipeline p = make_graphics(tk, st, l->layout, 1, NULL, NULL);
    *ns = plat_now_ns() - t0;
    made_done(e, p, 1);
    return p ? 1 : -1;
}

void vk_pipe_ahead_stats(uint64_t *waits, uint64_t *wait_ns, uint64_t *wait_max, uint64_t *used) {
    plat_mutex_lock(&g_made_lock);
    *waits = g_waits, *wait_ns = g_wait_ns, *wait_max = g_wait_max, *used = g_used;
    plat_mutex_unlock(&g_made_lock);
}

VkPipe *vk_pipe_graphics(const VkGfxKey *k) {
    if (g_last_graphics && !memcmp(&g_last_graphics->key, k, sizeof *k)) return &g_last_graphics->p;
    uint64_t h = key_hash(k);
    PipeEntry **b = &g_pipes[h & (BUCKETS - 1)];
    for (PipeEntry *e = *b; e; e = e->next)
        if (!e->cs && !memcmp(&e->key, k, sizeof *k)) {
            g_last_graphics = e;
            return &e->p;
        }
    VkShader *st[6] = {0};
    for (int i = 0; i < 5; i++)
        if (k->shader[i] && !(st[i] = vk_shader_get(k->shader[i]))) return NULL;   // translating: not cached yet
    PipeEntry *e = calloc(1, sizeof *e);
    e->key = *k;
    g_last_graphics = e;
    e->next = *b, *b = e;
    for (int i = 0; i < 5; i++)
        if (st[i] && !st[i]->module) return &e->p;   // a stage that cannot be used: no pipeline (logged by its shader)
    if (!st[0]) return &e->p;
    LayoutEntry *l = layout_for(st, push_stage(k, st));
    fill_pipe(&e->p, l, st);
    // doc: docs/dev/reference/vk-backend.md#banks-and-descriptors
    e->p.streams = vk_state_used_streams(k);
    e->p.court = vk_court_program(k, st[0], st[1]);
    e->p.roles = vk_program_roles(st);
    if (e->p.court && !cfg_bool("court-lines")) e->p.court = 0;
    VkGfxKey tk = *k;   // the made table's key: the shaders' translations (vk-pipelines.md#made-ahead)
    for (int i = 0; i < 5; i++) tk.shader[i] = st[i] ? st[i]->tid : 0;
    e->p.pipe = made_for_draw(&tk, st, l->layout);
    if (e->p.pipe && !k->fxaa_off) vk_keys_note(k, st);   // listed for the next start (vk-pipelines.md#the-key-list)
    return &e->p;
}

// The compute pipeline of translation cs (a game shader's or the translation's own): the one made or being made by
// another thread (waited for), or made here. 1 when this call made it (*ns its time), else 0; *out the pipeline,
// VK_NULL_HANDLE when making it failed. ahead: on a prewarm thread. doc: docs/dev/reference/vk-pipelines.md#made-ahead
static int compute_for(VkShader *cs, int ahead, VkPipeline *out, uint64_t *ns) {
    plat_mutex_lock(&g_made_lock);
    CsEntry *e = g_cs_tab[cs->tid & 255];
    while (e && e->tid != cs->tid) e = e->next;
    if (e) {
        while (e->making) plat_cond_wait(&g_made_cond, &g_made_lock);
        if (!e->retry || ahead) {
            *out = e->pipe;
            plat_mutex_unlock(&g_made_lock);
            return 0;
        }
        e->retry = 0;   // made ahead and failed: this dispatch makes it
    } else if ((e = calloc(1, sizeof *e))) {
        e->tid = cs->tid, e->next = g_cs_tab[cs->tid & 255], g_cs_tab[cs->tid & 255] = e;
    } else {
        *out = VK_NULL_HANDLE;
        plat_mutex_unlock(&g_made_lock);
        return 0;
    }
    e->making = 1;
    plat_mutex_unlock(&g_made_lock);
    VkShader *st[6] = {cs};
    LayoutEntry *l = layout_for(st, 0);
    VkPipelineShaderStageRequiredSubgroupSizeCreateInfo sub;
    VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage = stage_info(cs, cs->module, NULL, &sub), ci.layout = l->layout;
    if (cs->pin_warp32 && g_vk.caps.full_subgroups && cs->workgroup[0] % 32 == 0)
        ci.stage.flags |= VK_PIPELINE_SHADER_STAGE_CREATE_REQUIRE_FULL_SUBGROUPS_BIT;
    uint64_t t0 = plat_now_ns();
    VkPipeline p = VK_NULL_HANDLE;
    VkResult r = cached_compute(&ci, &p);
    *ns = plat_now_ns() - t0;
    timed(t0, r, "compute", cs->key, ahead);
    if (r != VK_SUCCESS) p = VK_NULL_HANDLE;
    // A pack entry prepared speculatively is not an observed dispatch. It is already in the next preload.
    else if (!ahead) vk_keys_note_compute(cs);
    plat_mutex_lock(&g_made_lock);
    e->pipe = p, e->making = 0, e->retry = ahead && !p;
    plat_cond_broadcast(&g_made_cond);
    plat_mutex_unlock(&g_made_lock);
    *out = p;
    return 1;
}

int vk_pipe_make_compute_ahead(VkShader *cs, uint64_t *ns) {
    VkPipeline p;
    int made = compute_for(cs, 1, &p, ns);
    return made ? (p ? 1 : -1) : 0;
}

VkPipe *vk_pipe_compute(VkShader *cs) {
    PipeEntry **b = &g_pipes[cs->id & (BUCKETS - 1)];
    for (PipeEntry *e = *b; e; e = e->next)
        if (e->cs == cs->id) return &e->p;
    PipeEntry *e = calloc(1, sizeof *e);
    e->cs = cs->id;
    e->next = *b, *b = e;
    if (!cs->module) return &e->p;
    VkShader *st[6] = {cs};
    LayoutEntry *l = layout_for(st, 0);
    fill_pipe(&e->p, l, st);
    uint64_t ns;
    compute_for(cs, 0, &e->p.pipe, &ns);
    return &e->p;
}

// ---- the driver's pipeline cache on disk, one file per device and driver (the driver checks its own header too)
static void saver_start(void);
void vk_pipe_cache_load(void) {
    g_saved = 0;
    const uint8_t *u = g_vk.props.pipelineCacheUUID;
    snprintf(g_cache_path, sizeof g_cache_path,
             "%s/vk-pipelines-%04x-%04x-%08x-%02x%02x%02x%02x%02x%02x%02x%02x.bin", g_vkcfg.cache_dir,
             g_vk.props.vendorID, g_vk.props.deviceID, g_vk.props.driverVersion, u[0], u[1], u[2], u[3], u[4], u[5],
             u[6], u[7]);
    uint64_t n = 0;
    uint8_t *data = plat_file_read(g_cache_path, &n);
    VkPipelineCacheCreateInfo ci = {VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO, NULL, 0, data ? n : 0, data};
    if (vkCreatePipelineCache(g_vk.dev, &ci, NULL, &g_cache) != VK_SUCCESS) {
        ci.initialDataSize = 0, ci.pInitialData = NULL;   // a file the driver refuses: start empty
        VK_CHECK(vkCreatePipelineCache(g_vk.dev, &ci, NULL, &g_cache));
        n = 0;
    }
    g_cache_loaded = data ? n : 0;
    g_cache_bytes = (size_t)g_cache_loaded;
    g_cache_hash = g_cache_bytes ? vk_hash64(data, g_cache_bytes) : 0;
    g_missed = g_missed_written = 0;
    rt_log("vk pipe: pipeline cache %s: %llu bytes read", g_cache_path, (unsigned long long)g_cache_loaded);
    free(data);
    g_waits = g_wait_ns = g_wait_max = g_used = 0;
    if (cfg_bool("vk-prewarm")) vk_keys_open();   // 0: no list read or written (vk-pipelines.md#the-key-list)
    saver_start();
}

void vk_pipe_cache_save_to(const char *path) {
    size_t n = 0;
    if (!g_cache || vkGetPipelineCacheData(g_vk.dev, g_cache, &n, NULL) != VK_SUCCESS || !n) return;
    uint8_t *data = malloc(n);
    if (vkGetPipelineCacheData(g_vk.dev, g_cache, &n, data) == VK_SUCCESS) {
        if (plat_file_replace(path, data, n)) rt_log("vk pipe: pipeline cache written: %zu bytes to %s", n, path);
        else rt_log("vk pipe: the pipeline cache could not be written to %s", path);
    }
    free(data);
}

// The size alone does not say the cache is unchanged: AMD's 26.11.2 gave the same size at every save while every start
// built the same pipelines again (mkw-recomp #1121).
int vk_pipe_cache_must_write(size_t n, size_t old_n, uint64_t hash, uint64_t old_hash) {
    return n != old_n || hash != old_hash;
}

uint64_t vk_pipe_cache_misses(void) { return __atomic_load_n(&g_missed, __ATOMIC_RELAXED); }

void vk_pipe_cache_test_add(void) {
    __atomic_add_fetch(&g_missed, 1, __ATOMIC_RELAXED);
    cache_added();
}

// One save of the cache to its file. At the end of the run (during 0) it queues for g_cache_use;
// during the run it only tries for it, for about 2 s (a queued exclusive request on an SRW lock holds back new shared
// ones: the replay thread's next pipeline would wait for it), then puts the save off. A cache of the same size whose
// creations were all hits is not even copied; after a miss its content is compared with the file's. Only the copy holds g_cache_use; the file is
// written after (plat_file_replace: a torn write never replaces the last whole file). 1: written or nothing new.
// doc: docs/dev/reference/vk-pipelines.md#saved-during-the-run
static uint64_t g_saves, g_save_put_off;
static int cache_save(int during) {
    plat_mutex_lock(&g_save_lock);
    if (!g_cache) {
        plat_mutex_unlock(&g_save_lock);
        return 1;
    }
    uint64_t t0 = plat_now_ns();
    int got = 1;
    if (!during) plat_rw_lock(&g_cache_use);
    else
        for (int i = 0; i < 1000 && !(got = plat_rw_trylock(&g_cache_use)); i++) plat_sleep_ns(2000000);
    if (!got) {
        g_save_put_off++;
        rt_log("vk pipe: the pipeline cache's save put off: pipelines were being made for %.0f ms",
               (plat_now_ns() - t0) / 1e6);
        plat_mutex_unlock(&g_save_lock);
        return 0;
    }
    uint64_t t1 = plat_now_ns();
    size_t n = 0;
    uint8_t *data = NULL;
    int ok = vkGetPipelineCacheData(g_vk.dev, g_cache, &n, NULL) == VK_SUCCESS && n;
    uint64_t missed = __atomic_load_n(&g_missed, __ATOMIC_RELAXED), hash = 0;   // nothing is being made: g_cache_use
    if (ok && n == g_cache_bytes && missed == g_missed_written) {   // nothing new in it
        plat_rw_unlock(&g_cache_use);
        plat_mutex_unlock(&g_save_lock);
        return 1;
    }
    if (ok) ok = (data = malloc(n)) && vkGetPipelineCacheData(g_vk.dev, g_cache, &n, data) == VK_SUCCESS;
    plat_rw_unlock(&g_cache_use);
    uint64_t t2 = plat_now_ns();
    if (ok) hash = vk_hash64(data, n);
    if (ok && !vk_pipe_cache_must_write(n, g_cache_bytes, hash, g_cache_hash)) {
        g_missed_written = missed;
        rt_log("vk pipe: pipeline cache not written: the file already holds these %zu bytes", n);
        free(data);
        plat_mutex_unlock(&g_save_lock);
        return 1;
    }
    if (ok) {
        plat_mkdir_p(g_vkcfg.cache_dir);
        ok = plat_file_replace(g_cache_path, data, n);
    }
    if (ok) g_cache_bytes = n, g_cache_hash = hash, g_missed_written = missed, g_saves += (uint64_t)during;
    if (!ok) rt_log("vk pipe: the pipeline cache could not be written to %s", g_cache_path);
    else if (during)
        rt_log("vk pipe: pipeline cache saved during the run: %zu bytes, %llu pipelines made so far; the copy held "
               "pipeline making %.1f ms after %.1f ms waiting for it, written in %.1f ms", n,
               (unsigned long long)__atomic_load_n(&g_made_all, __ATOMIC_RELAXED), (t2 - t1) / 1e6, (t1 - t0) / 1e6,
               (plat_now_ns() - t2) / 1e6);
    else rt_log("vk pipe: pipeline cache written: %zu bytes to %s", n, g_cache_path);
    free(data);
    plat_mutex_unlock(&g_save_lock);
    return ok;
}

const char *vk_backend_saved_cache(void) { return g_saved ? g_cache_path : NULL; }

// The saver (--vk-cache-autosave 1): a background thread that saves the cache once pipelines were made and none for
// 5 s (the 500 ms poll is the resolution), so a run that ends without its end (a crash, the process killed) keeps what
// it made. Never the replay or the present thread: the copy and the write take tens of ms on a large cache.
// doc: docs/dev/reference/vk-pipelines.md#saved-during-the-run
enum { SAVER_POLL_NS = 500000000 };
static uint64_t g_quiet_ns = 5000000000ull;
static PlatThread *g_saver;
static PlatMutex g_saver_lock;
static PlatCond g_saver_cond;
static int g_saver_stop;

static void saver_main(void *arg) {
    (void)arg;
    plat_thread_background();
    uint64_t saved = __atomic_load_n(&g_made_all, __ATOMIC_RELAXED);   // pipelines made by the last save (or the start)
    plat_mutex_lock(&g_saver_lock);
    while (!g_saver_stop) {
        plat_cond_wait_ns(&g_saver_cond, &g_saver_lock, SAVER_POLL_NS);
        uint64_t made = __atomic_load_n(&g_made_all, __ATOMIC_RELAXED);
        if (g_saver_stop || made == saved ||
            plat_now_ns() - __atomic_load_n(&g_last_new_ns, __ATOMIC_RELAXED) < g_quiet_ns)
            continue;
        plat_mutex_unlock(&g_saver_lock);
        if (cache_save(1)) saved = made;
        vk_keys_flush();   // the key list too: new keys even when the driver's cache already held their pipelines
        plat_mutex_lock(&g_saver_lock);
    }
    plat_mutex_unlock(&g_saver_lock);
}

static void saver_start(void) {
    g_saver_stop = 0, g_saves = g_save_put_off = 0;
    if (!cfg_bool("vk-cache-autosave")) return;
    if (!(g_saver = plat_thread_start(saver_main, NULL, 1 << 18, "vk-cache-save")))
        rt_log("vk pipe: the cache saver could not be started: the pipeline cache is written at the end of the run only");
}

static void saver_stop(void) {
    if (!g_saver) return;
    plat_mutex_lock(&g_saver_lock);
    g_saver_stop = 1;
    plat_cond_broadcast(&g_saver_cond);
    plat_mutex_unlock(&g_saver_lock);
    plat_thread_join(g_saver);
    g_saver = NULL;
}

void vk_pipe_saver_quiet(uint64_t ns) { g_quiet_ns = ns; }
uint64_t vk_pipe_saves(void) { return g_saves; }

const char *vk_pipe_cache_path(void) { return g_cache_path; }

// The replay thread's pipelines: made there, and the time it spent on them, making them or waiting for one being made
// ahead (the frame table's pipelines and pipeline_ms).
void vk_pipe_stats(uint64_t *made, uint64_t *failed, uint64_t *ns, uint64_t *max_ns, uint64_t *cache_loaded) {
    uint64_t wait_ns = __atomic_load_n(&g_wait_ns, __ATOMIC_RELAXED), wait_max = __atomic_load_n(&g_wait_max, __ATOMIC_RELAXED);
    *made = g_made, *failed = g_failed, *ns = g_ns + wait_ns, *max_ns = g_max_ns > wait_max ? g_max_ns : wait_max;
    *cache_loaded = g_cache_loaded;
}

void vk_pipe_destroy(void) {
    g_last_graphics = NULL;
    saver_stop();
    g_saved = cache_save(0);
    vk_keys_flush();
    vk_keys_close();
    for (int b = 0; b < BUCKETS; b++) {
        while (g_pipes[b]) {
            PipeEntry *e = g_pipes[b];
            g_pipes[b] = e->next;
            free(e);   // its pipeline is the made table's (graphics) or the compute table's
        }
        while (g_made_tab[b]) {
            MadeEntry *e = g_made_tab[b];
            g_made_tab[b] = e->next;
            if (e->pipe) vkDestroyPipeline(g_vk.dev, e->pipe, NULL);
            free(e);
        }
    }
    for (int b = 0; b < 256; b++)
        while (g_cs_tab[b]) {
            CsEntry *e = g_cs_tab[b];
            g_cs_tab[b] = e->next;
            if (e->pipe) vkDestroyPipeline(g_vk.dev, e->pipe, NULL);
            free(e);
        }
    vk_lib_destroy();
    for (int b = 0; b < BUCKETS; b++)
        while (g_layouts[b]) {
            LayoutEntry *l = g_layouts[b];
            g_layouts[b] = l->next;
            vkDestroyPipelineLayout(g_vk.dev, l->layout, NULL);
            vkDestroyDescriptorSetLayout(g_vk.dev, l->set, NULL);
            free(l);
        }
    if (g_cache) vkDestroyPipelineCache(g_vk.dev, g_cache, NULL);
    g_cache = VK_NULL_HANDLE;
    rt_log("vk pipe: %llu pipelines made in %.1f ms (longest %.1f ms), %llu failed, %llu made in all with those made "
           "ahead; the cache saved %llu times during the run, %llu saves put off", (unsigned long long)g_made,
           g_ns / 1e6, g_max_ns / 1e6, (unsigned long long)g_failed, (unsigned long long)g_made_all,
           (unsigned long long)g_saves, (unsigned long long)g_save_put_off);
}
