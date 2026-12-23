// Stage libraries for the player's actual programs. Build them from the same create info as a complete
// pipeline. Only modules kept for the device lifetime participate. The descriptor layout and the module
// handles include every binding, integer input and interface rewrite. Other static state is restricted by
// vk_lib_compatible. The draw supplies its own vertex input and fragment output, including attachment formats.
// doc: docs/dev/reference/vk-pipelines.md#programs-from-the-game
#include <stdlib.h>
#include <string.h>

#include "vk_int.h"

enum {
    PRE = VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT,
    FRAG = VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT,
    ENDS = VK_GRAPHICS_PIPELINE_LIBRARY_VERTEX_INPUT_INTERFACE_BIT_EXT |
           VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_OUTPUT_INTERFACE_BIT_EXT,
    BUCKET_BITS = 14, BUCKETS = 1 << BUCKET_BITS,
};
typedef struct {
    VkPipelineLayout layout;
    VkShaderModule modules[5];   // stable NVN order, zero for a stage outside this part
    uint32_t part, patch;
} LibraryKey;
typedef struct Entry {
    LibraryKey key;
    VkPipeline library;
    int status;
    int making;
    struct Entry *next;
} Entry;
static Entry *table[BUCKETS];
static PlatMutex lock;
static PlatCond ready;
static uint64_t pre_count, frag_count, errors, hits, misses, link_errors, link_ns, link_max;
static uint64_t restored, restore_misses, restore_ns, restore_max;   // the replay thread's
static int restoring;   // a new draw takes its parts from the driver's cache (set before the first draw)

// The samples, polygon mode, clip range and point size observed across the court, tower and tournament runs.
// Variants outside this set always take the full pipeline path.
int vk_lib_compatible(const VkGfxKey *k) {
    return !k->depth_clamp && k->depth_minus_one && k->polygon_mode == 2 && k->point_size == 1.0f &&
           !k->a2c && k->sample_mask == 1 && k->samples == 1 && !k->vp_fix && !k->fxaa_off;
}

// A dynamic state belongs to the subset that implements it. Fail closed if a new one is added.
static unsigned part_of(VkDynamicState state) {
    switch (state) {
    case VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT:
    case VK_DYNAMIC_STATE_SCISSOR_WITH_COUNT:
    case VK_DYNAMIC_STATE_CULL_MODE:
    case VK_DYNAMIC_STATE_FRONT_FACE:
    case VK_DYNAMIC_STATE_RASTERIZER_DISCARD_ENABLE:
    case VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE:
    case VK_DYNAMIC_STATE_LINE_WIDTH:
    case VK_DYNAMIC_STATE_DEPTH_BIAS: return PRE;
    case VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY:
    case VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE:
    case VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE:
    case VK_DYNAMIC_STATE_BLEND_CONSTANTS: return ENDS;
    case VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE:
    case VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE:
    case VK_DYNAMIC_STATE_DEPTH_COMPARE_OP:
    case VK_DYNAMIC_STATE_DEPTH_BOUNDS_TEST_ENABLE:
    case VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE:
    case VK_DYNAMIC_STATE_STENCIL_OP:
    case VK_DYNAMIC_STATE_DEPTH_BOUNDS:
    case VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK:
    case VK_DYNAMIC_STATE_STENCIL_WRITE_MASK:
    case VK_DYNAMIC_STATE_STENCIL_REFERENCE: return FRAG;
    default: return 0;
    }
}

static int includes(unsigned part, VkShaderStageFlagBits stage) {
    return (part == PRE && stage != VK_SHADER_STAGE_FRAGMENT_BIT) ||
           (part == FRAG && stage == VK_SHADER_STAGE_FRAGMENT_BIT);
}

static VkResult build(const VkGraphicsPipelineCreateInfo *full, unsigned part, VkPipeline *parts, VkPipeline *out) {
    VkGraphicsPipelineCreateInfo ci = *full;
    VkPipelineRenderingCreateInfo view = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    VkGraphicsPipelineLibraryCreateInfoEXT subset = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT,
                                                     part == ENDS ? full->pNext : &view, part};
    VkPipelineLibraryCreateInfoKHR libraries = {VK_STRUCTURE_TYPE_PIPELINE_LIBRARY_CREATE_INFO_KHR, &subset, 2, parts};
    ci.pNext = part == ENDS ? (const void *)&libraries : &subset;
    if (part != ENDS) {
        ci.flags |= VK_PIPELINE_CREATE_LIBRARY_BIT_KHR;
        ci.pVertexInputState = NULL, ci.pInputAssemblyState = NULL, ci.pColorBlendState = NULL;
    }
    if (part != PRE) ci.pViewportState = NULL, ci.pRasterizationState = NULL, ci.pTessellationState = NULL;
    if (part != FRAG) ci.pDepthStencilState = NULL;
    if (part == PRE) ci.pMultisampleState = NULL;
    VkPipelineShaderStageCreateInfo stages[5];
    ci.stageCount = 0;
    for (uint32_t i = 0; i < full->stageCount; i++)
        if (includes(part, full->pStages[i].stage)) stages[ci.stageCount++] = full->pStages[i];
    ci.pStages = ci.stageCount ? stages : NULL;
    VkDynamicState states[32];
    VkPipelineDynamicStateCreateInfo dy = *full->pDynamicState;
    if (dy.dynamicStateCount > sizeof states / sizeof *states) return VK_ERROR_FEATURE_NOT_PRESENT;
    uint32_t count = 0;
    for (uint32_t i = 0; i < dy.dynamicStateCount; i++) {
        unsigned owner = part_of(dy.pDynamicStates[i]);
        if (!owner) return VK_ERROR_FEATURE_NOT_PRESENT;
        if (part == owner) states[count++] = dy.pDynamicStates[i];
    }
    dy.dynamicStateCount = count, dy.pDynamicStates = states;
    ci.pDynamicState = &dy;
    return vk_pipe_create_cached(&ci, out);
}

// The table owns every returned handle. Wait only for another worker preparing the same part. A draw
// never waits on the optional table and can immediately fall back to the normal complete pipeline.
static VkPipeline lookup(const VkGraphicsPipelineCreateInfo *ci, uint32_t part, int *status) {
    LibraryKey key = {.layout = ci->layout, .part = part};
    if (part == PRE && ci->pTessellationState) key.patch = ci->pTessellationState->patchControlPoints;
    uint64_t h = (uint64_t)ci->layout ^ part ^ key.patch;
    for (uint32_t i = 0; i < ci->stageCount; i++) {
        const VkPipelineShaderStageCreateInfo *s = &ci->pStages[i];
        if (!includes(part, s->stage)) continue;
        // The five graphics stage bits are consecutive in Vulkan.
        unsigned slot = (unsigned)__builtin_ctz((unsigned)s->stage);
        key.modules[slot] = s->module;
        h = h * 31 + (uint64_t)s->module;
    }
    Entry **bucket = &table[(h * 11400714819323198485ull) >> (64 - BUCKET_BITS)];
    plat_mutex_lock(&lock);
    for (Entry *entry = *bucket; entry; entry = entry->next) {
        if (memcmp(&entry->key, &key, sizeof key)) continue;
        while (status && entry->making) plat_cond_wait(&ready, &lock);
        if (status && *status > entry->status) *status = entry->status;
        VkPipeline library = entry->library;
        plat_mutex_unlock(&lock);
        return library;
    }
    Entry *entry = status ? calloc(1, sizeof *entry) : NULL;
    if (!entry) {
        if (status) *status = -1;
        plat_mutex_unlock(&lock);
        return VK_NULL_HANDLE;
    }
    entry->key = key, entry->making = 1, entry->next = *bucket, *bucket = entry;
    plat_mutex_unlock(&lock);
    VkPipeline library = VK_NULL_HANDLE;
    VkResult r = build(ci, part, NULL, &library);
    plat_mutex_lock(&lock);
    entry->status = r == VK_SUCCESS ? 1 : r == VK_PIPELINE_COMPILE_REQUIRED ? 0 : -1;
    if (*status > entry->status) *status = entry->status;
    if (r == VK_SUCCESS) {
        if (part == PRE) pre_count++;
        else frag_count++;
        entry->library = library;
    } else if (entry->status < 0 && ++errors <= 4)
        rt_log("vk libraries: cannot build %s: %s", part == PRE ? "pre-raster" : "fragment", vk_result_name(r));
    entry->making = 0;
    plat_cond_broadcast(&ready);
    plat_mutex_unlock(&lock);
    return r == VK_SUCCESS ? library : VK_NULL_HANDLE;
}

VkPipeline vk_lib_prepare(const VkGraphicsPipelineCreateInfo *ci, int *status) {
    VkPipeline pre = lookup(ci, PRE, status);
    return lookup(ci, FRAG, status) ? pre : VK_NULL_HANDLE;
}

void vk_lib_restore(int on) { restoring = on; }

int vk_lib_usable(void) { return restoring || vk_lib_count(); }

// The two parts of a new draw. Setup left every program's parts in the driver's cache; restoring all 42,256 at each
// start took 5 s and 1.4 GiB of RAM for draws that never came. Now a draw restores its own two, and never compiles
// one here: a part the cache lacks leaves the draw to the complete pipeline, and is not asked for again.
// doc: docs/dev/reference/vk-pipelines.md#programs-from-the-game
static int draw_parts(const VkGraphicsPipelineCreateInfo *ci, VkPipeline parts[2]) {
    if (!restoring) return (parts[0] = lookup(ci, PRE, NULL)) && (parts[1] = lookup(ci, FRAG, NULL));
    VkGraphicsPipelineCreateInfo cached = *ci;
    cached.flags |= VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT;
    int status = 1;
    uint64_t start = plat_now_ns();
    int found = (parts[0] = lookup(&cached, PRE, &status)) && (parts[1] = lookup(&cached, FRAG, &status));
    uint64_t elapsed = plat_now_ns() - start;
    restore_ns += elapsed;
    if (elapsed > restore_max) restore_max = elapsed;
    if (found) restored++;
    else restore_misses++;
    return found;
}

VkPipeline vk_lib_link(const VkGraphicsPipelineCreateInfo *ci) {
    VkPipeline parts[2] = {VK_NULL_HANDLE, VK_NULL_HANDLE};
    if (!draw_parts(ci, parts)) {
        misses++;
        return VK_NULL_HANDLE;
    }
    uint64_t start = plat_now_ns();
    VkPipeline pipeline = VK_NULL_HANDLE;
    VkResult r = build(ci, ENDS, parts, &pipeline);
    uint64_t elapsed = plat_now_ns() - start;
    link_ns += elapsed;
    if (elapsed > link_max) link_max = elapsed;
    if (r == VK_SUCCESS) {
        hits++;
        return pipeline;
    }
    if (++link_errors <= 4) rt_log("vk libraries: link failed (%s), trying complete pipeline", vk_result_name(r));
    return VK_NULL_HANDLE;
}

uint64_t vk_lib_count(void) {
    plat_mutex_lock(&lock);
    uint64_t n = pre_count + frag_count;
    plat_mutex_unlock(&lock);
    return n;
}

uint64_t vk_lib_links(void) { return hits; }   // replay thread only

void vk_lib_destroy(void) {
    if (pre_count || frag_count || errors)
        rt_log("vk libraries: %llu pre-raster, %llu fragment, %llu failed. New draws: %llu linked (%.2f ms total, "
               "%.2f ms longest), %llu unmatched, %llu link failures", (unsigned long long)pre_count,
               (unsigned long long)frag_count, (unsigned long long)errors, (unsigned long long)hits,
               link_ns / 1e6, link_max / 1e6, (unsigned long long)misses, (unsigned long long)link_errors);
    if (restored || restore_misses)
        rt_log("vk libraries: new draws took both parts from the driver's cache %llu times, %llu lacked one (%.2f ms "
               "total, %.2f ms longest)", (unsigned long long)restored, (unsigned long long)restore_misses,
               restore_ns / 1e6, restore_max / 1e6);
    for (unsigned i = 0; i < BUCKETS; i++)
        while (table[i]) {
            Entry *e = table[i];
            table[i] = e->next;
            if (e->library) vkDestroyPipeline(g_vk.dev, e->library, NULL);
            free(e);
        }
    pre_count = frag_count = errors = hits = misses = link_errors = link_ns = link_max = 0;
    restored = restore_misses = restore_ns = restore_max = 0, restoring = 0;
}
