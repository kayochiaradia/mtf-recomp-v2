// The Advanced tab's Vulkan settings applied at once: each one's applier (cfg_watch) sets the copy its module reads
// at each use, so a change from the menu takes effect at the next draw, job or memory sweep. What each change leaves
// as it was is said beside it (docs/tested/settings.md#could-become-live).
// doc: docs/dev/reference/vk-backend.md#settings-applied-at-once
#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "base/cfg_hooks.h"
#include "vk_int.h"
#include "vk_neural.h"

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

// Off masks both saved filters for this run. A pending method change applies on the next start.
// doc: docs/dev/reference/vk-backend.md#the-upscaler-row
static int disable_aa;
static void method(void *ctx, const char *key, const char *v) {
    (void)ctx, (void)key;
    __atomic_store_n(&disable_aa, !strcmp(v, "off"), __ATOMIC_RELAXED);
}
int vk_aa_disabled(void) { return __atomic_load_n(&disable_aa, __ATOMIC_RELAXED); }

static int texture_af;

static void filtering(void *ctx, const char *key, const char *v) {
    (void)ctx, (void)key;
    __atomic_store_n(&texture_af, on(v), __ATOMIC_RELAXED);
}

int vk_texture_af(void) { return __atomic_load_n(&texture_af, __ATOMIC_RELAXED); }

// Startup registers the live appliers before reading settings.toml. Check the run value only when a
// matching shadow map is created. Pending restart choices stay in the store's separate saved value.
// doc: docs/dev/reference/vk-backend.md#optional-scene-quality
int vk_shadow_hd(void) { return cfg_bool("shadow-hd"); }

void vk_live_settings(void) {
    __atomic_store_n(&texture_af, cfg_bool("texture-af"), __ATOMIC_RELAXED);
    cfg_watch("texture-af", filtering, NULL);
    method(NULL, NULL, cfg_str("upscaler"));
    cfg_watch("upscaler", method, NULL);
    vk_smaa_settings();
    vk_neural_settings();
    vk_fxaa_set(cfg_bool("fxaa"));
    cfg_watch("fxaa", fxaa, NULL);
    cfg_watch("vk-mem-trim", trim, NULL);
    cfg_watch("vk-indirect-draws", indirect, NULL);
    cfg_watch("vk-viewport-fix", viewport_fix, NULL);
    cfg_watch("vk-serial", serial, NULL);   // vk-translate has no row since plano-23: read once at the start
}
