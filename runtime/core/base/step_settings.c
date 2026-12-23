// The settings of steps without a picture: game-speed, frame-rate-cap and background-30.
// doc: docs/dev/reference/frame-pipeline.md#steps-without-a-picture
//
// The first two are read through cfg_choice, whoever set them (the file, the menu, the command line, the diagnostic's flips):
// a value the table does not list warns and reads as the default (review of 2026-12-20, generator finding 7).
#include "step_settings.h"

#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "base/cfg_hooks.h"
#include "base/cfg_table.h"
#include "base/log.h"
#include "platform/platform.h"

// atomic: -1 before step_settings_watch (self-tests read the run's value); any thread writes, every module reads
static int g_realtime = -1, g_cap = -1;
static int g_session;   // atomic: step_settings_session
static int g_away;      // atomic: background-30
static int g_display;   // atomic: whole pictures a second the display shows with V-Sync (0: no limit)
static int g_shared;    // atomic: the same with room for made pictures beside each of the game's (0: none are made)

static int speed_setting(void) { return !strcmp(cfg_choice("game-speed"), "realtime"); }
static int cap_setting(void) { return atoi(cfg_choice("frame-rate-cap")); }

int step_settings_floor(int cap) { return cap <= 30 ? 2 : 1; }

int step_settings_realtime(void) {
    int r = __atomic_load_n(&g_realtime, __ATOMIC_RELAXED);
    if (r < 0) __atomic_store_n(&g_realtime, r = speed_setting(), __ATOMIC_RELAXED);
    return r;
}

int step_settings_cap(void) {
    int c = __atomic_load_n(&g_cap, __ATOMIC_RELAXED);
    if (c < 0) __atomic_store_n(&g_cap, c = cap_setting(), __ATOMIC_RELAXED);
    c = step_settings_limited(c, __atomic_load_n(&g_display, __ATOMIC_RELAXED));
    c = step_settings_limited(c, __atomic_load_n(&g_shared, __ATOMIC_RELAXED));
    if (c > 60 && __atomic_load_n(&g_session, __ATOMIC_RELAXED)) c = 60;
    if (!__atomic_load_n(&g_away, __ATOMIC_RELAXED)) return c;
    PlatWindowState w = {0};
    plat_window_state(&w);
    return step_settings_away(c, 1, w.open, w.focused);
}

void step_settings_session(int active) {
    if (__atomic_exchange_n(&g_session, active, __ATOMIC_RELAXED) != active && __atomic_load_n(&g_cap, __ATOMIC_RELAXED) > 60)
        rt_log("frame-rate-cap: %s", active ? "60 steps a second while connected to another PC" : "the setting's again");
}

int step_settings_away(int cap, int on, int window_open, int focused) {
    return on && window_open && !focused && cap > 30 ? 30 : cap;
}

int step_settings_limited(int cap, int display) {
    if (cap <= 60 || !display || display >= cap) return cap;
    return display > 60 ? display : 60;
}

// doc: docs/dev/reference/frame-pipeline.md#the-displays-limit
void step_settings_display(uint32_t refresh_mhz) {
    int hz = (int)(refresh_mhz / 1000), was = __atomic_exchange_n(&g_display, hz, __ATOMIC_RELAXED);
    int cap = __atomic_load_n(&g_cap, __ATOMIC_RELAXED), now = step_settings_limited(cap, hz);
    if (now != step_settings_limited(cap, was))
        rt_log("frame-rate-cap %d: the match at %d steps a second (%s)", cap, now,
               now < cap ? "what this display shows with V-Sync" : "nothing here limits it");
}

// doc: docs/dev/reference/vk-framegen.md#the-games-rate
int step_settings_share(uint32_t refresh_mhz, int pictures) {
    for (int n = pictures; n > 1; n--)   // 2 % over, as vk_fg_factor: 60 on 119.88 Hz has two refreshes
        if ((uint64_t)refresh_mhz * 102 / 100 >= 60000ull * (uint64_t)n) {
            int hz = (int)(refresh_mhz / 1000 / (uint32_t)n);
            return hz > 60 ? hz : 60;
        }
    return 0;
}

// doc: docs/dev/reference/vk-framegen.md#the-games-rate
void step_settings_framegen(uint32_t refresh_mhz, int pictures) {
    int hz = step_settings_share(refresh_mhz, pictures), was = __atomic_exchange_n(&g_shared, hz, __ATOMIC_RELAXED);
    int cap = __atomic_load_n(&g_cap, __ATOMIC_RELAXED);
    if (hz == was || cap <= 60) return;
    if (hz) rt_log("frame-rate-cap %d: the match at most at %d steps a second (room for frame generation's pictures)", cap, hz);
    else rt_log("frame-rate-cap %d: frame generation no longer limits it", cap);
}

// Read once, by the limiter's thread (the game's main thread).
int step_settings_rates(const int **out) {
    static int rates[16], n = -1;
    if (n < 0) {
        n = 0;
        for (int i = 0; i < CFG_TABLE.noptions; i++) {
            const CfgOption *o = &CFG_TABLE.options[i];
            if (strcmp(o->key, "frame-rate-cap") || o->row < 0) continue;
            const CfgRow *r = &CFG_TABLE.rows[o->row];
            for (int k = 0; k < r->nchoices && n < 16; k++)
                if (atoi(r->choices[k].value) > 60) rates[n++] = atoi(r->choices[k].value);
        }
    }
    *out = rates;
    return n;
}

static void on_speed(void *ctx, const char *key, const char *value) {
    (void)ctx, (void)key, (void)value;
    int r = speed_setting();
    if (__atomic_exchange_n(&g_realtime, r, __ATOMIC_RELAXED) == r) return;
    rt_log("game-speed %s: %s", r ? "realtime" : "per-frame",
           r ? "the runtime's step clock paces the game and the match's rate, then pictures, are given up when the PC "
               "falls behind"
             : "every picture is drawn (slow motion when the PC falls behind); the game's own limiter paces it, or the "
               "runtime's step clock with a cap of 30");
}

static void on_cap(void *ctx, const char *key, const char *value) {
    (void)ctx, (void)key, (void)value;
    int c = cap_setting(), f = step_settings_floor(c);
    if (__atomic_exchange_n(&g_cap, c, __ATOMIC_RELAXED) == c) return;
    if (c > 60)
        rt_log("frame-rate-cap %d: the match at %d steps a second, each step worth 60/%d of the game's, a picture every "
               "step; elsewhere 60", c, c, c);
    else
        rt_log("frame-rate-cap %d: one picture every %d step%s at most", c, f, f > 1 ? "s" : "");
}

static void on_away(void *ctx, const char *key, const char *value) {
    (void)ctx, (void)key;
    __atomic_store_n(&g_away, !strcmp(value, "1"), __ATOMIC_RELAXED);
}

void step_settings_watch(void) {
    cfg_watch("background-30", on_away, NULL);
    on_away(NULL, NULL, cfg_str("background-30"));
    cfg_watch("game-speed", on_speed, NULL);
    cfg_watch("frame-rate-cap", on_cap, NULL);
    on_speed(NULL, "game-speed", NULL);
    on_cap(NULL, "frame-rate-cap", NULL);
}
