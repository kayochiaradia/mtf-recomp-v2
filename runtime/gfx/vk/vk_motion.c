// One background worker compiles previous-position variants. Ordinary pipeline prewarming supplies hints,
// a first draw can request an unlisted variant without waiting on a driver call.
// doc: docs/dev/reference/vk-pipelines.md#motion-pipelines
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "base/cfg.h"
#include "base/log.h"
#include "vk_motion.h"
#include "temporal/object_vectors_spv.h"

enum { BUCKETS = 512, PREVIOUS_LOCATION = 15, MAX_HINTS = 4096 };
enum { QUEUED, READY, STATIC_ONLY, FAILED };
typedef struct VkMotionEntry {
    struct VkMotionEntry *next, *before, *after;
    VkMotionProgram program;
    VkGfxKey key;
    int state, requested;
} Entry;

static PlatMutex lock = PLAT_MUTEX_INIT;
static PlatCond work = PLAT_COND_INIT;
static struct {
    PlatThread *thread;
    Entry *table[BUCKETS], *head, *tail;
    VkShaderModule fs[32];
    int stopping;
    char path[1200];
    uint64_t hints[MAX_HINTS];
    size_t count;
    uint64_t queued, finished, urgent, ready, failed, used, total_ns, longest_ns;
} compiler;

static int analyse(VkMotionProgram *v) {
    const VkShader *vs = v->vs;
    if (vs->nbind < 1 || vs->nbind > VK_STAGE_BINDINGS) return 0;
    v->facts = vk_position_inputs(vs);
    // Banks 0..2 describe the draw itself. A c5-only writer moves with the camera. Banks from 18 are refused: no
    // program of the game names one above 16 (vk_scene.c projected, the same bound).
    unsigned banks = v->facts.may.banks & ~7u;
    if (v->facts.may.reason != POS_OK || v->facts.resources || (banks >> 18) || !banks ||
        vs->outputs_generic == UINT32_MAX) return 0;
    v->location = (unsigned)__builtin_ctz(~vs->outputs_generic);
    if (banks == (1u << 5)) return 0;
    for (int i = 0; i < vs->nbind; i++) {
        const VkBinding *b = &vs->bind[i];
        if (b->written || b->atomic || b->binding >= VK_STAGE_BINDINGS) return 0;
        if (b->kind != VKB_UNIFORM_BANK && b->kind != VKB_BANK_WORDS) continue;
        if (b->bank < 32 && (banks & (1u << b->bank)))
            v->previous[v->count++] = (VkPreviousBinding){b->bank, b->binding, 0, VK_STAGE_BINDINGS + b->binding};
    }
    v->banks = banks;
    return 1;
}

static VkShaderModule make_module(const uint32_t *words, size_t count) {
    VkShaderModule module;
    VkShaderModuleCreateInfo info = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .pCode = words,
                                     .codeSize = count * 4};
    return vkCreateShaderModule(g_vk.dev, &info, NULL, &module) == VK_SUCCESS ? module : VK_NULL_HANDLE;
}

// The vertex interface is different for each mesh. Relocate the one input of our own fragment program to a
// free location. Its colour output always stays at location zero.
static VkShaderModule motion_fragment(unsigned location) {
    if (!compiler.fs[location]) {
        uint32_t words[sizeof OBJECT_VECTORS_SPV / 4];
        memcpy(words, OBJECT_VECTORS_SPV, sizeof words);
        for (size_t i = 5; i < sizeof words / 4; i += words[i] >> 16) {
            if (words[i] == (4u << 16 | 71u) && words[i + 2] == 30 && words[i + 3] == PREVIOUS_LOCATION) {
                words[i + 3] = location;   // OpDecorate Location
                compiler.fs[location] = make_module(words, sizeof words / 4);
                break;
            }
        }
    }
    return compiler.fs[location];
}

static VkShaderModule motion_vertex(VkMotionProgram *v, const VkGfxKey *k) {
    const VkShader *vs = v->vs;
    VkPreviousModule data = vk_spirv_previous(vs, &v->facts, v->facts.may.banks & ~v->banks, v->previous,
                                              v->count, v->location);
    if (!data.words) {
        rt_log("vk motion: %.12s has no previous position: %s", vs->key, data.reason ? data.reason : "static");
        return VK_NULL_HANDLE;
    }
    // Match the scene's depth test while keeping the previous-position varying in game clip space.
    VkSpirvChange changes = {.demote_out = vs->outputs_generic, .fix_position = vk_pipe_position_fixes(k) & VK_POSITION_Z};
    vk_pipe_integer_attributes(k, vs, &changes);
    size_t count = data.count;
    uint32_t *words = data.words;
    if (changes.uint_in || changes.sint_in || changes.demote_out || changes.fix_position) {
        char why[128] = "";
        words = vk_spirv_change(data.words, data.count, &changes, &count, why, sizeof why);
        free(data.words);
        if (!words) {
            rt_log("vk motion: %.12s cannot adapt the vertex interface: %s", vs->key, why);
            return VK_NULL_HANDLE;
        }
    }
    VkShaderModule result = make_module(words, count);
    free(words);
    return result;
}

static int create_variant(VkMotionProgram *v, const VkGfxKey *k) {
    VkShader *vs = v->vs;
    VkDescriptorSetLayoutBinding bindings[2 * VK_STAGE_BINDINGS];
    unsigned n = 0, uniform = 0, storage = 0;
    for (unsigned i = 0; i < (unsigned)vs->nbind + v->count; i++) {
        int prev = i >= (unsigned)vs->nbind;
        const VkPreviousBinding *b = prev ? &v->previous[i - vs->nbind] : NULL;
        unsigned id = b ? b->source_binding : vs->bind[i].binding;
        // The previous bindings point at the same buffer class as their original vertex input.
        unsigned input = i;
        if (prev) {
            input = 0;
            while (input < (unsigned)vs->nbind && vs->bind[input].binding != id) input++;
            if (input == (unsigned)vs->nbind) return 0;
        }
        VkDescriptorType type = vk_pipe_desc_type(vs->bind[input].kind);
        uniform += type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        storage += type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        bindings[n++] = (VkDescriptorSetLayoutBinding){b ? b->binding : id, type, 1, VK_SHADER_STAGE_VERTEX_BIT, NULL};
    }
    const VkPhysicalDeviceLimits *l = &g_vk.props.limits;
    if (uniform > l->maxPerStageDescriptorUniformBuffers || storage > l->maxPerStageDescriptorStorageBuffers ||
        n > l->maxPerStageResources || 4 * (v->location + 1) > l->maxVertexOutputComponents) return 0;
    VkDescriptorSetLayoutCreateInfo set = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = n, .pBindings = bindings};
    VkPushConstantRange push = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, 16};
    VkPipelineLayoutCreateInfo layout = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1,
        .pSetLayouts = &v->bindings, .pushConstantRangeCount = 1, .pPushConstantRanges = &push};
    VkShaderModule fragment = motion_fragment(v->location);
    if (!fragment || vkCreateDescriptorSetLayout(g_vk.dev, &set, NULL, &v->bindings) != VK_SUCCESS ||
        vkCreatePipelineLayout(g_vk.dev, &layout, NULL, &v->layout) != VK_SUCCESS) return 0;
    VkShaderModule vertex = motion_vertex(v, k);
    if (!vertex) return 0;
    v->pipeline = vk_pipe_motion(k, vs, v->layout, vertex, fragment);
    vkDestroyShaderModule(g_vk.dev, vertex, NULL);
    return v->pipeline != VK_NULL_HANDLE;
}

// The fragment stage and its attachments are replaced. Preserve all vertex, raster and depth state.
// doc: docs/dev/reference/vk-pipelines.md#motion-pipelines
VkGfxKey vk_motion_key(const VkGfxKey *key, uint64_t vertex_translation) {
    VkGfxKey k = *key;
    memset(k.shader, 0, sizeof k.shader);
    k.shader[0] = vertex_translation;
    memset(k.color_fmt, 0, sizeof k.color_fmt);
    k.color_fmt[0] = VK_FORMAT_R32G32_UINT;
    memset(k.blend, 0, sizeof k.blend);
    k.channel_mask = 3;
    k.color_int = 1;
    k.blend_enable = 0;
    k.logic_op = 3;
    k.a2c = k.fxaa_off = 0;
    return k;
}

// The queue links and key table share a short lock. Remove an entry before doing any driver work.
static void unlink_job(Entry *e) {
    if (e->before) e->before->after = e->after;
    else compiler.head = e->after;
    if (e->after) e->after->before = e->before;
    else compiler.tail = e->before;
    e->before = e->after = NULL;
}

static void worker(void *arg) {
    (void)arg;
    plat_thread_background();
    for (;;) {
        plat_mutex_lock(&lock);
        while (!compiler.head && !compiler.stopping) plat_cond_wait(&work, &lock);
        if (compiler.stopping) {
            plat_mutex_unlock(&lock);
            return;
        }
        Entry *e = compiler.head;
        unlink_job(e);
        plat_mutex_unlock(&lock);

        uint64_t start = plat_now_ns();
        int state = STATIC_ONLY;
        if (analyse(&e->program))
            state = create_variant(&e->program, &e->key) ? READY : FAILED;
        uint64_t ns = plat_now_ns() - start;
        compiler.total_ns += ns;
        if (ns > compiler.longest_ns) compiler.longest_ns = ns;
        compiler.ready += state == READY;
        if (state == FAILED) __atomic_add_fetch(&compiler.failed, 1, __ATOMIC_RELAXED);
        __atomic_store_n(&e->state, state, __ATOMIC_RELEASE);
        __atomic_add_fetch(&compiler.finished, 1, __ATOMIC_RELEASE);
    }
}

// The list is a scheduling hint only. A hash cannot provide shader data or authorise pipeline state.
// Look up only keys that passed the normal device and translation checks in vk_pipe_prewarm.c.
// doc: docs/dev/reference/vk-pipelines.md#motion-pipelines
static uint64_t hint_id(const VkGfxKey *key, VkShader *vs) {
    VkKeyRec record;
    VkGfxKey normalized = vk_motion_key(key, 0);
    VkShader *stages[6] = {vs};
    vk_keys_rec_make(&record, &normalized, stages);
    return record.hash;
}

static int compare_hint(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return (x > y) - (x < y);
}

static int known(uint64_t hint) {
    return bsearch(&hint, compiler.hints, compiler.count, sizeof hint, compare_hint) != NULL;
}

static void load_hints(void) {
    if (!cfg_bool("vk-prewarm")) return;
    int len = snprintf(compiler.path, sizeof compiler.path, "%s/vk-motion-v1-%04x-%04x.bin",
                       g_vkcfg.cache_dir, g_vk.props.vendorID, g_vk.props.deviceID);
    if (len < 0 || (size_t)len >= sizeof compiler.path) { compiler.path[0] = 0; return; }
    PlatFile *f = plat_file_open(compiler.path);
    if (!f) return;
    int64_t size = plat_file_size(f);
    if (size > 0 && (uint64_t)size <= sizeof compiler.hints && size % 8 == 0 &&
        plat_file_pread(f, compiler.hints, (uint64_t)size, 0) == size) {
        compiler.count = (size_t)size / sizeof compiler.hints[0];
        qsort(compiler.hints, compiler.count, sizeof compiler.hints[0], compare_hint);
    }
    plat_file_close(f);
}

// Only called after both queues and the replay thread have stopped. The sorted prefix was immutable until now.
static void save_hints(void) {
    if (!compiler.path[0]) return;
    size_t n = compiler.count;
    for (int i = 0; i < BUCKETS; i++)
        for (Entry *e = compiler.table[i]; e && n < MAX_HINTS; e = e->next) {
            if (!e->requested) continue;
            uint64_t id = hint_id(&e->key, e->program.vs);
            if (!known(id)) compiler.hints[n++] = id;
        }
    if (n == compiler.count) return;
    qsort(compiler.hints, n, sizeof compiler.hints[0], compare_hint);
    plat_mkdir_p(g_vkcfg.cache_dir);
    if (!plat_file_replace(compiler.path, compiler.hints, n * sizeof compiler.hints[0]))
        rt_log("vk motion: could not update the optional warm-up list");
}

void vk_motion_start(void) {
    load_hints();
    compiler.thread = plat_thread_start(worker, NULL, 2 << 20, "vk-motion");
    if (!compiler.thread) {
        rt_log("vk motion: no background compiler, keeping the original scene");
        memset(&compiler, 0, sizeof compiler);
    }
}

// Entries outlive all requests and GPU submissions. A real draw takes priority over speculative warm-up.
static Entry *request(const VkGfxKey *original, VkShader *vs, int draw) {
    if (!compiler.thread) return NULL;
    if (vs->tr) vs = vs->tr;
    VkGfxKey key = vk_motion_key(original, vs->tid);
    unsigned slot = (unsigned)vs->tid % BUCKETS;
    plat_mutex_lock(&lock);
    Entry *e = compiler.table[slot];
    while (e && memcmp(&key, &e->key, sizeof key)) e = e->next;
    if (!e) {
        e = calloc(1, sizeof *e);
        if (!e) {
            plat_mutex_unlock(&lock);
            return NULL;
        }
        e->program.vs = vs;
        e->key = key;
        e->next = compiler.table[slot];
        compiler.table[slot] = e;
        e->before = compiler.tail;
        if (compiler.tail) compiler.tail->after = e;
        else compiler.head = e;
        compiler.tail = e;
        compiler.queued++;
        compiler.urgent += draw;
        plat_cond_signal(&work);
    }
    if (draw && !e->requested) {
        e->requested = 1;
        compiler.used++;
        if (e->before) {
            unlink_job(e);
            e->after = compiler.head;
            compiler.head->before = e;
            compiler.head = e;
        }
    }
    plat_mutex_unlock(&lock);
    return e;
}

// The first run has no hints. The scene's G-buffer writes the HDR target at 2. Forward solids
// write it at 0. Most blended instances are particles, so leave them to hints or the draw itself.
// This only orders work: vk_objects_draw still tests the real depth write, viewport and attachments.
// doc: docs/dev/reference/vk-pipelines.md#motion-pipelines
int vk_motion_candidate(const VkGfxKey *key) {
    VkFormat hdr = VK_FORMAT_B10G11R11_UFLOAT_PACK32;
    return key->color_fmt[2] == hdr ||
           (key->color_fmt[0] == hdr && (!key->vinstance || !(key->blend_enable & 1)));
}

// Once the ordinary list is done it cannot queue another job. An empty queue alone does not
// count as finished: the worker removes the current job before calling the driver.
void vk_motion_progress(uint64_t *finished, uint64_t *queued, uint64_t *failed) {
    plat_mutex_lock(&lock);
    *queued = compiler.queued;
    *finished = __atomic_load_n(&compiler.finished, __ATOMIC_ACQUIRE);
    *failed = __atomic_load_n(&compiler.failed, __ATOMIC_RELAXED);
    plat_mutex_unlock(&lock);
}

// Include previously used outliers as well as the known scene shapes, even on the first visit to a court.
// doc: docs/dev/reference/vk-pipelines.md#motion-pipelines
void vk_motion_warm(const VkGfxKey *key, VkShader *const stages[6]) {
    if (!compiler.thread || !stages[0] || stages[2] || stages[3] || stages[4] || key->vp_fix ||
        key->samples > 1 || (key->depth_fmt != VK_FORMAT_D24_UNORM_S8_UINT &&
                             key->depth_fmt != VK_FORMAT_D32_SFLOAT_S8_UINT) ||
        (stages[1] && stages[1]->writes_depth)) return;
    if (vk_motion_candidate(key) || (compiler.count && known(hint_id(key, stages[0])))) request(key, stages[0], 0);
}

// Only the replay thread touches the pointer in its VkPipe. Publication covers all handles and the bank plan.
// doc: docs/dev/reference/vk-pipelines.md#motion-pipelines
const VkMotionProgram *vk_motion_for_draw(VkPipe *pipe, const VkGfxKey *key, int *waiting) {
    if (!pipe->motion) pipe->motion = request(key, pipe->stage[0], 1);
    Entry *e = pipe->motion;
    if (!e) { *waiting = 1; return NULL; }
    int state = __atomic_load_n(&e->state, __ATOMIC_ACQUIRE);
    if (state == QUEUED) *waiting = 1;
    return state == READY ? &e->program : NULL;
}

void vk_motion_stop(void) {
    if (!compiler.thread) return;
    plat_mutex_lock(&lock);
    compiler.stopping = 1;
    plat_cond_signal(&work);
    plat_mutex_unlock(&lock);
    plat_thread_join(compiler.thread);
    save_hints();
    rt_log("vk motion: %llu distinct keys, %llu first requested at draw, %llu used, %llu compiled, %llu failed, "
           "%.1f ms background work, longest %.1f ms", (unsigned long long)compiler.queued,
           (unsigned long long)compiler.urgent, (unsigned long long)compiler.used, (unsigned long long)compiler.ready,
           (unsigned long long)compiler.failed, compiler.total_ns / 1e6, compiler.longest_ns / 1e6);
    for (int i = 0; i < BUCKETS; i++) {
        while (compiler.table[i]) {
            Entry *e = compiler.table[i];
            compiler.table[i] = e->next;
            vkDestroyPipeline(g_vk.dev, e->program.pipeline, NULL);
            vkDestroyPipelineLayout(g_vk.dev, e->program.layout, NULL);
            vkDestroyDescriptorSetLayout(g_vk.dev, e->program.bindings, NULL);
            free(e);
        }
    }
    for (int i = 0; i < 32; i++) vkDestroyShaderModule(g_vk.dev, compiler.fs[i], NULL);
    memset(&compiler, 0, sizeof compiler);
}
