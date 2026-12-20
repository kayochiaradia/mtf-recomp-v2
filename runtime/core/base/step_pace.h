// The runtime's step clock for game-speed = realtime: when each step of the game is due (1/60 s apart, or 1/N s in a
// match at N steps a second), the debt of steps run late and what is given up past it. Pure: the caller gives the time.
// doc: docs/dev/reference/frame-pipeline.md#step-clock
#pragma once
#include <stdint.h>

#define STEP_PACE_PERIOD_NS 16666667ull             // one step: 1/60 s (the due times themselves are exact)
#define STEP_PACE_DEBT_MAX_NS (4 * 16666667ull)     // at most 4 steps behind (Longshot's floor of 15 pictures a second)
#define STEP_PACE_PAUSE_NS 250000000ull             // a step this late starts the clock again (a load, a held window)

typedef struct {
    uint64_t anchor, n;   // the step due at anchor + n periods (0: not started)
    uint64_t last;        // when the last step was let go (host ns)
    uint64_t debt;        // how late the last step came for its due time (ns, at most STEP_PACE_DEBT_MAX_NS)
    uint64_t lost;        // the run's game time given up past the debt (ns)
    uint64_t restarts;    // pauses that started the clock again
    int started;          // the last call started the clock (the first step, or after a pause): no step behind it
    int rate;             // steps a second (0: 60); changed through step_pace_rate
} StepPace;

// A step ends at now: returns the time it must wait for (its due time), or 0 when it is due already (it is late by
// p->debt, and the next steps run without waiting until the debt is made up). A step later than the debt allows gives
// up the rest (p->lost); one STEP_PACE_PAUSE_NS after the step before starts the clock at now.
uint64_t step_pace_next(StepPace *p, uint64_t now);
// The steps a second from the next step on (the step rate, step_rate.h): the due times go on at the new period from
// where the last step was let go.
void step_pace_rate(StepPace *p, int rate);
