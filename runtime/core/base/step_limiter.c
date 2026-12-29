// The runtime's limiter for game-speed = realtime.
// doc: docs/dev/reference/frame-pipeline.md#step-clock
//
// The game's frame limiter (NRO+0x1261AB8, recomp/versions.py FRAME_LIMITERS) calls frame_limiter_step at its entry:
// with realtime the runtime's step clock (step_pace.c) paces the step and the policies (step_policy.c) move the
// interval and the match's rate as the steps' cost asks; with per-frame the game's limiter runs as it is, except with a
// cap of 30, where the clock paces the steps without the policies (steady_next). The core,
// step_limiter_next, is pure (the caller gives the time and sleeps), so its transitions are self-tested
// (step-limiter, runtime/tests/test_step.c).
#include "step_limiter.h"

#include <string.h>

#include "base/draw_skip.h"
#include "base/frame_parts.h"
#include "base/log.h"
#include "base/step_rate.h"
#include "base/step_settings.h"
#include "kernel/kernel.h"
#include "platform/platform.h"

#define NS_60 16666667ull   // a step at 60

static void publish(StepLimiter *l) {
    l->interval = l->policy.iv, l->interval_outside = l->outside.iv, l->rate = l->policy.rate;
}

// per-frame with a picture every few steps (a cap of 30): the clock alone, no policy: every picture asked for is
// drawn. The game's limiter times each step from the one before and forgives under one period, so the step that waits
// for its picture's display slot pushed the next ones and the two clocks drifted through each other (gaps of 25 to
// 48 ms). One picture's steps may run back to back; past them the time is lost and the game slows, as per-frame says.
// doc: docs/dev/reference/frame-pipeline.md#per-frame-at-30
static uint64_t steady_next(StepLimiter *l, uint64_t now, const StepLimiterIn *in) {
    if (in->floor <= 1) {
        l->steady.anchor = 0;   // the game's own limiter; the clock starts again when it is next asked for
        return 0;
    }
    l->steady.debt_max = (uint64_t)in->floor * NS_60;
    step_pace_rate(&l->steady, in->rate);
    uint64_t until = step_pace_next(&l->steady, now);
    return until > now ? until : 0;
}

// doc: docs/dev/reference/frame-pipeline.md#policy
uint64_t step_limiter_next(StepLimiter *l, uint64_t now, const StepLimiterIn *in) {
    l->moved = 0;
    if (!in->realtime) {
        if (l->on)   // what the decision reads in realtime: where the policies start when it comes on again
            l->interval = l->interval_outside = 1, l->rate = STEP_LIMITER_NO_RATE;
        l->on = 0;
        return steady_next(l, now, in);
    }
    l->steady.anchor = 0;
    if (!l->on) {   // on from here: a clock and policies of its own, the game's limiter left as it is
        l->lost += l->pace.lost, l->restarts += l->pace.restarts;
        l->ups += l->policy.ups + l->outside.ups, l->downs += l->policy.downs + l->outside.downs;
        l->stalls += l->policy.stalls + l->outside.stalls;
        memset(&l->pace, 0, sizeof l->pace);
        step_policy_reset(&l->policy, in->floor);
        step_policy_cap(&l->policy, in->cap, in->rates, in->nrates);
        step_policy_reset(&l->outside, in->floor);
        l->cap = in->cap, l->released = 0, l->on = 1;
    } else if (in->cap != l->cap) {
        step_policy_cap(&l->policy, in->cap, in->rates, in->nrates);
        step_policy_floor(&l->outside, in->floor);
        l->cap = in->cap;
    }
    step_pace_rate(&l->pace, in->rate);   // after the reset, including realtime turned on above 60
    publish(l);
    uint64_t until = step_pace_next(&l->pace, now), end = until > now ? until : now;
    StepPolicy *fed = in->in_match ? &l->policy : &l->outside;
    if (l->released && !l->pace.started && (!in->in_match || in->rate == l->policy.rate)) {
        // busy: the step's work, the game's wait for the display left out. Counted in, a picture every 2 steps measured
        // 24.6 ms a step with a picture and 3.9 without (20 ms of it the wait for the picture's own slot), so the policy
        // never came back to 60 on a PC that holds it (frame-pipeline.md#policy).
        l->busy = now - l->released > in->shown ? now - l->released - in->shown : 0;
        int was = l->policy.level;
        step_policy_step(fed, l->busy, end - l->released, in->pictured);
        publish(l);
        if (l->policy.level != was && l->policy.levels > STEP_POLICY_MAX) l->moved = l->policy.level > was ? 1 : -1;
    }
    l->released = end;
    return until > now ? until : 0;
}

// ---- the hook: the game's main thread, once a step

static StepLimiter g_lim = STEP_LIMITER_INIT;
static uint64_t g_display_wait;   // atomic: ns the game waited for the display since the last step's limiter
// atomic: the decision's values (g_lim's, published for draw_skip_point and the match's rate)
static int g_interval = 1, g_interval_outside = 1, g_rate = STEP_LIMITER_NO_RATE;

// doc: docs/dev/reference/frame-pipeline.md#step-clock
int frame_limiter_step(void *rate_int) {
    uint64_t now = plat_now_ns();
    uint64_t shown = __atomic_exchange_n(&g_display_wait, 0, __ATOMIC_RELAXED);
    int rate = step_rate_now();
    // The game's limiter reads its steps a second from this int (60 in the file, read in NRO+0x1261AB8): the step's
    // rate, so per-frame paces a match at N with the game's own rule (doc: frame-pipeline.md#pacing-above-60).
    if (rate_int && *(volatile int32_t *)rate_int != rate) *(volatile int32_t *)rate_int = rate;
    StepLimiterIn in = {.realtime = step_settings_realtime(), .rate = rate, .shown = shown};
    in.cap = step_settings_cap(), in.floor = step_settings_floor(in.cap);
    if (in.realtime) {
        in.nrates = step_settings_rates(&in.rates);
        in.in_match = step_rate_in_match();
        in.pictured = !draw_skip_now();
    }
    uint64_t until = step_limiter_next(&g_lim, now, &in);
    __atomic_store_n(&g_interval, g_lim.interval, __ATOMIC_RELEASE);
    __atomic_store_n(&g_interval_outside, g_lim.interval_outside, __ATOMIC_RELEASE);
    __atomic_store_n(&g_rate, g_lim.rate, __ATOMIC_RELEASE);
    if (!in.realtime && in.floor <= 1) return 0;
    if (g_lim.moved)   // a ladder above 60: its moves in the log
        rt_log("game-speed realtime: the match at %d steps a second, a picture every %d step%s (%s)", g_lim.policy.rate,
               g_lim.policy.iv, g_lim.policy.iv > 1 ? "s" : "", g_lim.moved > 0 ? "the PC fell behind" : "it fits again");
    if (until > now) {
        kern_core_leave();   // the game's own limiter sleeps in SleepThread, giving its core up
        plat_sleep_until(until);
        frame_parts_wait_shared(FRAME_PACING, plat_now_ns() - now);
        kern_core_enter();
    }
    return 1;
}

int step_limiter_interval(int in_match) {
    return __atomic_load_n(in_match ? &g_interval : &g_interval_outside, __ATOMIC_ACQUIRE);
}
int step_limiter_rate(void) { return __atomic_load_n(&g_rate, __ATOMIC_ACQUIRE); }
uint64_t step_limiter_debt(void) { return g_lim.pace.debt; }
uint64_t step_limiter_busy(void) { return g_lim.busy; }
void step_limiter_display_wait(uint64_t ns) { __atomic_add_fetch(&g_display_wait, ns, __ATOMIC_RELAXED); }

void step_limiter_totals(uint64_t *lost, uint64_t *restarts, uint64_t *ups, uint64_t *downs, uint64_t *stalls) {
    *lost = g_lim.lost + g_lim.pace.lost + g_lim.steady.lost;
    *restarts = g_lim.restarts + g_lim.pace.restarts + g_lim.steady.restarts;
    *ups = g_lim.ups + g_lim.policy.ups + g_lim.outside.ups;
    *downs = g_lim.downs + g_lim.policy.downs + g_lim.outside.downs;
    *stalls = g_lim.stalls + g_lim.policy.stalls + g_lim.outside.stalls;
}
