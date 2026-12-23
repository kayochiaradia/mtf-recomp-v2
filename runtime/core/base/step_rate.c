// The step rate: steps a second in a match and the game time each one is worth.
// doc: docs/dev/reference/frame-pipeline.md#step-rate
//
// What the game does (read in its code): its match advances each step by its game-speed float,
// speed byte / 64 of a 1/60 s step (the byte is 64, lower in its own slow motion). The ball turns the float into
// whole 64ths and sub-steps past 64 (NRO+0x1081B40: at most to the next 64th boundary a pass, phase kept in its +0x40);
// the players turn it into whole 64ths too (NRO+0x1063078). What we do: at N steps a second each step is worth 60/N of
// a game step, so the runtime multiplies the stored float by that (recomp/versions.py STEP_SCALE_SITES) and the game's
// own slow motion composes with it. When 3840/N 64ths is not whole (90: 42.67) the steps take its two neighbours in
// turn so that a second sums to exactly 3840, as the game truncates to whole 64ths and a constant 42 would run the
// match 1.6 % slow.
//
// Only the match runs at N (packet G, frame-pipeline.md#the-match-signal): a step is in the match when the game stored
// its game-speed float since the step before's decision (the match step stores it once a step, NRO+0x1018B20); every
// other step (menus, title, movies, loads, results, and whatever of the match does not run its simulation) is the
// game's own 1/60 s step, as Longshot keeps its title and movies at 60. What still counts steps inside the match is
// gated on rt_step_tick: the game steps that begin in the current step (its game time [acc, acc + worth) in 64ths holds
// a multiple of 64), 1 in every step at 60, 0 or 1 above it (recomp/versions.py STEP_TICK_SITES, STEP_TICK_BYPASSES).
#include "step_rate.h"

#include <string.h>

#include "base/log.h"

int rt_step_tick = 1;                      // atomic: the game steps the current step begins
static int g_target = STEP_RATE_NOMINAL;   // atomic: the rate a match runs at
static int g_rate = STEP_RATE_NOMINAL;     // atomic: the current step's rate
static int g_worth = 64;                   // atomic: the current step's worth in 64ths
static int g_stores;                       // atomic: game-speed stores since the last decision
static int g_focus = 1;                    // atomic: the application in focus (step_rate_focus)
static int g_match;                        // atomic: the current step is in the match
static uint32_t g_k;                       // the main thread: the step's index in the second under way at g_rate
// the main thread: game time at the step's start, mod 64 (64ths); kept across a change of rate, so game time goes on
// without a jump (a second sums to exactly 3840 from the change on: g_k starts again there)
static uint32_t g_acc;
static uint32_t g_step_lag;   // the main thread: the current step's own 64 - worth
static int64_t g_lag;         // atomic: 64ths of a game step the steps before the current one were worth less than 64
static uint64_t g_steps_at[2], g_switches;   // steps at 60 and above it, rate switches (the run's log)

// doc: docs/dev/reference/frame-pipeline.md#step-rate
int step_rate_advance(int rate, uint32_t k) {
    if (rate <= 0) return 64;
    uint64_t r = (uint64_t)rate, i = k % r;
    return (int)((i + 1) * STEP_RATE_UNITS / r - i * STEP_RATE_UNITS / r);
}

// doc: docs/dev/reference/frame-pipeline.md#step-rate
int step_rate_ticks(uint32_t acc, int worth) {
    if (worth <= 0) return 0;
    return (int)((acc + (uint32_t)worth + 63) / 64 - (acc + 63) / 64);
}

int step_rate_set(int rate) {
    // below 60 a step would begin two game steps, which a step counter's #1 or #0 cannot count (rt_step_tick 2)
    if (rate < STEP_RATE_NOMINAL || rate > STEP_RATE_UNITS) return 0;
    __atomic_store_n(&g_target, rate, __ATOMIC_RELEASE);
    return 1;
}

// doc: docs/dev/reference/frame-pipeline.md#the-match-signal
void step_rate_step(void) {
    // Out of focus the game still runs its match step (it stores the float behind the settings menu, run vb2) but its
    // match stands still: 60, as its own pause.
    int match = __atomic_exchange_n(&g_stores, 0, __ATOMIC_ACQ_REL) > 0 && __atomic_load_n(&g_focus, __ATOMIC_ACQUIRE);
    int rate = match ? __atomic_load_n(&g_target, __ATOMIC_ACQUIRE) : STEP_RATE_NOMINAL;
    int was = __atomic_load_n(&g_rate, __ATOMIC_RELAXED);
    if (rate != was) {   // a new rate starts its own second; the running sum g_acc goes on
        if (++g_switches <= 16 || !(g_switches & 1023))
            rt_log("step-rate: %d steps a second (%s; switch %llu)", rate,
                   match ? "the match runs its simulation" : "outside the match's simulation",
                   (unsigned long long)g_switches);
        g_k = 0;
        __atomic_store_n(&g_rate, rate, __ATOMIC_RELEASE);
    }
    int worth = step_rate_advance(rate, g_k);
    g_k = (g_k + 1) % (uint32_t)rate;
    __atomic_store_n(&rt_step_tick, step_rate_ticks(g_acc, worth), __ATOMIC_RELEASE);
    g_acc = (g_acc + (uint32_t)worth) & 63;
    __atomic_add_fetch(&g_lag, g_step_lag, __ATOMIC_RELEASE);
    g_step_lag = (uint32_t)(64 - worth);
    __atomic_store_n(&g_worth, worth, __ATOMIC_RELEASE);
    __atomic_store_n(&g_match, match, __ATOMIC_RELEASE);
    g_steps_at[rate != STEP_RATE_NOMINAL]++;
}

void step_rate_focus(int in_focus) { __atomic_store_n(&g_focus, in_focus != 0, __ATOMIC_RELEASE); }

int step_rate_now(void) { return __atomic_load_n(&g_rate, __ATOMIC_ACQUIRE); }
int step_rate_worth(void) { return __atomic_load_n(&g_worth, __ATOMIC_ACQUIRE); }
int step_rate_in_match(void) { return __atomic_load_n(&g_match, __ATOMIC_ACQUIRE); }
int step_rate_tick(void) { return __atomic_load_n(&rt_step_tick, __ATOMIC_ACQUIRE); }

// Rounded to the nearest ns: at 60 the 16666667 of the 60 Hz pacing (NVN_PERIOD_NS) as before, not 16666666.
uint64_t step_rate_period_ns(void) {
    uint64_t r = (uint64_t)step_rate_now();
    return (1000000000ull + r / 2) / r;
}

// doc: docs/dev/reference/frame-pipeline.md#step-rate
uint32_t step_rate_scale_bits(uint32_t bits) {
    __atomic_add_fetch(&g_stores, 1, __ATOMIC_RELEASE);   // the match signal: its simulation ran in this step
    return step_rate_seconds_bits(bits);
}

// doc: docs/dev/reference/frame-pipeline.md#step-counters
uint32_t step_rate_seconds_bits(uint32_t bits) {
    int worth = __atomic_load_n(&g_worth, __ATOMIC_ACQUIRE);
    if (worth == 64) return bits;   // the game's own value, bit for bit
    float f;
    memcpy(&f, &bits, 4);
    f *= (float)worth / 64.0f;      // worth / 64 is exact in a float; byte/64 x worth/64 is a whole 4096th
    memcpy(&bits, &f, 4);
    return bits;
}

// doc: docs/dev/reference/frame-pipeline.md#step-counters
uint32_t step_rate_frame_bits(uint32_t bits) {
    int64_t lag = __atomic_load_n(&g_lag, __ATOMIC_ACQUIRE);
    if (!lag) return bits;   // no step above 60 yet: the game's own value
    float f;
    memcpy(&f, &bits, 4);
    f = (float)((double)f - (double)lag / 64.0);
    memcpy(&bits, &f, 4);
    return bits;
}

void step_rate_finish(void) {
    if (g_steps_at[1] || g_switches)
        rt_log("step-rate: %llu steps at 60 a second, %llu above it (the match), %llu switches",
               (unsigned long long)g_steps_at[0], (unsigned long long)g_steps_at[1], (unsigned long long)g_switches);
}
