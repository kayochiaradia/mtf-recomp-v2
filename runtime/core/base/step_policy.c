// game-speed = realtime: one picture every iv steps, iv from what the steps cost.
// doc: docs/dev/reference/frame-pipeline.md#policy
//
// The rules and numbers are mkw-recomp's (runtime/core/boot/fps_auto.c @ 8bd338a, MIT, Copyright (c) 2026 Adrià;
// THIRD_PARTY_NOTICES.md), reduced to this game's ladder (plano-31 sec. 4.2): there the game's present interval, here
// the steps between pictures, the game always stepping 60 times a second.
// - Up one step when game time is being lost: the last second of steps took more than 4 % past their game time (the
//   step clock's debt growing, step_pace.c) and the median cycle of the last 8 pictures (a step with a picture and the
//   iv - 1 without) is past iv periods. A single slow step moves neither. Not 8 % past, mkw-recomp's margin and the
//   plan's: with a made-up 14 ms a picture the steps took 18.1 ms (median), 54.6 a second, under that margin
//   (plano-31 run e14); the 4 % of lost time is the guard against noise.
// - Down one step when the median cycle of the last 2 s fits the faster interval with 15 % to spare (2 -> 1: the
//   steps with a picture in 0.85 of a period). Below 30 (iv 3 and 4) also once the clock owed nothing for a second.
// - After an up, no down for 5 s; an up within 5 s of a down doubles that wait, up to 60 s.
// - A stall (a step past twice what the slowest interval holds, 133 ms: a shader built, a load) after steps that fit
//   counts for nothing, up to 20 s of them: past that it is the machine's speed. mkw-recomp's factor, not the plan's
//   "2 periods" read literally, which would hide a PC that slowed to 35 ms steps for 20 s of slow motion.
// Above 60 (plano-31 packet G) the same rules walk a longer ladder: the cap's rate, each lower rate of the menu, 60,
// then the pictures every 2 to 4 steps; a level's period is its rate's, its cycle the iv steps of its interval.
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
#define CLEAR_STEPS 60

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

static void moved(StepPolicy *p, int level) {   // a new level: its own second of game time from here
    p->level = level, p->iv = p->ladder[level].iv, p->rate = p->ladder[level].rate;
    p->since = 0, p->nreal = p->hreal = 0, p->real_sum = 0, p->clear = 0;
}

static uint64_t period(int rate) { return 1000000000ull / (uint64_t)rate; }

// The ladder for a cap: the rates above 60 up to the cap, fastest first, then 60 at the floor's interval to 4.
static void build(StepPolicy *p, int cap, const int *rates, int n) {
    p->levels = 0;
    for (int top = cap + 1;;) {   // the next rate below top, among those above 60
        int next = 0;
        for (int i = 0; i < n; i++)
            if (rates[i] > 60 && rates[i] < top && rates[i] > next) next = rates[i];
        if (!next || p->levels >= STEP_POLICY_LEVELS - STEP_POLICY_MAX) break;
        p->ladder[p->levels++] = (StepLevel){next, 1};
        top = next;
    }
    p->floor = cap <= 30 ? 2 : 1;
    for (int iv = p->floor; iv <= STEP_POLICY_MAX; iv++) p->ladder[p->levels++] = (StepLevel){60, iv};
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
    StepLevel was = p->levels ? p->ladder[p->level] : (StepLevel){60, 1};
    // A policy at the top of its ladder (the PC held the old cap, or nothing measured yet) starts at the new cap's top,
    // as the policy at 60 starts at a picture every step: a raised cap is tried at once and the rules step it down if
    // the PC cannot hold it (from 60 the ladder's climb took 2 s a level, 8 s to 120: plano-31 run t240). A policy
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

// doc: docs/dev/reference/frame-pipeline.md#policy
int step_policy_step(StepPolicy *p, uint64_t busy, uint64_t real, int pictured, uint64_t debt) {
    p->since++, p->since_down++;
    if (p->hold) p->hold--;
    int stall = busy > STALL_NS && p->fits && p->stall_ns < STALL_MAX_NS;
    if (stall) {
        p->stall_ns += busy, p->stalls++;
        real = PERIOD;   // its time is not the interval's
    } else {
        if (busy <= STALL_NS) p->stall_ns = 0;
        if (pictured) push(p->pic, &p->npic, &p->hpic, busy);
        else push(p->nopic, &p->nnopic, &p->hnopic, busy);
    }
    if (p->nreal == 60) p->real_sum -= p->real[p->hreal];
    else p->nreal++;
    p->real[p->hreal] = real, p->real_sum += real;
    p->hreal = (p->hreal + 1) % 60;
    p->clear = debt ? 0 : p->clear + 1;
    if (stall || !pictured) return p->iv;   // the rules look at whole cycles, at each picture

    // The owed share is over the last 60 steps at every rate (half a second at 120); the holds and waits are seconds,
    // counted in steps of the level's rate.
    uint64_t now = cycle(p, p->level, UP_PICTURES);
    if (p->npic >= UP_PICTURES) p->fits = now <= (uint64_t)(budget(p, p->level) * UP_MARGIN);
    int behind = p->nreal == 60 && p->real_sum > (uint64_t)(60 * period(p->rate) * (1 + OWED_SHARE));
    unsigned second = (unsigned)p->rate;
    if (behind && !p->fits && p->level < p->levels - 1 && p->since >= 60) {
        int undid = p->downed && p->since_down < PINGPONG_S * second;
        p->hold_s = undid ? (p->hold_s * 2 > HOLD_MAX_S ? HOLD_MAX_S : p->hold_s * 2) : HOLD_MIN_S;
        p->downed = 0, p->ups++;
        moved(p, p->level + 1);
        p->hold = p->hold_s * (unsigned)p->rate;
        return p->iv;
    }
    if (p->level > 0 && !p->hold && p->since >= DOWN_S * second) {
        unsigned pictures = DOWN_S * second / (unsigned)p->iv;
        int fits_faster = cycle(p, p->level - 1, pictures) <= (uint64_t)(budget(p, p->level - 1) * DOWN_MARGIN);
        if (fits_faster || (p->rate == 60 && p->iv > 2 && p->clear >= CLEAR_STEPS)) {
            p->downed = 1, p->since_down = 0, p->downs++;
            moved(p, p->level - 1);
        }
    }
    return p->iv;
}
