// The Advanced tab's Vulkan settings applied at once: each one's applier (cfg_watch) sets the copy its module reads
// at each use, so a change from the menu takes effect at the next draw, job or memory sweep. What each change leaves
// as it was is said beside it (docs/tested/settings.md#could-become-live).
// doc: docs/dev/reference/vk-backend.md#settings-applied-at-once
#include <stdlib.h>

#include "base/cfg.h"
#include "base/cfg_hooks.h"
#include "base/log.h"
#include "vk_int.h"

static int on(const char *v) { return v && strtol(v, NULL, 0) != 0; }

static void trim(void *ctx, const char *key, const char *v) {   // the next sweep gives memory back, or keeps it
    (void)ctx, (void)key;
    vk_mem_trim_set(on(v));
}

static void indirect(void *ctx, const char *key, const char *v) {   // the next indirect draw is drawn, or left out
    (void)ctx, (void)key;
    vk_indirect_set(on(v));
}

static void viewport_fix(void *ctx, const char *key, const char *v) {   // from the next draw's viewports
    (void)ctx, (void)key;
    vk_viewport_fix_set(on(v));
}

// The shader loader reads the value (an aligned int) at each shader it cannot find: a translation already queued or
// running finishes as it started.
static void translate(void *ctx, const char *key, const char *v) {
    (void)ctx, (void)key;
    int t = (int)strtol(v ? v : "1", NULL, 0);
    if (__atomic_exchange_n(&g_vkcfg.translate, t, __ATOMIC_RELAXED) == t) return;
    uint64_t loaded, translated, missing, ns;
    vk_shader_stats(&loaded, &translated, &missing, &ns);
    rt_log("vk shader: missing shaders %s (vk-translate %d); so far %llu translated at run time, %llu unusable",
           t == 0 ? "skipped" : t == 2 ? "translated before their draw" : "translated meanwhile", t,
           (unsigned long long)translated, (unsigned long long)missing);
}

// From the next job; NVIDIA's diagnostic checkpoints (vk_caps.c) are set up with the device, only when the run
// started with it.
static void serial(void *ctx, const char *key, const char *v) {
    (void)ctx, (void)key;
    vk_sync_serial_set(on(v));
}

static void fxaa(void *ctx, const char *key, const char *v) {
    (void)ctx, (void)key;
    vk_fxaa_set(on(v));
}

void vk_live_settings(void) {
    vk_fxaa_set(cfg_bool("fxaa"));
    cfg_watch("fxaa", fxaa, NULL);
    cfg_watch("vk-mem-trim", trim, NULL);
    cfg_watch("vk-indirect-draws", indirect, NULL);
    cfg_watch("vk-viewport-fix", viewport_fix, NULL);
    cfg_watch("vk-translate", translate, NULL);
    cfg_watch("vk-serial", serial, NULL);
}
