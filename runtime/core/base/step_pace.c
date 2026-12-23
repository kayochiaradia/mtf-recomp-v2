// The runtime's step clock for game-speed = realtime (60 Hz, or the match's step rate).
// doc: docs/dev/reference/frame-pipeline.md#step-clock
//
// What the game does (its limiter, NRO+0x1261ab8, read in its code): fraction = time since its last step x 60 +
// the fraction it kept; under 1 it sleeps the rest, at 1 or more it keeps only the fraction: a step late by a period
// or more loses that time for good (run r10: 52.4 steps a second with 22 ms pictures every other step). Ours keeps
// absolute due times, one period apart, and lets late steps run back to back until they are due again, up to
// STEP_PACE_DEBT_MAX_NS behind (Longshot's floor of 15 pictures a second, read in its game-core video.rs, GPL: the
// number only). Past it the time is given up, as the game gives it up; a step a pause late starts the clock again.
#include "step_pace.h"

static uint64_t due(const StepPace *p) {   // exact, no drift
    return p->anchor + p->n * 1000000000ull / (uint64_t)(p->rate > 0 ? p->rate : 60);
}

// doc: docs/dev/reference/frame-pipeline.md#step-clock
void step_pace_rate(StepPace *p, int rate) {
    if (rate == (p->rate > 0 ? p->rate : 60)) return;
    // The new grid starts where the last step was let go: its due time, or its release when it came late (a switch
    // happens at the edge of the match, where a debt of a step or two is not worth carrying across).
    if (p->anchor) p->anchor = p->last, p->n = 0;
    p->rate = rate;
}

// doc: docs/dev/reference/frame-pipeline.md#step-clock
uint64_t step_pace_next(StepPace *p, uint64_t now) {
    // now may come before p->last, a due time, when the sleep for it returned early: not a pause
    p->started = !p->anchor || (now > p->last && now - p->last > STEP_PACE_PAUSE_NS);
    if (p->started) {
        p->restarts += p->anchor != 0;
        p->anchor = p->last = now, p->n = 0, p->debt = 0;
        return 0;
    }
    p->n++;
    uint64_t at = due(p);
    if (now < at) {
        p->debt = 0, p->last = at;
        return at;
    }
    p->debt = now - at, p->last = now;
    uint64_t most = p->debt_max ? p->debt_max : STEP_PACE_DEBT_MAX_NS;
    if (p->debt > most) {   // the rest is lost: the clock goes on from the bound
        p->lost += p->debt - most;
        p->debt = most;
        p->anchor = now - most, p->n = 0;
    }
    return 0;
}
