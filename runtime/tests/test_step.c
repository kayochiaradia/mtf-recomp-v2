// Steps without a picture on a made-up clock (frame-pipeline.md#steps-without-a-picture):
//   step-clock         the runtime's 60 Hz step clock: due times, the debt and its bound, the time given up, a pause
//   step-clock-rate    a rate change while the clock is behind: the new grid from the late step, the debt not carried
//   step-policy        one picture every 1 to 4 steps: up when game time is lost, down when the cost fits again, a
//                      stall not counted, an up right after a down doubling the wait, the frame-rate cap's floor
//   step-policy-rules  the rules on made-up step times: back from 3 on kept game time with the display pacing the steps
//                      (only where 2 held before), one hitch not an up, a stall worth one period at the level's rate
//   step-after-skip    the present after steps without a picture: on time on the grid, late shown when ready
//   step-rate          the match at N steps a second: each step's worth, a second summing to 60 game steps, the
//                      game-speed float scaled (frame-pipeline.md#step-rate)
//   step-match         the rate in the match only (its game-speed float stored in the step before, the application
//                      in focus), 60 elsewhere; the game steps each step begins (rt_step_tick: 1 at 60, N/60 of them at N); the step clock and the
//                      display slots at the rate (frame-pipeline.md#the-match-signal, #step-counters, #pacing-above-60)
//   step-ladder        realtime above 60: the match's rate lowered first (the menu's lower rates, then 60), then the
//                      pictures every 2 to 4 steps, and back up; the cap changed live (frame-pipeline.md#policy)
//   step-high-caps     all menu rates through 240 fit the ladder, with a fallback to 120 and recovery
//   step-limiter       the limiter's transitions (step_limiter.c): per-frame feeds nothing, realtime on and off and
//                      on resets, the policy outside the match fed apart, busy without the display wait, a step at
//                      another rate not fed, the cap changed while on (frame-pipeline.md#step-clock)
//   step-default       per-frame, the console's way, over 100,000 steps of menus and matches: nothing waits or moves, every
//                      step one game step at the game's own speed
//   step-load          realtime at a cap of 120 through a load (pauses, a stall, long steps) outside the match: only
//                      the policy outside moves; the match after it starts at 120 with every picture
// doc: docs/dev/reference/frame-pipeline.md#how-to-test-steps-without-a-picture
#include <string.h>

#include "base/step_limiter.h"
#include "base/step_pace.h"
#include "base/step_policy.h"
#include "base/step_rate.h"
#include "base/step_settings.h"
#include "nvn/nvn_pace.h"
#include "selftest.h"

#define P 16666667ull   // one step at 60 (the clock's due times are exact; this is a rounded period)
#define MS 1000000ull

// ---- step-clock

static void t_clock(Cpu *c) {
    (void)c;
    StepPace p = {0};
    const uint64_t t0 = 1000 * MS;
    CHECK_EQ(step_pace_next(&p, t0), 0);   // the first step starts the clock
    CHECK_EQ(step_pace_next(&p, t0 + 5 * MS), t0 + 1000000000ull / 60);   // on time: wait for the due time
    CHECK_EQ(p.debt, 0);
    // due times are exact: step 600 is due 10 s after the start, not 600 rounded periods
    uint64_t at = 0;
    for (int i = 2; i <= 600; i++) at = step_pace_next(&p, t0 + (uint64_t)i * P - 3 * MS);
    CHECK_EQ(at, t0 + 10000000000ull);

    // every step 22 ms: the debt grows 5.3 ms a step up to 4 periods, then the rest is given up
    StepPace q = {0};
    uint64_t t = t0, max_debt = 0;
    step_pace_next(&q, t);
    for (int i = 0; i < 120; i++) {
        uint64_t until = step_pace_next(&q, t += 22 * MS);
        if (until > t) t = until;
        if (q.debt > max_debt) max_debt = q.debt;
    }
    CHECK(max_debt <= STEP_PACE_DEBT_MAX_NS && max_debt > STEP_PACE_DEBT_MAX_NS - 6 * MS);
    CHECK(!q.started);   // a step past the bound does not start the clock again (the policy still sees it)
    // 120 steps of game time and the time given up make the real time
    uint64_t real = t - t0, game = 120 * P;
    CHECK(q.lost > 0 && q.lost + game + q.debt + MS >= real && q.lost + game + q.debt <= real + MS);

    // a picture every 2nd step: 22 ms with one, 4 ms without; 13 ms on average fits: 60 steps a second, nothing lost
    StepPace r = {0};
    t = t0;
    step_pace_next(&r, t);
    for (int i = 0; i < 600; i++) {
        uint64_t until = step_pace_next(&r, t += i & 1 ? 4 * MS : 22 * MS);
        if (until > t) t = until;
        CHECK(r.debt < 6 * MS);
    }
    CHECK_EQ(r.lost, 0);
    CHECK(t - t0 >= 600 * P - MS && t - t0 <= 600 * P + 6 * MS);

    // a pause (a load, a held window) longer than 250 ms starts the clock again: no burst of steps to catch up
    uint64_t gap = t + 300 * MS;
    CHECK_EQ(step_pace_next(&r, gap), 0);
    CHECK_EQ(r.restarts, 1);
    CHECK_EQ(r.debt, 0);
    CHECK_EQ(step_pace_next(&r, gap + 2 * MS), gap + 1000000000ull / 60);
    // the sleep for that due time returned 1 ms early and the next step ended before it: its own due time, no restart
    uint64_t due2 = gap + 2000000000ull / 60;
    CHECK_EQ(step_pace_next(&r, gap + 1000000000ull / 60 - MS), due2);
    CHECK_EQ(r.restarts, 1);
}

// ---- step-clock-rate (frame-pipeline.md#step-clock)

static void t_clock_rate(Cpu *c) {
    (void)c;
    StepPace p = {0};
    uint64_t t = 1000 * MS;
    step_pace_next(&p, t);
    // three steps of 30 ms at 60: 13.3 ms later each, 40 ms behind
    for (int i = 0; i < 3; i++) CHECK_EQ(step_pace_next(&p, t += 30 * MS), 0);
    CHECK(p.debt > 39 * MS && p.debt < 41 * MS);
    uint64_t lost = p.lost;
    // the match at 120 from here: its grid starts where the late step was let go; the debt before the match's edge is
    // not carried across (no burst of steps at the new rate) and not counted as game time given up
    step_pace_rate(&p, 120);
    CHECK_EQ(step_pace_next(&p, t + MS), t + 1000000000ull / 120);
    CHECK_EQ(p.debt, 0);
    CHECK_EQ(p.lost, lost);
    t += 1000000000ull / 120;
    // behind at 120 (steps of 12 ms against 8.3): 3.7 ms more each, then back to 60 at the edge
    for (int i = 0; i < 4; i++) CHECK_EQ(step_pace_next(&p, t += 12 * MS), 0);
    CHECK(p.debt > 14 * MS && p.debt < 15 * MS);
    step_pace_rate(&p, 60);
    CHECK_EQ(step_pace_next(&p, t + 2 * MS), t + 1000000000ull / 60);
    CHECK_EQ(p.debt, 0);
    CHECK_EQ(p.lost, lost);
    CHECK_EQ(p.restarts, 0);
    // the same rate again changes nothing: the grid, and so a debt, kept
    t += 1000000000ull / 60;
    CHECK_EQ(step_pace_next(&p, t + 20 * MS), 0);
    uint64_t anchor = p.anchor, n = p.n, debt = p.debt;
    step_pace_rate(&p, 60);
    CHECK(p.anchor == anchor && p.n == n && p.debt == debt && debt > 3 * MS && debt < 4 * MS);   // 20 ms - 16.7
}

// ---- step-policy: the policy and the clock together, as frame_limiter_step drives them

typedef struct {
    StepPolicy pol;
    StepPace pace;
    uint64_t t, released;
    int since;   // steps without a picture since the last with one
} Sim;

static void sim_start(Sim *s, int floor) {
    *s = (Sim){0};
    step_policy_reset(&s->pol, floor);
    s->t = s->released = 1000 * MS;
    step_pace_next(&s->pace, s->t);
}

// n steps: a step with a picture costs pic, one without costs nopic (ns).
static void sim(Sim *s, int n, uint64_t pic, uint64_t nopic) {
    for (int i = 0; i < n; i++) {
        int pictured = s->since + 1 >= s->pol.iv;
        s->since = pictured ? 0 : s->since + 1;
        uint64_t now = s->t + (pictured ? pic : nopic);
        uint64_t until = step_pace_next(&s->pace, now), end = until > now ? until : now;
        // as frame_limiter_step: every step but one that started the clock, also one past the debt's bound
        if (!s->pace.started) step_policy_step(&s->pol, now - s->released, end - s->released, pictured);
        s->t = s->released = end;
    }
}

static void t_policy(Cpu *c) {
    (void)c;
    Sim s;
    // a PC that draws in 8 ms: every step has a picture, nothing moves
    sim_start(&s, 1);
    sim(&s, 600, 8 * MS, 2 * MS);
    CHECK_EQ(s.pol.iv, 1);
    CHECK_EQ(s.pol.ups, 0);

    // 22 ms a picture: one picture every 2 steps within 2 s, and there it stays (25 ms a cycle fits 33.3)
    sim_start(&s, 1);
    sim(&s, 120, 22 * MS, 3 * MS);
    CHECK_EQ(s.pol.iv, 2);
    CHECK_EQ(s.pol.ups, 1);
    // the cost falls to 8 ms at once: no step down while the 5 s after the up last, one when they are over
    sim(&s, 200, 8 * MS, 3 * MS);
    CHECK_EQ(s.pol.iv, 2);
    sim(&s, 300, 8 * MS, 3 * MS);
    CHECK_EQ(s.pol.iv, 1);
    CHECK_EQ(s.pol.downs, 1);

    // once the debt is made up, a picture every 2 steps keeps 60 steps a second: no game time lost
    sim_start(&s, 1);
    sim(&s, 240, 22 * MS, 3 * MS);
    uint64_t lost = s.pace.lost, t = s.t;
    sim(&s, 600, 22 * MS, 3 * MS);
    CHECK_EQ(s.pol.iv, 2);
    CHECK_EQ(s.pace.lost, lost);
    CHECK(s.t - t >= 600 * P - MS && s.t - t <= 600 * P + MS);

    // an isolated stall (a shader built: 200 ms) after steps that fit: nothing moves, no time owed afterwards
    sim_start(&s, 1);
    sim(&s, 300, 8 * MS, 2 * MS);
    sim(&s, 1, 200 * MS, 2 * MS);
    sim(&s, 300, 8 * MS, 2 * MS);
    CHECK_EQ(s.pol.iv, 1);
    CHECK_EQ(s.pol.stalls, 1);
    CHECK_EQ(s.pol.ups, 0);

    // 40 ms a picture: 2 steps are not enough (43 ms a cycle against 33.3), 3 are (46 against 50)
    sim_start(&s, 1);
    sim(&s, 600, 40 * MS, 3 * MS);
    CHECK_EQ(s.pol.iv, 3);
    // 70 ms a picture: 4, the most (Longshot's floor of 15 pictures a second)
    sim(&s, 1200, 70 * MS, 3 * MS);
    CHECK_EQ(s.pol.iv, STEP_POLICY_MAX);

    // a picture that costs more when every step has one (13 ms at 30 a second, 20 ms at 60): down, then up again within
    // 5 s, and the wait before the next try doubles
    sim_start(&s, 1);
    for (int i = 0; i < 3000; i++) sim(&s, 1, s.pol.iv == 1 ? 20 * MS : 13 * MS, 3 * MS);
    CHECK(s.pol.ups >= 2 && s.pol.downs >= 1);
    CHECK(s.pol.hold_s >= 10);
    uint64_t flips = s.pol.ups + s.pol.downs;
    CHECK(flips <= 8);   // 50 s: 5, 10, 20 s holds, not a flip every few seconds

    // the frame-rate cap at 30: one picture every 2 steps at least, however cheap
    sim_start(&s, 2);
    sim(&s, 900, 4 * MS, 2 * MS);
    CHECK_EQ(s.pol.iv, 2);
    // the cap back to 60 live: the interval may fall to 1 again
    step_policy_floor(&s.pol, 1);
    sim(&s, 900, 4 * MS, 2 * MS);
    CHECK_EQ(s.pol.iv, 1);
    // and to 30 again: at once
    step_policy_floor(&s.pol, 2);
    CHECK_EQ(s.pol.iv, 2);
}

// ---- step-policy-rules: the rules on made-up step times, the clock left out (frame-pipeline.md#policy)

typedef struct {
    StepPolicy pol;
    int since;
} Drive;

// n steps at the policy's interval: a step with a picture is busy pic, one without nopic; each took real ns (the
// display or the clock holding it; 0: its busy time).
static void drive(Drive *d, int n, uint64_t pic, uint64_t nopic, uint64_t real) {
    for (int i = 0; i < n; i++) {
        int pictured = d->since + 1 >= d->pol.iv;
        d->since = pictured ? 0 : d->since + 1;
        uint64_t busy = pictured ? pic : nopic;
        step_policy_step(&d->pol, busy, real ? real : busy, pictured);
    }
}

static void t_policy_rules(Cpu *c) {
    (void)c;
    Drive d = {0};
    // The display paces the steps: each takes its period and the clock's debt sits at 3 periods (frame-pipeline.md,
    // Known problems). At a picture every 3 steps whose cost fits 2 but without the median's 15 % to spare, the PC that
    // held 2 before comes back to it on the second's kept game time (review of 2026-12-20, finding 4; mkw-recomp's
    // trials below 30, 8d0df871); before, only a debt of 0 for a second did, which never came.
    step_policy_reset(&d.pol, 1);
    drive(&d, 360, 4 * MS, 2 * MS, P);               // 6 s at 60 pictures a second: held
    drive(&d, 600, 40 * MS, 3 * MS, 25 * MS);        // 40 ms a picture, the clock behind: up to 3
    CHECK_EQ(d.pol.iv, 3);
    drive(&d, 1800, 30 * MS, 3 * MS, P);             // 30 s paced by the display: 33 ms a cycle of 2
    CHECK_EQ(d.pol.iv, 2);
    // a PC that never held 2 (40 ms a picture from the start) is not tried there on kept time alone
    step_policy_reset(&d.pol, 1);
    d.since = 0;
    drive(&d, 600, 40 * MS, 3 * MS, 25 * MS);
    CHECK_EQ(d.pol.iv, 3);
    drive(&d, 1800, 30 * MS, 3 * MS, P);
    CHECK_EQ(d.pol.iv, 3);

    // One hitch under the stall bound (a 100 ms step) among steps of 17 ms the clock catches up (every 4th 15 ms):
    // the median is past the period, yet the second keeps its game time; the hitch alone must not move it, two in a
    // second do (mkw-recomp 8ca3cf09: one step's part of the owed share capped).
    step_policy_reset(&d.pol, 1);
    d.since = 0;
    for (int i = 0; i < 30; i++) drive(&d, 3, 17 * MS, 0, 0), drive(&d, 1, 15 * MS, 0, 0);
    drive(&d, 1, 100 * MS, 0, 0);
    for (int i = 0; i < 2; i++) drive(&d, 3, 17 * MS, 0, 0), drive(&d, 1, 15 * MS, 0, 0);
    CHECK_EQ(d.pol.iv, 1);
    CHECK_EQ(d.pol.ups, 0);
    drive(&d, 1, 100 * MS, 0, 0);
    drive(&d, 1, 100 * MS, 0, 0);
    CHECK_EQ(d.pol.iv, 2);

    // At 30, a burst of eight expensive pictures can exhaust the loss budget and fail the short
    // median. Hold 30 if most real pairs still fit. Sustained overload must still allow 20.
    step_policy_reset(&d.pol, 2);
    d.since = 0;
    drive(&d, 180, 8 * MS, 3 * MS, P);
    drive(&d, 16, 32 * MS, 8 * MS, 20 * MS);
    CHECK_EQ(d.pol.iv, 2);
    CHECK_EQ(d.pol.ups, 0);
    drive(&d, 120, 32 * MS, 8 * MS, 20 * MS);
    CHECK_EQ(d.pol.iv, 3);
    CHECK_EQ(d.pol.ups, 1);

    // A stall at 120 stands for one period of 120, not of 60: the second's sum keeps the game time it had
    static const int rates[] = {120};
    step_policy_reset(&d.pol, 1);
    step_policy_cap(&d.pol, 120, rates, 1);
    d.since = 0;
    drive(&d, 120, 4 * MS, 0, 1000000000ull / 120);
    uint64_t sum = d.pol.real_sum;
    drive(&d, 1, 200 * MS, 0, 200 * MS);
    CHECK_EQ(d.pol.real_sum, sum);
}

// ---- step-after-skip

static void t_after_skip(Cpu *c) {
    (void)c;
    const uint64_t target = 5 * MS, t0 = 1000 * MS;
    NvnPace p = {0};
    CHECK_EQ(nvn_pace_after_skip(&p, t0, 2, target), t0 + target);           // the first present
    CHECK_EQ(nvn_pace_after_skip(&p, t0 + 20 * MS, 2, target), t0 + target + 2 * P);   // on time: the grid
    uint64_t phase = p.phase;
    // late by 3 ms: shown when ready (a target after now), not held to the slot after
    CHECK_EQ(nvn_pace_after_skip(&p, phase + 2 * P + 3 * MS, 2, target), phase + 2 * P + 3 * MS + target);
    CHECK_EQ(p.late, 1);
    phase = p.phase;
    CHECK_EQ(nvn_pace_after_skip(&p, phase + 3 * P + MS, 2, target), phase + 3 * P + MS + target);
    CHECK_EQ(p.phase_restarts, 1);
    CHECK_EQ(nvn_pace_after_skip(&p, phase + 4 * P, 0, target), phase + 4 * P);   // interval 0: at once
}

// ---- step-rate (frame-pipeline.md#step-rate)

static float scaled(float v) {
    uint32_t bits, out;
    float f;
    memcpy(&bits, &v, 4);
    out = step_rate_scale_bits(bits);
    memcpy(&f, &out, 4);
    return f;
}

static void t_rate(Cpu *c) {
    (void)c;
    // a second of steps is worth exactly 3840 64ths (60 game steps) at every rate, each step one of 3840/N's two
    // neighbours, and the next second starts over
    static const int rates[] = {30, 45, 60, 72, 80, 90, 96, 100, 120, 144, 160, 165, 180, 192, 240};
    for (size_t r = 0; r < sizeof rates / sizeof rates[0]; r++) {
        int n = rates[r], sum = 0, lo = STEP_RATE_UNITS / n, hi = (STEP_RATE_UNITS + n - 1) / n;
        for (int k = 0; k < n; k++) {
            int w = step_rate_advance(n, (uint32_t)k);
            CHECK(w == lo || w == hi);
            sum += w;
        }
        CHECK_EQ(sum, STEP_RATE_UNITS);
        CHECK_EQ(step_rate_advance(n, (uint32_t)n), step_rate_advance(n, 0));
    }
    CHECK_EQ(step_rate_advance(60, 7), 64);
    CHECK_EQ(step_rate_advance(0, 7), 64);
    CHECK_EQ(step_rate_advance(90, 0), 42);   // 42.67: 42, 43, 43 in turn
    CHECK_EQ(step_rate_advance(90, 1), 43);
    CHECK_EQ(step_rate_advance(90, 2), 43);

    // a step's length in seconds sums to a second at every rate, and asking for it is no match signal
    for (size_t r = 0; r < sizeof rates / sizeof rates[0]; r++) {
        if (rates[r] < STEP_RATE_NOMINAL) continue;
        CHECK(step_rate_set(rates[r]));
        double sum = 0;
        scaled(1.0f);
        step_rate_step();
        for (int k = 0; k < rates[r]; k++) {
            float sixtieth = 1.0f / 60.0f;
            uint32_t bits;
            memcpy(&bits, &sixtieth, 4);
            bits = step_rate_seconds_bits(bits);
            memcpy(&sixtieth, &bits, 4);
            sum += (double)sixtieth;
            scaled(1.0f);
            step_rate_step();
        }
        CHECK(sum > 0.9999 && sum < 1.0001);
        step_rate_step();   // the last store's
        uint32_t bits = step_rate_seconds_bits(0x3c888889u);
        step_rate_step();
        CHECK(!step_rate_in_match() && bits);
        CHECK_EQ(step_rate_seconds_bits(0x3c888889u), 0x3c888889u);   // out of the match: the game's 1/60, bit for bit
    }
    CHECK(step_rate_set(STEP_RATE_NOMINAL));

    // the frame number as time: 120 steps at 120 a second move it by 60, a half each, and it never goes back
    CHECK(step_rate_set(120));
    scaled(1.0f);
    step_rate_step();
    float first = 0, last = 0;
    for (int k = 0; k <= 120; k++) {
        float n = 1000.0f + (float)k;
        uint32_t bits;
        memcpy(&bits, &n, 4);
        bits = step_rate_frame_bits(bits);
        memcpy(&n, &bits, 4);
        if (!k) first = n;
        else CHECK(n - last == 0.5f);
        last = n;
        scaled(1.0f);
        step_rate_step();
    }
    CHECK(last - first == 60.0f);
    CHECK(step_rate_set(STEP_RATE_NOMINAL));
    step_rate_step();

    // the stored game-speed float: times worth / 64, the game's own slow motion (byte 20: 20/64) composed with it; the
    // store before each decision makes the step the match's (step-match)
    // below 60 a step would begin two game steps (rt_step_tick 2), which a counter's #1 or #0 cannot count: refused
    CHECK(!step_rate_set(0) && !step_rate_set(30) && !step_rate_set(59) && !step_rate_set(STEP_RATE_UNITS + 1));
    CHECK(step_rate_set(120));
    step_rate_scale_bits(0x3f800000u);
    step_rate_step();
    CHECK_EQ(step_rate_worth(), 32);
    CHECK(scaled(1.0f) == 0.5f && scaled(20.0f / 64.0f) == 10.0f / 64.0f);
    CHECK(step_rate_set(90));
    step_rate_scale_bits(0x3f800000u);
    step_rate_step();
    CHECK_EQ(step_rate_worth(), 42);   // the first step of 90's second
    CHECK(scaled(1.0f) == 42.0f / 64.0f && scaled(20.0f / 64.0f) == 20.0f * 42.0f / 4096.0f);
    // back at the game's own 60: the value bit for bit (a NaN payload included)
    CHECK(step_rate_set(STEP_RATE_NOMINAL));
    step_rate_step();
    CHECK_EQ(step_rate_worth(), 64);
    CHECK_EQ(step_rate_scale_bits(0x7fc00001u), 0x7fc00001u);
    CHECK(scaled(1.0f) == 1.0f);
}

// ---- step-match

// One step of the game as draw_skip_point and the game's match step drive it: the decision, then the match's store of
// the game-speed float (in_match) or none. Returns the step's ticks.
static int step(int in_match) {
    step_rate_step();
    int tick = step_rate_tick();
    if (in_match) step_rate_scale_bits(0x3f800000u);
    return tick;
}

static void t_match(Cpu *c) {
    (void)c;
    // the game steps a step begins: a multiple of 64 in [acc, acc + worth)
    CHECK_EQ(step_rate_ticks(0, 64), 1);
    CHECK_EQ(step_rate_ticks(0, 32), 1);
    CHECK_EQ(step_rate_ticks(32, 32), 0);
    CHECK_EQ(step_rate_ticks(63, 2), 1);
    CHECK_EQ(step_rate_ticks(1, 128), 2);

    CHECK(step_rate_set(120));
    for (int i = 0; i < 8; i++) step(0);   // outside the match: 60, worth 64, a game step every step
    CHECK_EQ(step_rate_now(), 60);
    CHECK_EQ(step_rate_worth(), 64);
    CHECK(!step_rate_in_match());
    CHECK_EQ(step_rate_tick(), 1);
    CHECK_EQ(step_rate_period_ns(), 16666667);   // the 60 Hz pacing's own period (NVN_PERIOD_NS)
    // the match's first store: the next step runs at 120, worth 32; a game step every second step
    step(1);
    int ticks = 0;
    for (int i = 0; i < 1200; i++) ticks += step(1);
    CHECK_EQ(step_rate_now(), 120);
    CHECK(step_rate_in_match());
    CHECK_EQ(step_rate_worth(), 32);
    CHECK_EQ(ticks, 600);   // 10 s of match: 600 game steps
    CHECK_EQ(step_rate_period_ns(), 8333333);
    // the store stops (a menu, a load, the results): 60 from the next step on, a game step every step
    step(0);
    CHECK_EQ(step_rate_now(), 120);   // the step after the last store is still the match's
    step(0);
    CHECK_EQ(step_rate_now(), 60);
    CHECK_EQ(step_rate_tick(), 1);
    // 90: 2 game steps in every 3 steps, a second of steps 60 game steps
    CHECK(step_rate_set(90));
    step(1);
    ticks = 0;
    for (int i = 0; i < 900; i++) ticks += step(1);
    CHECK_EQ(ticks, 600);
    // out of focus (the settings menu, an applet in front): 60 although the game still stores the float, then back
    step_rate_focus(0);
    step(1), step(1);
    CHECK_EQ(step_rate_now(), 60);
    CHECK(!step_rate_in_match());
    step_rate_focus(1);
    step(1), step(1);
    CHECK_EQ(step_rate_now(), 90);
    // at 60 in the match: every step begins one, its float bit for bit
    CHECK(step_rate_set(STEP_RATE_NOMINAL));
    for (int i = 0; i < 100; i++) CHECK_EQ(step(1), 1);
    CHECK_EQ(step_rate_scale_bits(0x3f800000u), 0x3f800000u);
    step(0), step(0);

    // a change of rate keeps the running sum: game time goes on without a jump, so steps at 60 and 120 in any order
    // begin one game step per 64 64ths whatever the sum was (a sum started again at each change would begin one at
    // every change: 7 here)
    CHECK(step_rate_set(120));
    static const int seq[] = {1, 0, 1, 0, 1, 1, 0, 0};   // decided at 60, 120, 60, 120, 60, 120, 120, 60
    int worth = 0;
    ticks = 0;
    for (size_t i = 0; i < sizeof seq / sizeof seq[0]; i++) {
        ticks += step(seq[i]);
        worth += step_rate_worth();
    }
    CHECK_EQ(worth, 6 * 64);
    CHECK_EQ(ticks, 6);
    CHECK(step_rate_set(STEP_RATE_NOMINAL));
    step(0), step(0);

    // the step clock at the match's rate: due times 1/120 s apart from the step it changed
    StepPace pc = {0};
    const uint64_t t0 = 1000 * MS;
    step_pace_next(&pc, t0);
    step_pace_rate(&pc, 120);
    CHECK_EQ(step_pace_next(&pc, t0 + MS), t0 + 1000000000ull / 120);
    CHECK_EQ(step_pace_next(&pc, t0 + 1000000000ull / 120 + MS), t0 + 2 * (1000000000ull / 120));
    // back to 60 at a step let go at 20 ms: the next due 1/60 s after it
    step_pace_rate(&pc, 60);
    CHECK_EQ(step_pace_next(&pc, t0 + 18 * MS), t0 + 2 * (1000000000ull / 120) + 1000000000ull / 60);

    // the display slots at the rate: 1/120 s apart
    NvnPace np = {.period = 1000000000ull / 120};
    uint64_t first = nvn_pace_after_skip(&np, t0, 1, 0);
    CHECK_EQ(nvn_pace_after_skip(&np, t0 + MS, 1, 0), first + 1000000000ull / 120);
}

// ---- step-ladder

// The made-up match of a ladder test: each step's busy time pic at the policy's rate.
static void ladder_sim(StepPolicy *p, StepPace *pace, uint64_t *t, int n, uint64_t pic) {
    for (int i = 0; i < n; i++) {
        step_pace_rate(pace, p->rate);
        uint64_t start = *t, now = start + pic;
        uint64_t until = step_pace_next(pace, now), end = until > now ? until : now;
        if (!pace->started) step_policy_step(p, pic, end - start, 1);
        *t = end;
    }
}

static void t_ladder(Cpu *c) {
    (void)c;
    static const int rates[] = {80, 90, 96, 120, 144};
    StepPolicy p;
    step_policy_reset(&p, 1);
    step_policy_cap(&p, 120, rates, 5);
    // the ladder: 120, 96, 90, 80, then 60 with a picture every 1 to 4 steps
    CHECK_EQ(p.levels, 8);
    CHECK(p.ladder[0].rate == 120 && p.ladder[1].rate == 96 && p.ladder[3].rate == 80 && p.ladder[4].rate == 60);
    CHECK(p.ladder[4].iv == 1 && p.ladder[7].iv == STEP_POLICY_MAX);
    CHECK(p.rate == 120 && p.iv == 1);

    // a PC that steps in 4 ms holds 120
    StepPace pace = {0};
    uint64_t t = 1000 * MS;
    step_pace_next(&pace, t);
    ladder_sim(&p, &pace, &t, 1200, 4 * MS);
    CHECK(p.rate == 120 && p.ups == 0);
    // One hitch cannot spend the 60-step loss budget. A sustained 11 ms cost can, even before
    // the first 60 samples. At that cost the fastest lower rate that fits is 90.
    ladder_sim(&p, &pace, &t, 1, 50 * MS);
    ladder_sim(&p, &pace, &t, 20, 4 * MS);
    CHECK_EQ(p.rate, 120);
    step_policy_reset(&p, 1);
    step_policy_cap(&p, 120, rates, 5);
    ladder_sim(&p, &pace, &t, 16, 11 * MS);
    CHECK_EQ(p.rate, 90);
    CHECK_EQ(p.ups, 1);
    // 11 ms a step: past 120 (8.3) and 96 (10.4), within 90 (11.1 with nothing to spare) and 80 (12.5): it comes down to
    // 90 or 80 and stays there, never to pictures left out
    ladder_sim(&p, &pace, &t, 6000, 11 * MS);
    CHECK(p.rate == 90 || p.rate == 80);
    CHECK_EQ(p.iv, 1);
    // 4 ms again: back up to 120 in steps
    ladder_sim(&p, &pace, &t, 12000, 4 * MS);
    CHECK_EQ(p.rate, 120);
    CHECK(p.downs >= 2);
    // 25 ms a step: past every rate and 60 with every picture; pictures left out at 60
    ladder_sim(&p, &pace, &t, 12000, 25 * MS);
    CHECK_EQ(p.rate, 60);
    CHECK(p.iv >= 2);

    // the cap changed live: from a level at 60 every 2 steps to the cap 96, the level kept
    step_policy_cap(&p, 96, rates, 5);
    CHECK(p.rate == 60 && p.iv >= 2);
    // a level faster than the new cap comes down to it at once
    step_policy_reset(&p, 1);
    step_policy_cap(&p, 144, rates, 5);
    CHECK_EQ(p.rate, 144);
    step_policy_cap(&p, 96, rates, 5);
    CHECK(p.rate == 96 && p.level == 0);
    step_policy_cap(&p, 60, rates, 5);
    CHECK(p.rate == 60 && p.iv == 1 && p.levels == STEP_POLICY_MAX);
    step_policy_cap(&p, 30, rates, 5);
    CHECK(p.rate == 60 && p.iv == 2);
    step_policy_reset(&p, 1);
    step_policy_cap(&p, 119, rates, 5);   // a display's limit: the top, then the listed rates below it
    CHECK(p.rate == 119 && p.ladder[1].rate < 119 && p.ladder[1].rate > 60);
}

// Another program takes the processor for a second: the rate that held before comes back in one move, not a level at a
// time (2 s each: 165 took over 20 s to come back, 2026-12-22).
static void t_back_at_once(Cpu *c) {
    (void)c;
    static const int rates[] = {72, 80, 90, 100, 120, 144, 160};
    StepPolicy p;
    step_policy_reset(&p, 1);
    step_policy_cap(&p, 165, rates, 7);
    StepPace pace = {0};
    uint64_t t = 1000 * MS;
    step_pace_next(&pace, t);
    ladder_sim(&p, &pace, &t, 165 * 6, 4 * MS);
    CHECK_EQ(p.rate, 165);
    ladder_sim(&p, &pace, &t, 60, 20 * MS);
    CHECK_EQ(p.rate, 60);
    uint64_t from = t;
    while (p.rate != 165 && t - from < 60000 * MS) ladder_sim(&p, &pace, &t, 1, 4 * MS);
    CHECK((t - from) / MS < 8000);   // the 5 s without a rise after a fall, and the 2 s that show it fits
    // it does not hold any more: the next climb is a level at a time, and ends where it holds
    int most = 0;
    for (int i = 0, was = p.rate; i < 165 * 60; i++, was = p.rate) {
        ladder_sim(&p, &pace, &t, 1, p.rate > 120 ? 10 * MS : 5 * MS);
        int jump = 0;
        for (int r = 0; r < 7; r++) jump += rates[r] > was && rates[r] <= p.rate;
        if (jump > most) most = jump;
    }
    CHECK(most <= 1);
    CHECK(p.rate >= 100);
}

// The real settings table must fit the ladder, including the four levels at 60.
static void t_high_caps(Cpu *c) {
    (void)c;
    const int *rates;
    int n = step_settings_rates(&rates);
    StepPolicy p;
    step_policy_reset(&p, 1);
    step_policy_cap(&p, 240, rates, n);
    CHECK_EQ(p.levels, n + STEP_POLICY_MAX);
    CHECK_EQ(p.rate, 240);
    for (int i = 0; i < n; i++) CHECK_EQ(p.ladder[i].rate, rates[n - 1 - i]);
    CHECK_EQ(p.ladder[n].rate, 60);
    CHECK_EQ(p.ladder[n].iv, 1);
    CHECK_EQ(p.ladder[p.levels - 1].iv, 4);
    StepPace pace = {0};
    uint64_t t = 1000 * MS;
    step_pace_next(&pace, t);
    ladder_sim(&p, &pace, &t, 240, 3 * MS);
    CHECK_EQ(p.rate, 240);
    ladder_sim(&p, &pace, &t, 16, 8 * MS);
    CHECK_EQ(p.rate, 120);
    CHECK_EQ(p.iv, 1);
    ladder_sim(&p, &pace, &t, 6000, 3 * MS);
    CHECK_EQ(p.rate, 240);
}

// ---- step-limiter: the limiter's transitions on made-up times (step_limiter_next is pure)

// One step of the limiter ending busy ns after the last was let go: returns the step's end (its due time when ahead).
static uint64_t lim_step(StepLimiter *l, StepLimiterIn *in, uint64_t *t, uint64_t busy) {
    uint64_t now = *t + busy, until = step_limiter_next(l, now, in);
    return *t = until > now ? until : now;
}

static void t_limiter(Cpu *c) {
    (void)c;
    static const int rates[] = {80, 90, 96, 120};
    StepLimiter l = STEP_LIMITER_INIT;
    StepLimiterIn in = {.realtime = 0, .cap = 60, .floor = 1, .rates = rates, .nrates = 4, .rate = 60, .pictured = 1};
    uint64_t t = 1000 * MS;
    // per-frame: no wait, nothing fed, the decision's values the ones the policies start from
    CHECK_EQ(lim_step(&l, &in, &t, 5 * MS), 1005 * MS);
    CHECK(!l.on && l.interval == 1 && l.interval_outside == 1 && l.rate == STEP_LIMITER_NO_RATE);
    // realtime on: the clock's first step waits for nothing; the next on time waits for its due time
    in.realtime = 1;
    lim_step(&l, &in, &t, 0);
    CHECK(l.on && l.policy.rate == 60 && l.interval == 1);
    uint64_t start = t;
    CHECK_EQ(lim_step(&l, &in, &t, 5 * MS), start + 1000000000ull / 60);
    // outside the match, steps of 25 ms: the policy outside moves on, the match's is not fed
    for (int i = 0; i < 240; i++) lim_step(&l, &in, &t, 25 * MS);
    CHECK(l.interval_outside > 1 && l.outside.ups > 0);
    CHECK(l.interval == 1 && l.policy.since == 0 && l.policy.ups == 0);
    // busy is the step's work without the game's wait for the display
    in.shown = 20 * MS;
    lim_step(&l, &in, &t, 25 * MS);
    CHECK_EQ(l.busy, 5 * MS);
    in.shown = 0;
    // in the match at a cap of 120: the ladder from 120; a step at another rate (the one after a change) feeds nothing
    in.in_match = 1, in.cap = 120, in.rate = 120;
    lim_step(&l, &in, &t, 2 * MS);
    CHECK(l.policy.rate == 120 && l.rate == 120);
    unsigned since = l.policy.since;
    in.rate = 60;
    lim_step(&l, &in, &t, 2 * MS);
    CHECK_EQ(l.policy.since, since);
    in.rate = 120;
    lim_step(&l, &in, &t, 2 * MS);
    CHECK_EQ(l.policy.since, since + 1);
    // the cap at 30 while on: the match's ladder at 60 with a picture every 2 steps, the floor outside too
    in.cap = 30, in.floor = 2, in.rate = 60;
    lim_step(&l, &in, &t, 2 * MS);
    CHECK(l.rate == 60 && l.interval >= 2 && l.interval_outside >= 2);
    // realtime off: the decision's values back to where the policies start; on again: new policies, the totals kept
    uint64_t ups = l.outside.ups + l.policy.ups;
    in.realtime = 0;
    lim_step(&l, &in, &t, 2 * MS);
    CHECK(!l.on && l.interval == 1 && l.interval_outside == 1 && l.rate == STEP_LIMITER_NO_RATE);
    in.realtime = 1, in.cap = 60, in.floor = 1, in.in_match = 0;
    lim_step(&l, &in, &t, 2 * MS);
    CHECK(l.on && l.interval_outside == 1 && l.outside.ups == 0 && l.ups == ups && l.pace.restarts == 0);
    // Turning realtime on inside a fast match must initialise the clock with that rate.
    l = (StepLimiter)STEP_LIMITER_INIT;
    in.in_match = 1, in.rate = in.cap = 120;
    lim_step(&l, &in, &t, 0);
    CHECK_EQ(l.pace.rate, 120);
}

// ---- step-default: per-frame over 100,000 steps (the limiter and the step rate as the game drives them)

// per-frame at 30 (frame-pipeline.md#per-frame-at-30): steps with a picture take 20 ms, those without 4, so the pictures
// come 33.3 ms apart with no time lost; a PC that needs 45 ms a pair loses the rest (slow motion) and drops nothing.
static void t_steady(Cpu *c) {
    (void)c;
    StepLimiter l = STEP_LIMITER_INIT;
    StepLimiterIn in = {.realtime = 0, .cap = 30, .floor = 2, .rate = 60, .pictured = 1};
    uint64_t t = 1000 * MS, start = 0;
    for (int i = 0; i <= 240; i++) {
        lim_step(&l, &in, &t, i & 1 ? 20 * MS : 4 * MS);
        if (!i) start = t;
        else if (!(i & 1)) CHECK(t - start <= (uint64_t)i * 1000000000ull / 60 + 1 && t - start + MS > (uint64_t)i * P);
    }
    CHECK(!l.on && !l.steady.lost && l.interval == 1);
    for (int i = 0; i < 120; i++) lim_step(&l, &in, &t, i & 1 ? 40 * MS : 5 * MS);
    CHECK(l.steady.lost > 500 * MS);   // 60 pairs, 11.7 ms over each
    CHECK(l.policy.ups == 0 && l.outside.ups == 0);
    in.cap = 60, in.floor = 1;   // back to the game's own limiter
    uint64_t was = t;
    CHECK_EQ(lim_step(&l, &in, &t, 5 * MS), was + 5 * MS);
}

static void t_default(Cpu *c) {
    (void)c;
    static const int rates[] = {80, 90, 96, 120};
    StepLimiter l = STEP_LIMITER_INIT;
    StepLimiterIn in = {.realtime = 0, .cap = 60, .floor = 1, .rates = rates, .nrates = 4, .rate = 60, .pictured = 1};
    uint64_t t = 1000 * MS;
    unsigned waited = 0, moved = 0, ticks = 0, worth_off = 0, bits_off = 0;
    CHECK(step_rate_set(STEP_RATE_NOMINAL));
    for (int i = 0; i < 100000; i++) {
        in.in_match = (i / 5000) & 1;                         // 83 s of menus, then of a match, in turn
        uint64_t now = t + (uint64_t)(i % 7) * 3 * MS;        // 0 to 18 ms a step, some past the period
        waited += step_limiter_next(&l, now, &in) != 0;
        t = now;
        moved += l.moved != 0 || l.interval != 1 || l.interval_outside != 1 || l.rate != STEP_LIMITER_NO_RATE;
        ticks += (unsigned)step(in.in_match);
        worth_off += step_rate_worth() != 64;
        bits_off += step_rate_scale_bits(0x3ea00000u) != 0x3ea00000u;   // the game's slow motion, 20/64: as stored
    }
    CHECK_EQ(waited, 0);
    CHECK_EQ(moved, 0);
    CHECK_EQ(ticks, 100000);
    CHECK_EQ(worth_off, 0);
    CHECK_EQ(bits_off, 0);
    CHECK(!l.on && !l.pace.anchor && !l.released);
    CHECK_EQ(l.policy.ups + l.outside.ups + l.policy.since + l.outside.since, 0);
    step(0), step(0);
}

// ---- step-load: a load through the limiter (realtime, a cap of 120), the match after it

static void t_load(Cpu *c) {
    (void)c;
    static const int rates[] = {80, 90, 96, 120};
    StepLimiter l = STEP_LIMITER_INIT;
    StepLimiterIn in = {.realtime = 1, .cap = 120, .floor = 1, .rates = rates, .nrates = 4, .rate = 60, .pictured = 1};
    uint64_t t = 1000 * MS;
    for (int i = 0; i < 120; i++) lim_step(&l, &in, &t, 4 * MS);   // the menu before: 2 s of cheap steps
    // the load: a stall of 200 ms right after the menu's steps that fit, then steps of 20 to 119 ms with two pauses of
    // 400 ms (the clock starts again)
    for (int i = 0; i < 60; i++) {
        uint64_t busy = i == 20 || i == 40 ? 400 * MS : i == 0 ? 200 * MS : (uint64_t)(20 + i * 37 % 100) * MS;
        lim_step(&l, &in, &t, busy);
    }
    CHECK_EQ(l.pace.restarts, 2);
    CHECK_EQ(l.outside.stalls, 1);
    CHECK(l.outside.ups > 0);
    // the match's ladder saw none of it: at the cap's rate with every picture, nothing counted
    CHECK_EQ(l.policy.ups + l.policy.downs + l.policy.stalls + l.policy.since, 0);
    CHECK(l.policy.rate == 120 && l.interval == 1 && l.rate == 120);
    // the match, 4 ms a step: its first step at 120 and every one after, no move logged
    in.in_match = 1, in.rate = 120;
    int moves = 0, below = 0;
    for (int i = 0; i < 1200; i++) {
        lim_step(&l, &in, &t, 4 * MS);
        moves += l.moved != 0;
        below += l.rate != 120 || l.interval != 1;
    }
    CHECK_EQ(moves, 0);
    CHECK_EQ(below, 0);
    CHECK(l.policy.since > 0 && l.policy.ups == 0);
}

const SelfTest st_step[] = {
    {"step-clock", NULL, t_clock},
    {"step-clock-rate", NULL, t_clock_rate},
    {"step-policy", NULL, t_policy},
    {"step-policy-rules", NULL, t_policy_rules},
    {"step-after-skip", NULL, t_after_skip},
    {"step-rate", NULL, t_rate},
    {"step-match", NULL, t_match},
    {"step-ladder", NULL, t_ladder},
    {"step-back-at-once", NULL, t_back_at_once},
    {"step-high-caps", NULL, t_high_caps},
    {"step-limiter", NULL, t_limiter},
    {"step-steady", NULL, t_steady},
    {"step-default", NULL, t_default},
    {"step-load", NULL, t_load},
    {NULL, NULL, NULL},
};
