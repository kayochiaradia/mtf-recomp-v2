// Pipelines made ahead of their draws (--vk-prewarm 1): at the start, a few background threads make the pipelines of
// this PC's key list (vk_pipe_keys.c), the ones earlier runs made for draws and dispatches, and of the shipped list
// (vk_pipe_states.c, --vk-prewarm-shipped 1), the ones other PCs made, before the game boots, so that the replay thread
// finds them made instead of making each at its first draw. doc: docs/dev/reference/vk-pipelines.md#made-ahead
//
// The union is taken once: this PC's records in the order they were first made, then the shipped list's records this
// PC's list does not hold; compute records before all graphics ones. Each record keeps where it came from, so the end
// of the run counts what the shipped list added and what of it this device could not use.
//
// Each record's shaders are loaded by key (vk_shader_by_key: the translation, not yet any game shader); a record whose
// shader cannot be loaded, or whose state this device cannot make (a format, a sample count, a stage, a limit), is
// skipped and its draw makes it as before. The pipeline goes into the table of pipelines by translation (vk_pipe.c
// vk_pipe_make_ahead); a draw that needs one still being made waits for it, so no draw is skipped or drawn otherwise.
// The threads run below normal priority and end when the list is done or the run ends.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "vk_int.h"
#include "vk_motion.h"
#include "vk_post.h"

enum { MAX_THREADS = 6, DEVICE_LOGS = 8 };

static PlatThread *g_thr[MAX_THREADS];
static int g_nthr;
static VkKeyRec *g_list;
static uint8_t *g_shipped;               // per record of g_list: 1 when only the shipped list holds it
static size_t g_n, g_own, g_from_shipped, g_in_both;
static size_t g_from_pack, g_shipped_read;
static size_t g_next;                    // the next record to take (atomic)
static int g_stop;                       // the run ends: take no more (atomic)
static int g_running;                    // threads not yet done (atomic)
static uint64_t g_t0, g_end_ns;          // the start; when the last thread was done
// atomics: made, their time and the longest, failed, skipped (a shader, the device), made already by a draw
static uint64_t g_made, g_ns, g_max_ns, g_failed, g_skip_shader, g_skip_device, g_already, g_device_logs, g_compute;
// the same for the records only the shipped list holds: made, skipped for a shader, for the device
static uint64_t g_s_made, g_s_skip_shader, g_s_skip_device;
static uint64_t g_scene_made, g_scene_failed;
static uint64_t g_processed;
static size_t g_programs, g_next_program;
static uint64_t g_program_done, g_program_failed, g_program_skipped;
static int g_limited;

static void add(uint64_t *v, uint64_t n) { __atomic_add_fetch(v, n, __ATOMIC_RELAXED); }

static void max_of(uint64_t *v, uint64_t n) {
    uint64_t old = __atomic_load_n(v, __ATOMIC_RELAXED);
    while (n > old && !__atomic_compare_exchange_n(v, &old, n, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {}
}

static int format_has(VkFormat f, VkFormatFeatureFlags want, int buffer) {
    VkFormatProperties p;
    vkGetPhysicalDeviceFormatProperties(g_vk.pd, f, &p);
    return ((buffer ? p.bufferFeatures : p.optimalTilingFeatures) & want) == want;
}

// Whether this device can make the record's pipeline as the draw path would; why says what not. The record's fields
// were range-checked when the file was read (vk_keys_rec_check); these are the checks that need the device.
static int device_ok(const VkGfxKey *k, VkShader *const st[6], char *why, size_t cap) {
    const VkPhysicalDeviceLimits *L = &g_vk.caps.limits;
    if ((st[2] && !g_vk.caps.geometry) || ((st[3] || st[4]) && !g_vk.caps.tess))
        return snprintf(why, cap, "a geometry or tessellation stage"), 0;
    if (!st[3] != !st[4] || (st[3] != NULL) != (k->topology_class == VK_PRIMITIVE_TOPOLOGY_PATCH_LIST))
        return snprintf(why, cap, "tessellation stages %d %d with topology class %u", !!st[3], !!st[4], k->topology_class), 0;
    if (st[3] && (k->patch_points ? k->patch_points : 3u) > L->maxTessellationPatchSize)
        return snprintf(why, cap, "%u patch points", k->patch_points), 0;
    if ((k->depth_clamp && !g_vk.caps.feat.depthClamp) || (k->polygon_mode < 2 && !g_vk.caps.feat.fillModeNonSolid))
        return snprintf(why, cap, "depth clamp or a point or line polygon mode"), 0;
    uint32_t samples = k->samples ? k->samples : 1, ncolor = 0;
    for (uint32_t t = 0; t < 8; t++) {
        VkFormat f = (VkFormat)k->color_fmt[t];
        if (!f) continue;
        ncolor++;
        int blend = (k->blend_enable >> t & 1) && !(k->color_int >> t & 1);
        VkFormatFeatureFlags want = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | (blend ? VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT : 0);
        if (!format_has(f, want, 0)) return snprintf(why, cap, "target %u's format %d", t, (int)f), 0;
        for (int i = 0; blend && i < 4; i++) {
            VkBlendFactor b = vk_state_blend_factor(k->blend[t][i]);
            if (b >= VK_BLEND_FACTOR_SRC1_COLOR && b <= VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA && !g_vk.caps.dual_src)
                return snprintf(why, cap, "dual-source blending"), 0;
        }
    }
    VkFormat zs[2] = {(VkFormat)k->depth_fmt, (VkFormat)k->stencil_fmt};
    for (int i = 0; i < 2; i++)
        if (zs[i] && !format_has(zs[i], VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT, 0))
            return snprintf(why, cap, "depth/stencil format %d", (int)zs[i]), 0;
    VkSampleCountFlags counts = ncolor ? L->framebufferColorSampleCounts : 0;
    if (zs[0] || zs[1]) counts = ncolor ? counts & L->framebufferDepthSampleCounts : L->framebufferDepthSampleCounts;
    if (!ncolor && !zs[0] && !zs[1]) counts = L->framebufferNoAttachmentsSampleCounts;
    if (!(counts & samples)) return snprintf(why, cap, "%u samples", samples), 0;
    for (uint32_t loc = 0; loc < 16; loc++) {
        if (!(st[0]->inputs_mask >> loc & 1)) continue;
        const uint8_t *w = (const uint8_t *)&k->vattr[loc];
        VkFormat vf = vk_state_vertex_format((int)vk_state_field(VKS_VATTR_FORMAT, w));
        if (!vf) continue;   // read as (0, 0, 0, 1) from the default binding, as the draw path does
        if (!format_has(vf, VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT, 1) ||
            vk_state_field(VKS_VATTR_OFFSET, w) > L->maxVertexInputAttributeOffset)
            return snprintf(why, cap, "vertex attribute %u (format %d)", loc, (int)vf), 0;
    }
    return 1;
}

static void hex(const uint8_t key[32], char out[65]) {
    static const char D[] = "0123456789abcdef";
    for (int i = 0; i < 32; i++) out[2 * i] = D[key[i] >> 4], out[2 * i + 1] = D[key[i] & 15];
    out[64] = 0;
}

static int any(const uint8_t *p, size_t n) {
    for (size_t i = 0; i < n; i++)
        if (p[i]) return 1;
    return 0;
}

static void made(int shipped, uint64_t ns) {
    add(&g_made, 1), add(&g_ns, ns), max_of(&g_max_ns, ns);
    if (shipped) add(&g_s_made, 1);
}

// A local key list can outlive a shader pack. Distinguish unavailable prewarm candidates from a
// missing shader at draw time, and show where to look without logging every repeated combination.
// doc: docs/dev/reference/vk-pipelines.md#made-ahead
static void skipped_shader(int shipped, int stage, const char *key) {
    static const char *const stages[] = {"vs", "fs", "gs", "tcs", "tes", "cs"};
    if (__atomic_fetch_add(&g_skip_shader, 1, __ATOMIC_RELAXED) < DEVICE_LOGS)
        rt_log("vk prewarm: %s list, %s %.16s unavailable for preparation, checked again if drawn",
               shipped ? "shipped" : "local", stages[stage], key);
    if (shipped) add(&g_s_skip_shader, 1);
}

// A compute record: the translation by key, then its pipeline into the compute table (vk_pipe.c compute_for).
static void make_compute(const VkKeyRec *r, int shipped) {
    char key[65];
    hex(r->key[5], key);
    VkShader *cs = vk_shader_by_key(key, 5);
    if (!cs || !cs->module) return skipped_shader(shipped, 5, key);
    uint64_t ns = 0;
    int got = vk_pipe_make_compute_ahead(cs, &ns);
    if (got > 0) made(shipped, ns), add(&g_compute, 1);
    else if (got == 0) add(&g_already, 1);
    else add(&g_failed, 1);
}

static void make_one(const VkKeyRec *r, int shipped) {
    if (any(r->key[5], 32)) return make_compute(r, shipped);
    VkShader *st[6] = {0};
    char key[65], why[160];
    for (int i = 0; i < 5; i++) {
        if (!any(r->key[i], 32)) continue;
        hex(r->key[i], key);
        if (!(st[i] = vk_shader_by_key(key, i)) || !st[i]->module) return skipped_shader(shipped, i, key);
    }
    if (!device_ok(&r->state, st, why, sizeof why)) {
        if (__atomic_fetch_add(&g_device_logs, 1, __ATOMIC_RELAXED) < DEVICE_LOGS)
            rt_log("vk prewarm: a listed pipeline (vs %.12s%s) is not made ahead: this device lacks %s; its draw makes it",
                   st[0]->key, shipped ? ", of the shipped list" : "", why);
        add(&g_skip_device, 1);
        if (shipped) add(&g_s_skip_device, 1);
        return;
    }
    VkGfxKey tk = r->state;
    for (int i = 0; i < 5; i++) tk.shader[i] = st[i] ? st[i]->tid : 0;
    uint64_t ns = 0;
    vk_motion_warm(&tk, st);
    int got = vk_pipe_make_ahead(&tk, st, &ns);   // 1 made, 0 made or being made by another thread, -1 failed
    if (got > 0) made(shipped, ns);
    else if (got == 0) add(&g_already, 1);
    else add(&g_failed, 1);
    // The local sampler has no game key on disk. Prepare it alongside the matching composite even if
    // FXAA is currently selected: the user can change AA later. Retain the draw-time retry on failure.
    if (got >= 0 && vk_fxaa_candidate(&tk, st[0], st[1])) {
        tk.fxaa_off = 1;
        int result = vk_pipe_make_ahead(&tk, st, &ns);
        if (result > 0) add(&g_scene_made, 1);
        if (result < 0) add(&g_scene_failed, 1);
    }
}

// Setup only. Use the game's real stage combinations after the exact states, never their Cartesian product.
// Wait for the pack once per worker to avoid competing with its bulk read. Recheck memory in batches
// as driver allocations grow. The full pipeline code remains available on unsupported devices.
// doc: docs/dev/reference/vk-pipelines.md#programs-from-the-game
static int has_room(void) {
    PlatProcMem mem = {0};
    plat_process_memory_ex(&mem);
    return vk_shader_preload_budget(&mem) != 0;
}

static int make_program(const VkProgramRec *r) {
    VkShader *st[6] = {0};
    if ((!g_vk.caps.geometry && any(r->key[2], 32)) || (!g_vk.caps.tess && any(r->key[3], 32))) return 0;
    for (int i = 0; i < 5; i++) {
        if (!any(r->key[i], 32)) continue;
        char key[65];
        hex(r->key[i], key);
        if (!(st[i] = vk_shader_by_key(key, i)) || !st[i]->module) return -1;
    }
    return vk_pipe_program(r, st, 0);
}

static void programs(void) {
    if (!g_programs) return;
    uint64_t loaded, total, refused;
    while (!vk_shader_preload_progress(&loaded, &total, &refused)) {
        if (__atomic_load_n(&g_stop, __ATOMIC_ACQUIRE)) return;
        plat_sleep_ns(5000000);
    }
    if (!total || !has_room()) __atomic_store_n(&g_limited, 1, __ATOMIC_RELEASE);
    while (!__atomic_load_n(&g_stop, __ATOMIC_ACQUIRE)) {
        size_t i = __atomic_fetch_add(&g_next_program, 1, __ATOMIC_RELAXED);
        if (i >= g_programs) break;
        if (!(i & 511) && !has_room()) __atomic_store_n(&g_limited, 1, __ATOMIC_RELEASE);
        int result = __atomic_load_n(&g_limited, __ATOMIC_ACQUIRE) ? 0 : make_program(vk_program_record(i));
        if (result == 0) add(&g_program_skipped, 1);
        if (result < 0) add(&g_program_failed, 1);
        add(&g_program_done, 1);
    }
}

// --vk-shader-disk-order: on a hard disk the listed pipelines' shaders, which lie all over the pack, are read once in
// the file's order by the first worker, before any worker asks for one.
// doc: docs/dev/reference/vk-shaders.md#on-a-hard-disk
enum { ORDER_NONE, ORDER_WANTED, ORDER_READING };
static int g_order;   // atomic

static int order_wanted(void) {
    const char *v = cfg_str("vk-shader-disk-order");
    return !strcmp(v, "on") || (strcmp(v, "off") && vk_pack_on_hard_disk());
}

static void read_in_order(void) {
    int want = ORDER_WANTED;
    if (!__atomic_compare_exchange_n(&g_order, &want, ORDER_READING, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        while (__atomic_load_n(&g_order, __ATOMIC_ACQUIRE) != ORDER_NONE && !__atomic_load_n(&g_stop, __ATOMIC_ACQUIRE))
            plat_sleep_ns(2000000);
        return;
    }
    uint64_t t0 = plat_now_ns(), bytes = 0;
    VkPackKey *keys = malloc((g_n ? g_n : 1) * 6 * sizeof *keys);
    size_t n = 0;
    for (size_t i = 0; keys && i < g_n; i++)
        for (int s = 0; s < 6; s++)
            if (any(g_list[i].key[s], 32)) memcpy(keys[n].key, g_list[i].key[s], 32), keys[n++].stage = (uint8_t)s;
    if (keys) bytes = vk_pack_read_ahead(keys, n, &g_stop);
    free(keys);
    rt_log("vk prewarm: the listed shaders read in the pack's order: %.1f MiB in %.0f ms (vk-shader-disk-order %s)",
           bytes / 1048576.0, (plat_now_ns() - t0) / 1e6, cfg_str("vk-shader-disk-order"));
    __atomic_store_n(&g_order, ORDER_NONE, __ATOMIC_RELEASE);
}

static void worker(void *arg) {
    (void)arg;
    plat_thread_background();
    read_in_order();
    for (;;) {
        if (__atomic_load_n(&g_stop, __ATOMIC_ACQUIRE)) break;
        size_t i = __atomic_fetch_add(&g_next, 1, __ATOMIC_RELAXED);
        if (i >= g_n) break;
        make_one(&g_list[i], g_shipped[i]);
        add(&g_processed, 1);
    }
    programs();
    if (!__atomic_sub_fetch(&g_running, 1, __ATOMIC_ACQ_REL)) __atomic_store_n(&g_end_ns, plat_now_ns(), __ATOMIC_RELEASE);
}

// --vk-prewarm-threads, or 0: half the logical processors less one, 1 to 6 (the game's own threads keep the rest).
// The shader preload (vk_shader_preload.c) uses the same count: both are background work started with the device.
int vk_prewarm_thread_count(void) {
    int64_t n = cfg_int("vk-prewarm-threads");
    if (n <= 0) n = (int64_t)plat_cpu_count() / 2 - 1;
    return n < 1 ? 1 : n > MAX_THREADS ? MAX_THREADS : (int)n;
}

// The union of this PC's records (first) and the shipped list's (vk_states_load) into g_list and g_shipped, compute
// records first: a dispatch has no draw's slack, and there are few (6 or 7 in a run, 2026-12-08). The shipped list's
// records are held back from this PC's list (vk_keys_hold_back). 0 when out of host memory (this PC's list alone, in
// its order, is kept then).
// doc: docs/dev/reference/vk-pipelines.md#the-shipped-list
static int take_union(VkKeyRec *own, size_t n_own) {
    size_t n_ship = 0;
    VkKeyRec *ship = vk_states_load(&n_ship);
    for (size_t i = 0; i < n_ship; i++) vk_keys_normalize(&ship[i]);
    const VkPackKey *compute = NULL;
    size_t n_compute = vk_shader_preload_compute(&compute);
    size_t total = n_own + n_ship + n_compute, cap = 1;
    while (cap < 2 * total) cap <<= 1;
    VkKeyRec *all = malloc((total ? total : 1) * sizeof *all);
    uint8_t *from = malloc(total ? total : 1);
    uint64_t *set = calloc(cap, sizeof *set);
    if (!all || !from || !set) {
        free(all), free(from), free(set), free(ship);
        rt_log("vk prewarm: out of host memory: the shipped list is not used this run");
        g_list = own, g_n = g_own = n_own, g_shipped = calloc(n_own ? n_own : 1, 1);
        return 0;
    }
    if (ship) vk_keys_hold_back(ship, n_ship);
    g_shipped_read = n_ship;
    size_t k = 0;
    // Keep the pack additions separate. They need no render state and do not enter a list of observed draws.
    // doc: docs/dev/reference/vk-pipelines.md#made-ahead
    for (int pass = 0; pass < 5; pass++) {
        int packed = pass == 2, shipped = pass == 1 || pass == 4;
        size_t n = packed ? n_compute : shipped ? n_ship : n_own;
        for (size_t i = 0; i < n; i++) {
            VkKeyRec cs;
            const VkKeyRec *r;
            if (packed) {
                memset(&cs, 0, sizeof cs);
                memcpy(cs.key[5], compute[i].key, 32);
                vk_keys_rec_seal(&cs);
                r = &cs;
            } else {
                r = shipped ? &ship[i] : &own[i];
                if (any(r->key[5], 32) != (pass < 2)) continue;
            }
            size_t j = (size_t)r->hash & (cap - 1);
            while (set[j] && set[j] != r->hash) j = (j + 1) & (cap - 1);
            if (set[j]) {
                g_in_both += shipped;   // an older shipped list may also repeat a normalized key
                continue;
            }
            set[j] = r->hash, all[k] = *r, from[k++] = (uint8_t)shipped;
            g_from_shipped += shipped;
            g_from_pack += packed;
        }
    }
    free(set), free(ship), free(own);
    g_list = all, g_shipped = from, g_n = k, g_own = n_own;
    return 1;
}

void vk_prewarm_start(void) {
    g_next = 0, g_stop = 0, g_nthr = 0, g_running = 0, g_end_ns = 0, g_device_logs = 0;
    g_made = g_ns = g_max_ns = g_failed = g_skip_shader = g_skip_device = g_already = g_compute = 0;
    g_s_made = g_s_skip_shader = g_s_skip_device = 0;
    g_scene_made = g_scene_failed = g_processed = 0;
    g_program_done = g_program_failed = g_program_skipped = g_next_program = 0;
    g_limited = 0;
    // Only Setup makes the parts of every shader combination. A start makes the listed pipelines alone, and a draw
    // outside the list restores its two parts from the cache Setup filled (vk_pipe_lib.c).
    // doc: docs/dev/reference/vk-pipelines.md#programs-from-the-game
    int libraries = g_vk.caps.fast_link && cfg_bool("vk-program-libraries") && cfg_bool("vk-shader-preload");
    g_programs = libraries && g_vkcfg.prepare_only ? vk_program_count() : 0;
    vk_lib_restore(libraries && !g_vkcfg.prepare_only && g_vk.caps.cache_control && vk_program_count());
    if (libraries && !g_vkcfg.prepare_only && !g_vk.caps.cache_control)
        rt_log("vk prewarm: cache-only library restore unavailable, using complete pipelines");
    g_own = g_from_shipped = g_in_both = g_from_pack = g_shipped_read = 0;
    size_t n_own = 0;
    VkKeyRec *own = vk_keys_list(&n_own);
    take_union(own, n_own);
    if (g_from_pack) rt_log("vk prewarm: %zu additional compute pipelines from the shader pack", g_from_pack);
    if (g_n && (!g_list || !g_shipped)) return;
    if (!g_n && !g_programs) return;
    if (g_programs) rt_log("vk prewarm: %zu program combinations for graphics libraries", g_programs);
    g_order = g_n && order_wanted() ? ORDER_WANTED : ORDER_NONE;
    int want = vk_prewarm_thread_count();
    g_t0 = plat_now_ns();
    g_running = want;
    for (int i = 0; i < want; i++)
        if ((g_thr[g_nthr] = plat_thread_start(worker, NULL, 1 << 20, "vk-prewarm"))) g_nthr++;
    if (g_nthr < want) __atomic_sub_fetch(&g_running, want - g_nthr, __ATOMIC_ACQ_REL);
    if (!g_nthr) rt_say("vk prewarm: could not start any workers, pipelines will be made at first use");
    rt_log("vk prewarm: making the %zu listed pipelines ahead of their draws on %d threads (%zu of this PC's list, %zu "
           "more of the shipped list, whose other %zu this PC's list holds)", g_n, g_nthr, g_own, g_from_shipped, g_in_both);
}

void vk_prewarm_listed(size_t *own, size_t *shipped, size_t *both) { *own = g_own, *shipped = g_from_shipped, *both = g_in_both; }

uint64_t vk_prewarm_made(void) { return __atomic_load_n(&g_made, __ATOMIC_RELAXED); }

// Observe completion of all producers before asking the motion worker. A late enqueue must never
// let boot proceed a job early, and rejected records must never keep it waiting.
// doc: docs/dev/reference/vk-pipelines.md#made-ahead
int vk_backend_prepared(VkPreparation *p) {
    int done = !__atomic_load_n(&g_running, __ATOMIC_ACQUIRE);
    p->listed = g_n;
    p->processed = __atomic_load_n(&g_processed, __ATOMIC_RELAXED);
    p->programs = g_programs;
    p->programs_done = __atomic_load_n(&g_program_done, __ATOMIC_RELAXED);
    vk_motion_progress(&p->motion_done, &p->motion_total, &p->motion_failed);
    p->loading = !vk_shader_preload_progress(&p->shaders_done, &p->shaders_total, &p->refused);
    if (!done || p->motion_done != p->motion_total || p->loading || !vk_post_ready()) return 0;
    vk_prewarm_counts(&p->made, &p->missing, &p->unsupported, &p->failed);
    p->compute = g_compute;
    p->shipped = g_shipped_read;
    p->extra_failed = g_scene_failed + vk_post_failures();
    p->programs_failed = g_program_failed;
    p->programs_skipped = g_program_skipped;
    p->libraries = vk_lib_count();
    return 1;
}

int vk_prewarm_counts(uint64_t *made, uint64_t *skip_shader, uint64_t *skip_device, uint64_t *failed) {
    *made = __atomic_load_n(&g_made, __ATOMIC_RELAXED), *failed = __atomic_load_n(&g_failed, __ATOMIC_RELAXED);
    *skip_shader = __atomic_load_n(&g_skip_shader, __ATOMIC_RELAXED);
    *skip_device = __atomic_load_n(&g_skip_device, __ATOMIC_RELAXED);
    return !__atomic_load_n(&g_running, __ATOMIC_ACQUIRE);
}

void vk_prewarm_stop(void) {
    __atomic_store_n(&g_stop, 1, __ATOMIC_RELEASE);
    for (int i = 0; i < g_nthr; i++) plat_thread_join(g_thr[i]);
    if (g_programs)
        rt_log("vk prewarm: %llu/%zu programs processed, %llu failed, %llu skipped%s",
               (unsigned long long)g_program_done, g_programs, (unsigned long long)g_program_failed,
               (unsigned long long)g_program_skipped, g_limited ? " (pack or memory limit)" : "");
    g_programs = 0;
    if (g_n) {
        uint64_t waits, wait_ns, wait_max, used, end = g_end_ns ? g_end_ns : plat_now_ns();
        vk_pipe_ahead_stats(&waits, &wait_ns, &wait_max, &used);
        rt_log("vk prewarm: %zu listed: %llu made ahead (%llu of them compute) in %.0f ms from the start on %d threads (%.1f ms of making, "
               "longest %.1f ms), %llu failed, %llu skipped for a shader that cannot be loaded and %llu for this device, "
               "%llu made by their draw first; %s; draws took %llu made ahead and waited for one being made %llu times "
               "(%.1f ms, longest %.1f ms)", g_n, (unsigned long long)g_made, (unsigned long long)g_compute, (end - g_t0) / 1e6, g_nthr, g_ns / 1e6,
               g_max_ns / 1e6, (unsigned long long)g_failed, (unsigned long long)g_skip_shader,
               (unsigned long long)g_skip_device, (unsigned long long)g_already,
               g_end_ns ? "the list was done" : "the run ended first", (unsigned long long)used,
               (unsigned long long)waits, wait_ns / 1e6, wait_max / 1e6);
        if (g_scene_made || g_scene_failed)
            rt_log("vk prewarm: local scene samplers outside the list: %llu made ahead, %llu failed",
                   (unsigned long long)g_scene_made, (unsigned long long)g_scene_failed);
        if (g_from_shipped)
            rt_log("vk prewarm: of the %zu only the shipped list holds: %llu made ahead, %llu skipped for a shader that "
                   "cannot be loaded and %llu for this device", g_from_shipped, (unsigned long long)g_s_made,
                   (unsigned long long)g_s_skip_shader, (unsigned long long)g_s_skip_device);
    }
    free(g_list), free(g_shipped);
    g_list = NULL, g_shipped = NULL, g_n = 0, g_nthr = 0;
}
