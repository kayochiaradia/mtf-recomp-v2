// Every translation of the shader packs loaded at the start, on background threads (--vk-shader-preload 1), so that the
// thread that draws finds each one loaded instead of reading two files and making a module at its first draw.
// doc: docs/dev/reference/vk-shaders.md#loaded-at-the-start
//
// Measured in the play session of 2026-12-10: 88 loads of 7 to 9 ms each on the replay thread, half a frame each.
// Here the packs (vk_shader_pack.c) are read in one go when the device exists, then a few threads take the keys of
// their index in turn and load each one by key (vk_shader.c: the loader that already handles a translation asked for
// by two threads at once, and a draw that needs one being loaded waits for that one). A key no thread has reached when
// a draw needs it is loaded by the draw, as before. The threads run below normal priority, as the prewarm's do, and
// the packs' memory is given back when the last of them is done. Without a pack in use nothing is preloaded: the
// translations are loaded at their first use from their loose files (the loose folder is not listed here: reading
// 735 JSON files to learn their stages would be the cost this removes).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "vk_int.h"

enum { MAX_THREADS = 6 };

static PlatThread *g_lead;
static int g_nthr;
static VkPackKey *g_keys;
static VkPackKey *g_compute;
static size_t g_ncompute;
static size_t g_n;
static size_t g_next;                 // the next key to take (atomic)
static int g_stop;                    // the run ends: take no more (atomic)
static int g_running;                 // lead worker not yet joined with its helpers (atomic)
static uint64_t g_total;              // entries in packs that could be held (atomic)
static uint64_t g_t0, g_end_ns;       // the start; when the last thread was done
static uint64_t g_loaded, g_refused;  // atomics

static void hex(const uint8_t key[32], char out[65]) {
    static const char D[] = "0123456789abcdef";
    for (int i = 0; i < 32; i++) out[2 * i] = D[key[i] >> 4], out[2 * i + 1] = D[key[i] & 15];
    out[64] = 0;
}

static void worker(void *arg) {
    (void)arg;
    plat_thread_background();
    char key[65];
    for (;;) {
        if (__atomic_load_n(&g_stop, __ATOMIC_ACQUIRE)) break;
        size_t i = __atomic_fetch_add(&g_next, 1, __ATOMIC_RELAXED);
        if (i >= g_n) break;
        hex(g_keys[i].key, key);
        __atomic_add_fetch(vk_shader_preload_one(key, g_keys[i].stage) ? &g_loaded : &g_refused, 1, __ATOMIC_RELAXED);
    }
}

// The 655 MiB static pack added about 1.4 GiB of resident memory once loaded on the test PC.
// Budget up to four copies including staging and the driver, leaving 8 GiB for the game and OS.
// Always retain the indexed path if the platform cannot report available physical memory.
// doc: docs/dev/reference/vk-shaders.md#the-static-pack
uint64_t vk_shader_preload_budget(const PlatProcMem *mem) {
    const uint64_t gib = 1ull << 30;
    uint64_t available = mem->ram_free;
    if (mem->commit_limit) {
        if (mem->commit_used >= mem->commit_limit) return 0;
        uint64_t left = mem->commit_limit - mem->commit_used;
        if (available > left) available = left;
    }
    if (available <= 8 * gib) return 0;
    uint64_t budget = (available - 8 * gib) / 4;
    return budget < gib ? budget : gib;
}

// Opening the large pack must not hold up the window or lookups by the pipeline workers. One of
// the requested threads prepares the list, loads alongside the others, then joins them all.
// doc: docs/dev/reference/vk-shaders.md#loaded-at-the-start
static void lead(void *arg) {
    (void)arg;
    plat_thread_background();
    // Setup alone loads the big pack whole: it makes every program's parts. A start used 2,893 of its 35,045
    // translations and kept two copies of each (ours and the driver's module); they are read by key instead.
    if (g_vkcfg.prepare_only) {
        PlatProcMem mem = {0};
        plat_process_memory_ex(&mem);
        vk_pack_hold_indexed(vk_shader_preload_budget(&mem), &g_stop);
    }
    g_n = vk_pack_keys(&g_keys);
    __atomic_store_n(&g_total, g_n, __ATOMIC_RELEASE);
    if (g_n && !__atomic_load_n(&g_stop, __ATOMIC_ACQUIRE)) {
        PlatThread *helpers[MAX_THREADS - 1];
        int want = vk_prewarm_thread_count();
        g_nthr = 1;
        for (int i = 1; i < want; i++) {
            PlatThread *t = plat_thread_start(worker, NULL, 1 << 20, "vk-preload");
            if (t) {
                helpers[g_nthr - 1] = t;
                g_nthr++;
            }
        }
        rt_log("vk shader preload: loading %zu translations on %d threads", g_n, g_nthr);
        worker(NULL);
        for (int i = 0; i < g_nthr - 1; i++) plat_thread_join(helpers[i]);
        if (g_next >= g_n) vk_pack_close_all();
    }
    g_end_ns = plat_now_ns();
    __atomic_store_n(&g_running, 0, __ATOMIC_RELEASE);
}

void vk_shader_preload_start(void) {
    g_next = 0, g_stop = 0, g_nthr = 0, g_running = 0, g_end_ns = 0, g_loaded = g_refused = g_total = 0, g_n = 0;
    if (!cfg_bool("vk-shader-preload")) {
        rt_log("vk shader preload: off (--vk-shader-preload 0): translations are loaded at their first use, from their loose files");
        return;
    }
    g_t0 = plat_now_ns();
    int packs = vk_pack_open_all(g_vkcfg.shader_dirs);
    if (!packs) {
        rt_log("vk shader preload: no shader pack in use (%d found: %s): translations are loaded at their first use, from "
               "their loose files; tools/shaders/pack.py makes a pack", packs, g_vkcfg.shader_dirs ? g_vkcfg.shader_dirs : "no folder");
        return;
    }
    // The preload may finish and release resident packs before the pipeline workers start.
    if (cfg_bool("vk-prewarm")) g_ncompute = vk_pack_compute_keys(&g_compute);
    g_running = 1;
    g_lead = plat_thread_start(lead, NULL, 1 << 20, "vk-preload");
    if (!g_lead) {
        g_running = 0;
        rt_log("vk shader preload: no worker available, translations remain available by key");
    }
}

size_t vk_shader_preload_compute(const VkPackKey **out) {
    *out = g_compute;
    return g_ncompute;
}

int vk_shader_preload_progress(uint64_t *done, uint64_t *total, uint64_t *refused) {
    int ready = !__atomic_load_n(&g_running, __ATOMIC_ACQUIRE);
    *refused = __atomic_load_n(&g_refused, __ATOMIC_RELAXED);
    *done = __atomic_load_n(&g_loaded, __ATOMIC_RELAXED) + *refused;
    *total = __atomic_load_n(&g_total, __ATOMIC_ACQUIRE);
    return ready;
}

void vk_shader_preload_stop(void) {
    __atomic_store_n(&g_stop, 1, __ATOMIC_RELEASE);
    if (g_lead) plat_thread_join(g_lead), g_lead = NULL;
    if (g_n) {
        uint64_t end = g_end_ns ? g_end_ns : plat_now_ns();
        rt_log("vk shader preload: %zu translations in the packs: %llu loaded and %llu refused in %.0f ms from the start on %d "
               "threads; %s", g_n, (unsigned long long)g_loaded, (unsigned long long)g_refused, (end - g_t0) / 1e6, g_nthr,
               g_next >= g_n ? "every key was taken" : "the run ended first");
    }
    vk_pack_close_all();
    vk_pack_shutdown();
    free(g_keys);
    free(g_compute);
    g_compute = NULL, g_ncompute = 0;
    g_keys = NULL, g_n = 0, g_nthr = 0;
}
