// Steps without a picture on a made-up clock (frame-pipeline.md#steps-without-a-picture):
//   step-clock         the runtime's 60 Hz step clock: due times, the debt and its bound, the time given up, a pause
//   step-policy        one picture every 1 to 4 steps: up when game time is lost, down when the cost fits again, a
//                      stall not counted, an up right after a down doubling the wait, the frame-rate cap's floor
//   step-after-skip    the present after steps without a picture: on time on the grid, late shown when ready
//   step-rate          the match at N steps a second: each step's worth, a second summing to 60 game steps, the
//                      game-speed float scaled (frame-pipeline.md#step-rate)
//   step-match         the rate in the match only (its game-speed float stored in the step before, the application
//                      in focus), 60 elsewhere; the game steps each step begins (rt_step_tick: 1 at 60, N/60 of them at N); the step clock and the
//                      display slots at the rate (frame-pipeline.md#the-match-signal, #step-counters, #pacing-above-60)
//   step-ladder        realtime above 60: the match's rate lowered first (the menu's lower rates, then 60), then the
//                      pictures every 2 to 4 steps, and back up; the cap changed live (frame-pipeline.md#policy)
// doc: docs/dev/reference/frame-pipeline.md#how-to-test-steps-without-a-picture
#include <string.h>

#include "base/step_pace.h"
#include "base/step_policy.h"
#include "base/step_rate.h"
#include "nvn/nvn_pace.h"
#include "selftest.h"

#define P STEP_PACE_PERIOD_NS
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
        if (!s->pace.started) step_policy_step(&s->pol, now - s->released, end - s->released, pictured, s->pace.debt);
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
    static const int rates[] = {30, 45, 60, 80, 90, 96, 120, 144, 160, 192, 240};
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

    // the stored game-speed float: times worth / 64, the game's own slow motion (byte 20: 20/64) composed with it; the
    // store before each decision makes the step the match's (step-match)
    CHECK(!step_rate_set(0) && !step_rate_set(STEP_RATE_UNITS + 1));
    CHECK(step_rate_set(120));
    step_rate_scale_bits(0x3f800000u);
    step_rate_step();
    CHECK_EQ(step_rate_worth(), 32);
    CHECK(scaled(1.0f) == 0.5f && scaled(20.0f / 64.0f) == 10.0f / 64.0f);
    CHECK(step_rate_set(30));
    step_rate_step();
    CHECK_EQ(step_rate_worth(), 128);
    CHECK(scaled(1.0f) == 2.0f && scaled(20.0f / 64.0f) == 40.0f / 64.0f);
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
        if (!pace->started) step_policy_step(p, pic, end - start, 1, pace->debt);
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
}

const SelfTest st_step[] = {
    {"step-clock", NULL, t_clock},
    {"step-policy", NULL, t_policy},
    {"step-after-skip", NULL, t_after_skip},
    {"step-rate", NULL, t_rate},
    {"step-match", NULL, t_match},
    {"step-ladder", NULL, t_ladder},
    {NULL, NULL, NULL},
};
