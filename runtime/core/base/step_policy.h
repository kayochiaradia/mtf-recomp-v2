// game-speed = realtime: how many steps of the game go by for each picture (1: 60 pictures a second, 2: 30, 3: 20,
// 4: 15), from what the steps cost; with a frame-rate cap above 60, first the match's steps a second (the cap's, then
// each lower rate of the menu with finer ones between them, then 60) before the pictures every 2 to 4 steps. Pure: the
// caller gives each step's times.
// doc: docs/dev/reference/frame-pipeline.md#policy
#pragma once
#include <stdint.h>

enum { STEP_POLICY_MAX = 4, STEP_POLICY_HIST = 120, STEP_POLICY_LEVELS = 56 };

typedef struct {
    int rate, iv;   // the match's steps a second (60 elsewhere), one picture every iv steps
    int fine;       // a rate of the policy's own between two of the menu's
} StepLevel;

typedef struct {
    StepLevel ladder[STEP_POLICY_LEVELS];     // fastest first: the cap's level, down to 60 with a picture every 4 steps
    int levels, level;                        // its length and the current level
    int iv, rate;                             // the current level's (ladder[level])
    int floor;                                // the frame-rate cap's interval at 60 (1: 60 or more, 2: 30)
    uint64_t pic[STEP_POLICY_HIST], nopic[STEP_POLICY_HIST];   // busy times of steps with and without a picture (ns)
    unsigned npic, hpic, nnopic, hnopic;
    uint64_t real[60];                        // the last second's real step times (ns), since the interval changed
    unsigned nreal, hreal;
    uint64_t real_sum;
    uint64_t first_ns, misses30;   // interval 2 only: first step of a pair, then one bit per pair (last 60)
    unsigned since;                           // steps at this interval
    unsigned hold;                            // steps before a step down may come (after a step up)
    unsigned hold_s;                          // that hold: 5 s, doubled up to 60 s when an up undoes a recent down
    unsigned since_down;                      // steps since the last step down (an up within 5 s of it undid it)
    int downed;
    int fits;                                 // the steps before fitted their interval (a long one after them is a stall)
    uint64_t stall_ns;                        // time in stalls since the steps last fitted
    uint64_t held;                            // the shortest cycle budget (ns) a level kept 5 s since the reset (0: none)
    uint64_t back;                            // the same, forgotten when a level tried again did not hold: how far one
                                              // step down may go
    uint64_t ups, downs, stalls;              // the run's counts (the log)
} StepPolicy;

// A policy at its floor (1 or 2: the frame-rate cap 60 or 30).
void step_policy_reset(StepPolicy *p, int floor);
// The cap changed: the interval at least the new floor, the history kept.
void step_policy_floor(StepPolicy *p, int floor);
// The cap changed to cap pictures a second (30, 60 or a rate above 60; rates: the menu's rates above 60, any order):
// the ladder from the cap down, those rates with finer ones between them. The level stays where the new ladder still has
// it, or goes to the next slower one; one faster than the new cap's comes down to it at once. The history kept.
void step_policy_cap(StepPolicy *p, int cap, const int *rates, int n);
// A step ended. busy: its work (ns, the clock's wait left out); real: its time since the step before ended (busy and
// the wait); pictured: it showed a picture. Only steps run at the level's rate count (the caller feeds the steps outside
// the match to a policy of their own). Returns the interval from the next step on (p->rate: the rate).
int step_policy_step(StepPolicy *p, uint64_t busy, uint64_t real, int pictured);
