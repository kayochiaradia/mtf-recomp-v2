// Steps without a picture.
// doc: docs/dev/reference/frame-pipeline.md#steps-without-a-picture
//
// The game steps 60 times a second whatever the PC draws: its physics, timers and animations count steps (plano-31
// sec. 1-2). Each step's picture is decided here, at the point of the game's frame function where the step before's
// submit jobs were waited for and this step's are not started (recomp/versions.py DRAW_SKIP_SITES): a step without a
// picture still records and submits everything (the light replay leaves out what the next picture draws again,
// vk_light.c) and ends its frame as any other (the frame index, the transient pools' swap, the deferred queue, the
// window-index flip); it passes by only the game's present and the acquire of the next window texture.
//
// One picture every `interval` steps: the frame-rate cap's (60: 1, 30: 2) with game-speed = per-frame, where the
// game's own limiter keeps pacing the steps (the console's way: slow motion when the PC falls behind); with realtime,
// the runtime's step clock (step_pace.c) replaces that limiter and the policy (step_policy.c) moves the interval from 1
// to 4 as the steps' cost asks, never below the cap's.
//
// A cap above 60 (plano-31 packet G) is the match's steps a second (step_rate.c): a picture every step, each worth
// 60/N of the game's; menus, movies and the rest stay at 60. With per-frame the game's limiter paces N steps a second
// (slow motion when the PC falls behind, as at 60); with realtime the policy first lowers the rate (the menu's lower
// rates, then 60) before it leaves pictures out.
#include "draw_skip.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "base/cfg_hooks.h"
#include "base/cfg_table.h"
#include "base/draw_skip_diag.h"
#include "base/log.h"
#include "base/step_pace.h"
#include "base/step_policy.h"
#include "base/step_rate.h"
#include "kernel/kernel.h"
#include "platform/platform.h"

int rt_draw_skip;
static uint64_t g_steps, g_skipped, g_unpictured;   // g_unpictured: presents in a step without a picture
static int g_since;                // steps without a picture since the last with one (the game's main thread)
static int g_before;               // atomic: the same, before the current step (its present's pacing)
static int g_interval = 1;         // atomic: one picture every g_interval steps (read at the step's point)
static int g_policy_rate = 60;     // atomic: the policy's rate for the match (realtime)
// The settings (any thread writes, the limiter reads): -1 before draw_skip_settings (self-tests read the run's value).
static int g_realtime = -1, g_cap = -1;
// The step clock and the policy: the limiter's thread only (one call a step).
static StepPace g_pace;
static StepPolicy g_policy;
static int g_policy_cap, g_clock_on;
static uint64_t g_released;        // when the last step was let go (0: the clock is off)
static uint64_t g_busy;            // the last step's busy time as the policy saw it (the diagnostic's step log)
static uint64_t g_display_wait;    // atomic: ns the game waited for the display since the last step's limiter
static uint64_t g_lost, g_restarts, g_ups, g_downs, g_stalls;   // earlier turns of realtime (the run's totals)

static const char *table_default(const char *key) {
    for (int i = 0; i < CFG_TABLE.noptions; i++)
        if (!strcmp(CFG_TABLE.options[i].key, key)) return CFG_TABLE.options[i].def;
    return "";
}

// game-speed: realtime or per-frame; another word warns and is read as the table's default.
static int parse_speed(const char *v) {
    if (v && !strcmp(v, "realtime")) return 1;
    if (v && !strcmp(v, "per-frame")) return 0;
    const char *def = table_default("game-speed");
    rt_say("game-speed \"%s\" is not realtime or per-frame: %s (the default) is used", v ? v : "", def);
    return !strcmp(def, "realtime");
}

// frame-rate-cap's row in the table: its choices are the caps the game takes (one table, cfg_table.toml).
static const CfgRow *cap_row(void) {
    for (int i = 0; i < CFG_TABLE.noptions; i++)
        if (!strcmp(CFG_TABLE.options[i].key, "frame-rate-cap") && CFG_TABLE.options[i].row >= 0)
            return &CFG_TABLE.rows[CFG_TABLE.options[i].row];
    return NULL;
}

// The caps above 60 (the menu's rates for the match, step_policy_cap's ladder), at most n.
static int cap_rates(int *out, int n) {
    const CfgRow *r = cap_row();
    int k = 0;
    for (int i = 0; r && i < r->nchoices && k < n; i++)
        if (atoi(r->choices[i].value) > 60) out[k++] = atoi(r->choices[i].value);
    return k;
}

// frame-rate-cap: pictures a second, one of the row's choices (30, 60, and the rates above 60 the match runs at);
// another number warns and is read as the default.
static int parse_cap(const char *v) {
    const CfgRow *r = cap_row();
    for (int i = 0; v && r && i < r->nchoices; i++)
        if (!strcmp(v, r->choices[i].value)) return atoi(v);
    const char *def = table_default("frame-rate-cap");
    rt_say("frame-rate-cap \"%s\" is not one of the menu's: %s (the default) is used", v ? v : "", def);
    return atoi(def) > 0 ? atoi(def) : 60;
}

// The cap's interval at 60: 2 at 30, else 1.
static int floor_of(int cap) { return cap <= 30 ? 2 : 1; }

static int realtime(void) {
    int r = __atomic_load_n(&g_realtime, __ATOMIC_RELAXED);
    if (r < 0) __atomic_store_n(&g_realtime, r = parse_speed(cfg_str("game-speed")), __ATOMIC_RELAXED);
    return r;
}

static int cap_value(void) {
    int c = __atomic_load_n(&g_cap, __ATOMIC_RELAXED);
    if (c < 0) {
        char v[24];
        snprintf(v, sizeof v, "%lld", cfg_int("frame-rate-cap"));
        __atomic_store_n(&g_cap, c = parse_cap(v), __ATOMIC_RELAXED);
    }
    return c;
}

static int cap_floor(void) { return floor_of(cap_value()); }

// The match's rate: the cap's with per-frame, the policy's (at most the cap's) with realtime; 60 at a cap of 60 or 30.
static int match_rate(void) {
    int cap = cap_value(), rate = cap > 60 ? cap : 60;
    if (realtime()) {
        int p = __atomic_load_n(&g_policy_rate, __ATOMIC_ACQUIRE);
        if (p < rate) rate = p;
    }
    return rate;
}

static void on_speed(void *ctx, const char *key, const char *value) {
    (void)ctx, (void)key;
    int r = parse_speed(value);
    if (__atomic_exchange_n(&g_realtime, r, __ATOMIC_RELAXED) == r) return;
    rt_log("game-speed %s: %s", r ? "realtime" : "per-frame",
           r ? "the runtime's step clock paces the game and the match's rate, then pictures, are given up when the PC "
               "falls behind"
             : "the game's own limiter paces it: every picture is drawn (slow motion when the PC falls behind)");
}

static void on_cap(void *ctx, const char *key, const char *value) {
    (void)ctx, (void)key;
    int c = parse_cap(value);
    if (__atomic_exchange_n(&g_cap, c, __ATOMIC_RELAXED) == c) return;
    if (c > 60)
        rt_log("frame-rate-cap %d: the match at %d steps a second, each step worth 60/%d of the game's, a picture every "
               "step; elsewhere 60", c, c, c);
    else
        rt_log("frame-rate-cap %d: one picture every %d step%s at most", c, floor_of(c), floor_of(c) > 1 ? "s" : "");
}

void draw_skip_settings(void) {
    cfg_watch("game-speed", on_speed, NULL);
    cfg_watch("frame-rate-cap", on_cap, NULL);
    on_speed(NULL, "game-speed", cfg_str("game-speed"));
    char v[24];
    snprintf(v, sizeof v, "%lld", cfg_int("frame-rate-cap"));
    on_cap(NULL, "frame-rate-cap", v);
}

// doc: docs/dev/reference/frame-pipeline.md#steps-without-a-picture
void draw_skip_point(void) {
    uint64_t s = __atomic_add_fetch(&g_steps, 1, __ATOMIC_RELEASE);
    step_rate_set(match_rate());
    step_rate_step();
    int floor = cap_floor();
    int interval = realtime() ? __atomic_load_n(&g_interval, __ATOMIC_ACQUIRE) : floor;
    if (interval < floor) interval = floor;
    int forced = draw_skip_diag_step(s);
    int pictured = forced >= 0 ? !forced : g_since + 1 >= interval;
    __atomic_store_n(&g_before, g_since, __ATOMIC_RELEASE);
    g_since = pictured ? 0 : g_since + 1;
    if (!pictured) __atomic_add_fetch(&g_skipped, 1, __ATOMIC_RELAXED);
    __atomic_store_n(&rt_draw_skip, !pictured, __ATOMIC_RELEASE);
    draw_skip_diag_decided(s, pictured, interval, g_pace.debt, g_busy);
}

// doc: docs/dev/reference/frame-pipeline.md#the-scope-of-no-picture
int draw_skip_presented(int interval) {
    uint64_t s = __atomic_load_n(&g_steps, __ATOMIC_ACQUIRE);
    // A present the step's bypass does not cover (the stage load's own loop presents about 47 pictures inside one
    // step, never passing the decision) ends the step's "no picture": what is submitted after it is replayed whole, so
    // the loop's next pictures are drawn. Only the first of them can miss draws the light replay left out before it.
    if (__atomic_exchange_n(&rt_draw_skip, 0, __ATOMIC_ACQ_REL) &&
        __atomic_add_fetch(&g_unpictured, 1, __ATOMIC_RELAXED) <= 8)
        rt_log("draw-skip: step %llu presented a picture although it shows none (a present the step's bypass does "
               "not cover): the rest of the step is replayed whole", (unsigned long long)s);
    draw_skip_diag_cost(s);
    return draw_skip_diag_interval(interval, s);
}

void draw_skip_pad_read(void *state, int style, uint32_t pad) {
    draw_skip_diag_pad(state, style, pad, __atomic_load_n(&g_steps, __ATOMIC_ACQUIRE));
}

// doc: docs/dev/reference/frame-pipeline.md#step-clock
int frame_limiter_step(void *rate_int) {
    uint64_t now = plat_now_ns();
    uint64_t shown = __atomic_exchange_n(&g_display_wait, 0, __ATOMIC_RELAXED);
    int rate = step_rate_now();
    // The game's limiter reads its steps a second from this int (60 in the file, read in NRO+0x1261AB8): the step's
    // rate, so per-frame paces a match at N with the game's own rule (doc: frame-pipeline.md#pacing-above-60).
    if (rate_int && *(volatile int32_t *)rate_int != rate) *(volatile int32_t *)rate_int = rate;
    if (!realtime()) {
        g_clock_on = 0;
        return 0;
    }
    step_pace_rate(&g_pace, rate);
    int cap = cap_value(), rates[16], n = cap_rates(rates, 16);
    if (!g_clock_on) {   // on from here: a clock and a policy of its own, the game's limiter left as it is
        g_lost += g_pace.lost, g_restarts += g_pace.restarts;
        g_ups += g_policy.ups, g_downs += g_policy.downs, g_stalls += g_policy.stalls;
        memset(&g_pace, 0, sizeof g_pace);
        step_policy_reset(&g_policy, floor_of(cap));
        step_policy_cap(&g_policy, cap, rates, n);
        g_policy_cap = cap, g_released = 0, g_clock_on = 1;
    } else if (cap != g_policy_cap) {
        step_policy_cap(&g_policy, cap, rates, n);
        g_policy_cap = cap;
    }
    __atomic_store_n(&g_interval, g_policy.iv, __ATOMIC_RELEASE);
    __atomic_store_n(&g_policy_rate, g_policy.rate, __ATOMIC_RELEASE);
    uint64_t until = step_pace_next(&g_pace, now);
    if (until > now) {
        kern_core_leave();   // the game's own limiter sleeps in SleepThread, giving its core up
        plat_sleep_until(until);
        kern_core_enter();
    }
    uint64_t end = until > now ? until : now;
    // A step whose start is known (not the clock's first, nor a pause's), at the policy's rate: the steps at 60 outside
    // the match say nothing of what the match at a higher rate costs.
    if (g_released && !g_pace.started && rate == g_policy.rate) {
        int pictured = !__atomic_load_n(&rt_draw_skip, __ATOMIC_ACQUIRE);
        // busy: the step's work, the game's wait for the display left out. Counted in, a picture every 2 steps measured
        // 24.6 ms a step with a picture and 3.9 without (20 ms of it the wait for the picture's own slot), so the policy
        // never came back to 60 on a PC that holds it (plano-31 run g0).
        g_busy = now - g_released > shown ? now - g_released - shown : 0;
        int was = g_policy.level;
        step_policy_step(&g_policy, g_busy, end - g_released, pictured, g_pace.debt);
        __atomic_store_n(&g_interval, g_policy.iv, __ATOMIC_RELEASE);
        __atomic_store_n(&g_policy_rate, g_policy.rate, __ATOMIC_RELEASE);
        if (g_policy.level != was && g_policy.levels > STEP_POLICY_MAX)   // a ladder above 60: its moves in the log
            rt_log("game-speed realtime: the match at %d steps a second, a picture every %d step%s (%s)", g_policy.rate,
                   g_policy.iv, g_policy.iv > 1 ? "s" : "", g_policy.level > was ? "the PC fell behind" : "it fits again");
    }
    g_released = end;
    return 1;
}

void draw_skip_display_wait(uint64_t ns) { __atomic_add_fetch(&g_display_wait, ns, __ATOMIC_RELAXED); }

uint64_t draw_skip_step(void) { return __atomic_load_n(&g_steps, __ATOMIC_ACQUIRE); }
int draw_skip_unpictured_before(void) { return __atomic_load_n(&g_before, __ATOMIC_ACQUIRE); }

void draw_skip_counts(uint64_t *n, uint64_t *skips) {
    *n = __atomic_load_n(&g_steps, __ATOMIC_RELAXED);
    *skips = __atomic_load_n(&g_skipped, __ATOMIC_RELAXED);
}

void draw_skip_finish(void) {
    draw_skip_diag_finish();
    step_rate_finish();
    rt_log("steps: %llu, %llu without a picture, %llu ended by a present; step clock: %.1f ms of game time given up past "
           "its debt, %llu restarts after a pause; pictures every 1-4 steps: %llu ups, %llu downs, %llu stalls not "
           "counted", (unsigned long long)g_steps, (unsigned long long)g_skipped, (unsigned long long)g_unpictured,
           (g_lost + g_pace.lost) / 1e6, (unsigned long long)(g_restarts + g_pace.restarts),
           (unsigned long long)(g_ups + g_policy.ups), (unsigned long long)(g_downs + g_policy.downs),
           (unsigned long long)(g_stalls + g_policy.stalls));
}
