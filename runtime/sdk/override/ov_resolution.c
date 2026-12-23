// Game-owned target sizes at video setup. Offsets are relative to the verified 1.1.1 NRO.
// doc: docs/dev/reference/vi.md#native-render-resolution
#include <stdlib.h>
#include <string.h>

#include "overrides.h"
#include "base/cfg.h"
#include "base/log.h"
#include "base/picture_shape.h"
#include "boot/boot.h"
#include "memory/mem.h"
#include "platform/platform.h"

static const struct {
    uint8_t build_id[32];
    uint32_t layer_lr, query_lr, dimensions[4], scale;
} VIDEO_111 = {{0x25, 0x0a, 0x51, 0x0a, 0x93, 0x41, 0x29, 0xcb, 0x38, 0xe9,
                0x30, 0xc9, 0xa2, 0x90, 0x82, 0xb6, 0x97, 0xfd, 0x76, 0xc4},
               0x125f258, 0x125ea7c, {0x175ede8, 0x175edf0, 0x1760a30, 0x1760468}, 0x1760ef0};

static const Module *video_caller(const Cpu *c, uint32_t offset) {
    for (int i = 0; i < boot_module_count(); i++) {
        const Module *m = boot_module(i);
        if (c->x[30] - m->base == offset && !memcmp(m->build_id, VIDEO_111.build_id, sizeof m->build_id)) return m;
    }
    return NULL;
}

static uint64_t video_word(const Module *m, uint32_t offset) {
    uint64_t addr = m->base + offset;
    if (!mem_guest_ok(addr, 8, 0)) return 0;
    uint64_t word = LD64(addr);
    return mem_guest_ok(word, 4, 1) ? word : 0;
}

// Published by CreateLayer before the video-mode updates. The settings take effect at the next boot.
typedef struct {
    uint64_t scale_word;
    uint32_t width, height;
    int automatic;
} VideoMode;
static VideoMode g_video;
int rt_scene_scale_fixed;
static uint64_t g_query_lr;
static PlatMutex g_mode_lock;

static uint32_t tier_for_height(unsigned lines) {
    if (lines > 2160) return 4;
    if (lines > 1440) return 3;
    if (lines > 1080) return 2;
    return lines > 720;
}

// The guest has computed its dimensions and their halves, and is about to allocate the layer's images.
void ov_resolution_layer(const Cpu *c) {
    const Module *m = video_caller(c, VIDEO_111.layer_lr);
    if (!m) return;
    unsigned h = (unsigned)atoi(cfg_choice("output-lines"));
    int automatic = !strcmp(cfg_choice("scene-scale"), "game");   // the size the game picks; else 100 %
    uint64_t size = c->x[0] + 0x20;   // layer at +0xe8 and width at +0x108 of its renderer
    if ((cfg_int("vk-trace") || cfg_bool("vk-trace-shots")) && mem_guest_ok(size, 8, 0))
        rt_log("video: game requested layer %ux%u before output settings", LD32(size), LD32(size + 4));
    // Match the display-mode choice in the per-frame controller too. A focus loss
    // otherwise forces its minimum scale even at 100%. Keep the original policy in Game.
    __atomic_store_n(&rt_scene_scale_fixed, !automatic, __ATOMIC_RELEASE);
    const char *shape = cfg_choice("aspect-ratio");
    int wide = picture_shape_width(shape, 1440) != 2560;
    if (!h && automatic && !wide) return;
    if (!mem_guest_ok(size, 8, 1)) rt_fatal("video: renderer dimensions are inaccessible");
    VideoMode mode;
    if (!h && wide) h = LD32(size + 4);   // the game's own height, the shape asked for
    mode.width = h ? picture_shape_width(shape, h) : LD32(size);
    mode.height = h ? h : LD32(size + 4);
    mode.automatic = automatic;
    mode.scale_word = video_word(m, VIDEO_111.scale);
    if (!mode.automatic && !mode.scale_word) rt_fatal("video: renderer scale mode is inaccessible");
    if (h) {
        uint64_t targets[4];
        for (int i = 0; i < 4; i++)
            if (!(targets[i] = video_word(m, VIDEO_111.dimensions[i]))) rt_fatal("video: renderer dimension %d is inaccessible", i);
        const unsigned values[] = {mode.width, h, mode.width / 2, h / 2};
        for (int i = 0; i < 4; i++) ST32(targets[i], values[i]);
        ST32(size, mode.width);
        ST32(size + 4, h);
    }
    picture_shape_output(mode.width, mode.height);
    plat_mutex_lock(&g_mode_lock);
    g_video = mode;
    __atomic_store_n(&g_query_lr, m->base + VIDEO_111.query_lr, __ATOMIC_RELEASE);
    plat_mutex_unlock(&g_mode_lock);
    rt_log("video: renderer output %ux%u, scene scale %s", mode.width, mode.height, automatic ? "game" : "100%");
}

// The verified caller compares tiers 0..3 to the console's limits and leaves its supplied size alone for a higher
// tier. Advertise the PC-only tier only to that caller, and only for an explicit output size above 2160p.
uint32_t ov_resolution_query(const Cpu *c, uint32_t tier) {
    uint64_t caller = __atomic_load_n(&g_query_lr, __ATOMIC_ACQUIRE);
    if (!caller || c->x[30] != caller) return tier;
    plat_mutex_lock(&g_mode_lock);
    VideoMode mode = g_video;
    plat_mutex_unlock(&g_mode_lock);
    uint64_t size = c->x[20] + 0x1c;
    if (!mem_guest_ok(size, 4, 1)) rt_fatal("video: scene dimensions are inaccessible");
    ST16(size, mode.width);
    ST16(size + 2, mode.height);
    if (!mode.automatic) ST32(mode.scale_word, 0);
    return tier_for_height(mode.height);
}
