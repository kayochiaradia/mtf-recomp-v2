// Steps without a picture.
// doc: docs/dev/reference/frame-pipeline.md#steps-without-a-picture
//
// The game steps 60 times a second whatever the PC draws: its physics, timers and animations count steps (run r5,
// frame-pipeline.md#runs-of-steps-without-a-picture). Each step's picture is decided here, at the point of the game's
// frame function where the step before's submit jobs were waited for and this step's are not started
// (recomp/versions.py DRAW_SKIP_SITES): a step without a picture still records and submits everything (the light replay
// leaves out what the next picture draws again, vk_light.c) and ends its frame as any other (the frame index, the
// transient pools' swap, the deferred queue, the window-index flip); it passes by only the game's present and the
// acquire of the next window texture.
//
// One picture every `interval` steps: the frame-rate cap's (60: 1, 30: 2; step_settings.c) with game-speed = per-frame,
// where the game's own limiter keeps pacing the steps (the console's way: slow motion when the PC falls behind); with
// realtime, the runtime's limiter (step_limiter.c: the step clock and the policy) replaces that limiter and moves the
// interval from 1 to 4 as the steps' cost asks, never below the cap's. The steps outside the match have a policy of
// their own at 60: what a menu, a cut-scene or a load costs says nothing of the match, and a policy left at the match's
// rate above 60 never saw them (review of 2026-12-20, finding 1).
//
// A cap above 60 (packet G, frame-pipeline.md#step-rate) is the match's steps a second (step_rate.c): a picture every
// step, each worth 60/N of the game's; menus, movies and the rest stay at 60. With per-frame the game's limiter paces N
// steps a second (slow motion when the PC falls behind, as at 60); with realtime the policy first lowers the rate (the
// menu's lower rates, then 60) before it leaves pictures out.
#include "draw_skip.h"

#include "base/draw_skip_diag.h"
#include "base/log.h"
#include "base/step_limiter.h"
#include "base/step_rate.h"
#include "base/step_settings.h"

int rt_draw_skip;
static uint64_t g_steps, g_skipped, g_unpictured;   // g_unpictured: presents in a step without a picture
static int g_since;                // steps without a picture since the last with one (the game's main thread)
static int g_before;               // atomic: the same, before the current step (its present's pacing)
static int g_ended;                // atomic: a present ended the current step's "no picture" (the next decision's)
static int g_presents;             // atomic: presents since the current step's decision

// The match's rate: the cap's with per-frame, the policy's (at most the cap's) with realtime; 60 at a cap of 60 or 30.
static int match_rate(void) {
    int cap = step_settings_cap(), rate = cap > 60 ? cap : 60;
    if (step_settings_realtime()) {
        int p = step_limiter_rate();
        if (p < rate) rate = p;
    }
    return rate;
}

// doc: docs/dev/reference/frame-pipeline.md#steps-without-a-picture
void draw_skip_point(void) {
    uint64_t s = __atomic_add_fetch(&g_steps, 1, __ATOMIC_RELEASE);
    step_rate_set(match_rate());
    step_rate_step();
    int floor = step_settings_floor(step_settings_cap());
    int interval = !step_settings_realtime() ? floor : step_limiter_interval(step_rate_in_match());
    if (interval < floor) interval = floor;
    // A step before whose "no picture" a present ended did show one: the count starts again from it.
    if (__atomic_exchange_n(&g_ended, 0, __ATOMIC_ACQ_REL)) g_since = 0;
    __atomic_store_n(&g_presents, 0, __ATOMIC_RELEASE);
    int forced = draw_skip_diag_step(s);
    int pictured = forced >= 0 ? !forced : g_since + 1 >= interval;
    __atomic_store_n(&g_before, g_since, __ATOMIC_RELEASE);
    g_since = pictured ? 0 : g_since + 1;
    if (!pictured) __atomic_add_fetch(&g_skipped, 1, __ATOMIC_RELAXED);
    __atomic_store_n(&rt_draw_skip, !pictured, __ATOMIC_RELEASE);
    draw_skip_diag_decided(s, pictured, interval, step_limiter_debt(), step_limiter_busy());
}

// doc: docs/dev/reference/frame-pipeline.md#the-scope-of-no-picture
int draw_skip_presented(int interval) {
    uint64_t s = __atomic_load_n(&g_steps, __ATOMIC_ACQUIRE);
    // A present the step's bypass does not cover (the stage load's own loop presents about 47 pictures inside one
    // step, never passing the decision) ends the step's "no picture": what is submitted after it is replayed whole, so
    // the loop's next pictures are drawn. Only the first of them can miss draws the light replay left out before it.
    if (__atomic_exchange_n(&rt_draw_skip, 0, __ATOMIC_ACQ_REL)) {
        // the step shows a picture after all: not one without, and the next decision counts from it
        __atomic_store_n(&g_ended, 1, __ATOMIC_RELEASE);
        __atomic_sub_fetch(&g_skipped, 1, __ATOMIC_RELAXED);
        if (__atomic_add_fetch(&g_unpictured, 1, __ATOMIC_RELAXED) <= 8)
            rt_log("draw-skip: step %llu presented a picture although it shows none (a present the step's bypass does "
                   "not cover): the rest of the step is replayed whole", (unsigned long long)s);
    }
    // the step's second present on (the stage load's loop) follows a picture, not steps without one
    if (__atomic_add_fetch(&g_presents, 1, __ATOMIC_ACQ_REL) > 1) __atomic_store_n(&g_before, 0, __ATOMIC_RELEASE);
    draw_skip_diag_cost(s);
    return draw_skip_diag_interval(interval, s);
}

uint64_t draw_skip_step(void) { return __atomic_load_n(&g_steps, __ATOMIC_ACQUIRE); }
int draw_skip_now(void) { return __atomic_load_n(&rt_draw_skip, __ATOMIC_ACQUIRE); }
int draw_skip_unpictured_before(void) { return __atomic_load_n(&g_before, __ATOMIC_ACQUIRE); }

void draw_skip_finish(void) {
    draw_skip_diag_finish();
    step_rate_finish();
    uint64_t lost, restarts, ups, downs, stalls;
    step_limiter_totals(&lost, &restarts, &ups, &downs, &stalls);
    rt_log("steps: %llu, %llu without a picture, %llu ended by a present; step clock: %.1f ms of game time given up past "
           "its debt, %llu restarts after a pause; pictures every 1-4 steps: %llu ups, %llu downs, %llu stalls not "
           "counted", (unsigned long long)g_steps, (unsigned long long)g_skipped, (unsigned long long)g_unpictured,
           lost / 1e6, (unsigned long long)restarts, (unsigned long long)ups, (unsigned long long)downs,
           (unsigned long long)stalls);
}
