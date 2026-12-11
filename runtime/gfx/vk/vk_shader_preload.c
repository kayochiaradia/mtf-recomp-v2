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

static PlatThread *g_thr[MAX_THREADS];
static int g_nthr;
static VkPackKey *g_keys;
static size_t g_n;
static size_t g_next;                 // the next key to take (atomic)
static int g_stop;                    // the run ends: take no more (atomic)
static int g_running;                 // threads not yet done (atomic)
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
    if (!__atomic_sub_fetch(&g_running, 1, __ATOMIC_ACQ_REL)) {
        __atomic_store_n(&g_end_ns, plat_now_ns(), __ATOMIC_RELEASE);
        if (__atomic_load_n(&g_next, __ATOMIC_RELAXED) >= g_n) vk_pack_close_all();   // every key was taken: no need of them
    }
}

void vk_shader_preload_start(void) {
    g_next = 0, g_stop = 0, g_nthr = 0, g_running = 0, g_end_ns = 0, g_loaded = g_refused = 0, g_n = 0;
    if (!cfg_bool("vk-shader-preload")) {
        rt_log("vk shader preload: off (--vk-shader-preload 0): translations are loaded at their first use, from their loose files");
        return;
    }
    g_t0 = plat_now_ns();
    int packs = vk_pack_open_all(g_vkcfg.shader_dirs);
    g_n = vk_pack_keys(&g_keys);
    if (!g_n && packs) {
        rt_log("vk shader preload: the %d pack(s) in use are too big to hold: their translations are read from them at their "
               "first use (vk-shaders.md#the-static-pack)", packs);
        return;
    }
    if (!g_n) {
        rt_log("vk shader preload: no shader pack in use (%d found: %s): translations are loaded at their first use, from "
               "their loose files; tools/shaders/pack.py makes a pack", packs, g_vkcfg.shader_dirs ? g_vkcfg.shader_dirs : "no folder");
        return;
    }
    int want = vk_prewarm_thread_count();
    g_running = want;
    for (int i = 0; i < want; i++)
        if ((g_thr[g_nthr] = plat_thread_start(worker, NULL, 1 << 20, "vk-preload"))) g_nthr++;
    if (g_nthr < want) __atomic_sub_fetch(&g_running, want - g_nthr, __ATOMIC_ACQ_REL);
    if (!g_nthr) {   // no thread could be made: the draws load them, as before
        rt_log("vk shader preload: no thread could be started: translations are loaded at their first use");
        vk_pack_close_all();
        return;
    }
    rt_log("vk shader preload: loading the %zu translations of %d packs ahead of their draws on %d threads", g_n, packs, g_nthr);
}

void vk_shader_preload_stop(void) {
    __atomic_store_n(&g_stop, 1, __ATOMIC_RELEASE);
    for (int i = 0; i < g_nthr; i++) plat_thread_join(g_thr[i]);
    if (g_n) {
        uint64_t end = g_end_ns ? g_end_ns : plat_now_ns();
        rt_log("vk shader preload: %zu translations in the packs: %llu loaded and %llu refused in %.0f ms from the start on %d "
               "threads; %s", g_n, (unsigned long long)g_loaded, (unsigned long long)g_refused, (end - g_t0) / 1e6, g_nthr,
               g_next >= g_n ? "every key was taken" : "the run ended first");
    }
    vk_pack_close_all();
    vk_pack_shutdown();
    free(g_keys);
    g_keys = NULL, g_n = 0, g_nthr = 0;
}
