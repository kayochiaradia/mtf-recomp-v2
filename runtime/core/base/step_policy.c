// game-speed = realtime: one picture every iv steps, iv from what the steps cost.
// doc: docs/dev/reference/frame-pipeline.md#policy
//
// The rules and numbers are mkw-recomp's (runtime/core/boot/fps_auto.c @ 8bd338a, and the fixes of 8ca3cf09, 8d0df871
// and 86a6e6e8 to it; MIT, Copyright (c) 2026 Adrià; THIRD_PARTY_NOTICES.md), reduced to this game's ladder
// (frame-pipeline.md#policy): there the game's present interval, here the steps between pictures, the game always
// stepping 60 times a second.
// - Up one step when game time is being lost: the last second of steps took more than 4 % past their game time (the
//   step clock's debt growing, step_pace.c) and the median cycle of the last 8 pictures (a step with a picture and the
//   iv - 1 without) is past iv periods. A single slow step moves neither. Not 8 % past, mkw-recomp's margin and the
//   plan's: with a made-up 14 ms a picture the steps took 18.1 ms (median), 54.6 a second, under that margin (run
//   e14, frame-pipeline.md#runs-of-steps-without-a-picture); the 4 % of lost time is the guard against noise. One step
//   counts at most 3/4 of that 4 % (30 ms at 60, mkw-recomp's LOSS_FRAME_MS of 8ca3cf09): a single hitch under the
//   stall bound does not open it alone, two in the second do.
// - Down one step when the median cycle of the last 2 s fits the faster interval with 15 % to spare (2 -> 1: the
//   steps with a picture in 0.85 of a period); the rings keep 120 cycles, so above 60 that is the last 120 (1 s at
//   120). Below 30 (iv 3 and 4) also once the last second kept its game time (the clock's debt not grown past the 4 %),
//   the cycles fit the level, and a level at least as fast as the next one was kept 5 s since the reset: mkw-recomp's
//   trial of the next faster interval (8d0df871, #655: where the CPU's clock follows its load, the slower interval
//   makes every step slower and the median never fits the faster one again). Not "the clock owed nothing", the rule
//   before 2026-12-20: once the display paces the steps the debt sits at about 3 periods and never reaches 0. After a
//   step down the faster level's first half second is not judged (86a6e6e8: the CPU's clock ramps up from the slower
//   level's idle).
// - After an up, no down for 5 s; an up within 5 s of a down doubles that wait, up to 60 s.
// - A stall (a step past twice what the slowest interval holds, 133 ms: a shader built, a load) after steps that fit
//   counts for nothing, up to 20 s of them: past that it is the machine's speed. mkw-recomp's factor, not the plan's
//   "2 periods" read literally, which would hide a PC that slowed to 35 ms steps for 20 s of slow motion.
// Above 60 (packet G, frame-pipeline.md#step-rate) the same rules walk a longer ladder: the cap's rate, each lower rate
// of the menu, 60, then the pictures every 2 to 4 steps; a level's period is its rate's, its cycle the iv steps of its
// interval. The menu's rates are up to 25 % apart, so finer ones lie between them (fill); a move back goes to the next
// menu rate, or to the finer one below it that fits. Above 60 a sustained overload can spend the full 60-step loss
// budget early. Try the fastest lower rate that fits the measured cost, stopping at 60 before considering steps without
// a picture. The way back goes at once to the fastest level that was kept 5 s and fits: a second taken by another
// program cost over 20 s below 165, at 2 s a level. If it does not hold, the next climbs are a menu rate at a time until
// a level is kept again.
#include "step_policy.h"

#include <string.h>

#define PERIOD 16666667ull   // a step at 60: the stall's bound, which does not move with the rate
#define UP_PICTURES 8
#define UP_MARGIN 1.0
#define DOWN_MARGIN 0.85
#define DOWN_S 2
#define OWED_SHARE 0.04
#define HOLD_MIN_S 5
#define HOLD_MAX_S 60
#define PINGPONG_S 5
#define STALL_NS (2 * STEP_POLICY_MAX * PERIOD)
#define STALL_MAX_NS 20000000000ull
#define LOSS_STEP_SHARE 0.75   // one step's part of the owed share, at most
#define HELD_S 5
#define FINE_PCT 5             // the finer rates between two of the menu's: about this far apart
#define FINE_MARGIN 0.98       // on to one of them only when the cost is within this part of its period
#define GRACE_DIV 2            // after a step down, 1/GRACE_DIV of a second not judged

static uint64_t median_last(const uint64_t *ring, unsigned n, unsigned head, unsigned k) {
    uint64_t v[STEP_POLICY_HIST];
    if (k > n) k = n;
    if (!k) return 0;
    for (unsigned i = 0; i < k; i++) v[i] = ring[(head + STEP_POLICY_HIST - 1 - i) % STEP_POLICY_HIST];
    for (unsigned i = 1; i < k; i++)   // insertion sort: at most 120 values
        for (unsigned j = i; j > 0 && v[j - 1] > v[j]; j--) {
            uint64_t t = v[j];
            v[j] = v[j - 1], v[j - 1] = t;
        }
    return v[k / 2];
}

static void push(uint64_t *ring, unsigned *n, unsigned *head, uint64_t v) {
    ring[*head] = v;
    *head = (*head + 1) % STEP_POLICY_HIST;
    if (*n < STEP_POLICY_HIST) ++*n;
}

static void forget_real(StepPolicy *p) { p->nreal = p->hreal = 0, p->real_sum = 0; }

static void moved(StepPolicy *p, int level) {   // a new level: its own second of game time from here
    p->level = level, p->iv = p->ladder[level].iv, p->rate = p->ladder[level].rate;
    p->since = 0;
    p->first_ns = p->misses30 = 0;
    forget_real(p);
}

static uint64_t period(int rate) { return 1000000000ull / (uint64_t)rate; }

// The finer rates between hi and lo, evenly spaced. None right above a rate the cap is a whole multiple of (120 under
// 240): at such a cap a display without variable refresh shows each picture for the same number of refreshes there, and
// for one or two in turn at a rate a little faster. Within 1 of a multiple: a display's 143.86 Hz arrives as 143.
// doc: docs/dev/reference/frame-pipeline.md#policy
static void fill(StepPolicy *p, int cap, int hi, int lo) {
    if ((cap + 1) % lo <= 1) return;
    int parts = ((hi - lo) * 100 / FINE_PCT + lo / 2) / lo;
    for (int i = parts - 1; i > 0 && p->levels < STEP_POLICY_LEVELS - STEP_POLICY_MAX; i--)
        p->ladder[p->levels++] = (StepLevel){lo + (hi - lo) * i / parts, 1, 1};
}

// The ladder for a cap: the cap and the rates between it and 60, fastest first, then 60 at the floor's interval to 4.
static void build(StepPolicy *p, int cap, const int *rates, int n) {
    p->levels = 0;
    int top = cap + 1;
    if (cap > 60) p->ladder[p->levels++] = (StepLevel){top = cap, 1, 0};   // a display's limit is not in the list
    for (;;) {   // the next rate below top, among those above 60
        int next = 0;
        for (int i = 0; i < n; i++)
            if (rates[i] > 60 && rates[i] < top && rates[i] > next) next = rates[i];
        if (cap > 60) fill(p, cap, top, next ? next : 60);
        if (!next || p->levels >= STEP_POLICY_LEVELS - STEP_POLICY_MAX) break;
        p->ladder[p->levels++] = (StepLevel){next, 1, 0};
        top = next;
    }
    p->floor = cap <= 30 ? 2 : 1;
    for (int iv = p->floor; iv <= STEP_POLICY_MAX; iv++) p->ladder[p->levels++] = (StepLevel){60, iv, 0};
}

void step_policy_reset(StepPolicy *p, int floor) {
    memset(p, 0, sizeof *p);
    build(p, floor >= 2 ? 30 : 60, NULL, 0);
    p->hold_s = HOLD_MIN_S, p->fits = 1;
    moved(p, 0);
}

void step_policy_floor(StepPolicy *p, int floor) { step_policy_cap(p, floor >= 2 ? 30 : 60, NULL, 0); }

// doc: docs/dev/reference/frame-pipeline.md#policy
void step_policy_cap(StepPolicy *p, int cap, const int *rates, int n) {
    StepLevel was = p->levels ? p->ladder[p->level] : (StepLevel){60, 1, 0};
    // A policy at the top of its ladder (the PC held the old cap, or nothing measured yet) starts at the new cap's top,
    // as the policy at 60 starts at a picture every step: a raised cap is tried at once and the rules step it down if
    // the PC cannot hold it (from 60 the ladder's climb took 2 s a level, 8 s to 120: run t240). A policy
    // already lower keeps its level: the PC was behind.
    int top = !p->levels || p->level == 0;
    build(p, cap, rates, n);
    if (top) {
        moved(p, 0);
        return;
    }
    int at = 0;   // the first level no faster than the one before: the same, or the next slower
    while (at < p->levels - 1 && (p->ladder[at].rate > was.rate ||
                                  (p->ladder[at].rate == was.rate && p->ladder[at].iv < was.iv)))
        at++;
    if (p->ladder[at].rate == was.rate && p->ladder[at].iv == was.iv) p->level = at;   // kept, its history too
    else moved(p, at);
}

// The median cost of the cycle of level l: a step with a picture and iv - 1 without.
static uint64_t cycle(const StepPolicy *p, int l, unsigned pictures) {
    int k = p->ladder[l].iv;
    uint64_t pic = median_last(p->pic, p->npic, p->hpic, pictures);
    uint64_t nopic = k > 1 ? median_last(p->nopic, p->nnopic, p->hnopic, pictures * (unsigned)(k - 1)) : 0;
    return pic + (uint64_t)(k - 1) * nopic;
}

// What the cycle of level l may cost: its iv steps at its rate.
static uint64_t budget(const StepPolicy *p, int l) { return (uint64_t)p->ladder[l].iv * period(p->ladder[l].rate); }

// The last pictures fit the faster level l with DOWN_MARGIN to spare.
static int fits_level(const StepPolicy *p, int l, unsigned pictures) {
    return cycle(p, l, pictures) <= (uint64_t)(budget(p, l) * DOWN_MARGIN);
}

// A short burst can spend the loss budget while most pictures still fit 30 fps. As in mkw-recomp
// 7c02ae7d (#1260), check two seconds of real intervals before holding 20 for five seconds. Here one
// picture spans two steps. Count the pairs beyond 33.33 ms before the per-step loss cap, including waits.
// doc: docs/dev/reference/frame-pipeline.md#policy
static int holds_30(StepPolicy *p, uint64_t real) {
    if (p->iv != 2) return 0;
    if (p->since & 1) p->first_ns = real;
    else p->misses30 = (p->misses30 << 1) | (p->first_ns + real > 2 * PERIOD);
    const uint64_t last60 = (1ull << 60) - 1;
    return p->since >= 120 && __builtin_popcountll(p->misses30 & last60) < 30;
}

// doc: docs/dev/reference/frame-pipeline.md#policy
int step_policy_step(StepPolicy *p, uint64_t busy, uint64_t real, int pictured) {
    p->since++, p->since_down++;
    if (p->hold) p->hold--;
    unsigned second = (unsigned)p->rate;
    if (p->downed && p->since == second / GRACE_DIV) forget_real(p);   // the ramp after a step down is not the level's
    if (p->since == HELD_S * second) {
        uint64_t kept = budget(p, p->level);
        if (!p->held || kept < p->held) p->held = kept;
        if (!p->back || kept < p->back) p->back = kept;
    }
    int stall = busy > STALL_NS && p->fits && p->stall_ns < STALL_MAX_NS;
    if (stall) {
        p->stall_ns += busy, p->stalls++;
        real = period(p->rate);   // its time is not the interval's: one step of the level
    } else {
        if (busy <= STALL_NS) p->stall_ns = 0;
        if (pictured) push(p->pic, &p->npic, &p->hpic, busy);
        else push(p->nopic, &p->nnopic, &p->hnopic, busy);
    }
    int keep30 = holds_30(p, real);
    // The owed share is over the last 60 steps at every rate (half a second at 120); the holds and waits are seconds,
    // counted in steps of the level's rate.
    uint64_t share = (uint64_t)(60 * period(p->rate) * OWED_SHARE);
    uint64_t most = period(p->rate) + (uint64_t)(share * LOSS_STEP_SHARE);   // one step's part of it
    if (real > most) real = most;
    if (p->nreal == 60) p->real_sum -= p->real[p->hreal];
    else p->nreal++;
    p->real[p->hreal] = real, p->real_sum += real;
    p->hreal = (p->hreal + 1) % 60;
    if (stall || !pictured) return p->iv;   // the rules look at whole cycles, at each picture

    uint64_t now = cycle(p, p->level, UP_PICTURES);
    if (p->npic >= UP_PICTURES) p->fits = now <= (uint64_t)(budget(p, p->level) * UP_MARGIN);
    // At 120 a sustained 11 ms step would lose 160 ms before the first 60 samples. Allow two
    // windows of work above 60, but still require the full loss budget and honour the ramp after a rise.
    int over = p->real_sum > p->nreal * period(p->rate) + share;
    int ramp = p->downed && p->since < second / GRACE_DIV;
    int enough = !ramp && (p->nreal == 60 || (p->rate > 60 && p->nreal >= 2 * UP_PICTURES));
    int kept = p->nreal == 60 && !over;
    if (enough && over && !p->fits && !keep30 && p->level < p->levels - 1) {
        int undid = p->downed && p->since_down < PINGPONG_S * second;
        p->hold_s = undid ? (p->hold_s * 2 > HOLD_MAX_S ? HOLD_MAX_S : p->hold_s * 2) : HOLD_MIN_S;
        if (undid) p->back = 0;
        p->downed = 0, p->ups++;
        int next = p->level + 1;
        // A menu rate as soon as the cost is within its period, a finer one with 2 % to spare: at a cost equal to the
        // period no time is lost, but the clock's debt is never made up either.
        while (p->ladder[next].rate > 60 && now > budget(p, next) * (p->ladder[next].fine ? FINE_MARGIN : 1.0)) next++;
        moved(p, next);
        p->hold = p->hold_s * (unsigned)p->rate;
        return p->iv;
    }
    if (p->level > 0 && !p->hold && p->since >= DOWN_S * second) {
        unsigned pictures = DOWN_S * second / (unsigned)p->iv;
        int to = p->level - 1, fits_faster = fits_level(p, to, pictures);
        // on through the finer rates to the next one of the menu, and past it only as far as a level that was kept
        while (fits_faster && to > 0 && (p->ladder[to].fine || (p->back && budget(p, to - 1) >= p->back)) &&
               fits_level(p, to - 1, pictures))
            to--;
        int trial = p->rate == 60 && p->iv > 2 && kept && p->fits && p->held && p->held <= budget(p, p->level - 1);
        if (fits_faster || trial) {
            p->downed = 1, p->since_down = 0, p->downs++;
            moved(p, to);
        }
    }
    return p->iv;
}
