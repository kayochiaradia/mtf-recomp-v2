// The runtime's limiter for game-speed = realtime: the step clock (step_pace.h) and the two policies (step_policy.h)
// driven once a step from the entry of the game's frame limiter, in place of its own rule.
// doc: docs/dev/reference/frame-pipeline.md#step-clock
#pragma once
#include <stdint.h>

#include "base/step_pace.h"
#include "base/step_policy.h"

// What a step brings to the limiter (frame_limiter_step gathers it).
typedef struct {
    int realtime;          // game-speed = realtime (off: the game's limiter runs, or the steady clock at 30)
    int cap, floor;        // frame-rate-cap and its interval at 60 (step_settings_floor)
    const int *rates;      // the caps above 60 (the match's ladder), nrates of them
    int nrates;
    int rate;              // the step's rate (step_rate_now)
    int in_match;          // the step is the match's (step_rate_in_match)
    int pictured;          // the step showed a picture
    uint64_t shown;        // ns the game waited for the display since the last step: left out of its busy time
} StepLimiterIn;

typedef struct {
    StepPace pace;
    StepPace steady;              // per-frame at 30: a clock without policies
    StepPolicy policy, outside;   // the match's ladder (the cap's), and the steps outside the match at 60
    int cap, on;                  // the cap the match's ladder was built for; the clock is on
    uint64_t released;            // when the last step was let go (0: none yet since the clock came on)
    uint64_t busy;                // the last step the policies saw: its busy time (the diagnostic's step log)
    uint64_t lost, restarts, ups, downs, stalls;   // earlier turns of realtime (the run's totals)
    // What the next decision reads: a picture every so many steps in the match and outside it, and the match's rate
    // (STEP_LIMITER_NO_RATE: none, the cap's). The values the policies start from when the clock comes on.
    int interval, interval_outside, rate;
    int moved;                    // the match's level on a ladder above 60 moved at the last step: +1 on, -1 back
} StepLimiter;

#define STEP_LIMITER_NO_RATE 0x7fffffff
#define STEP_LIMITER_INIT {.interval = 1, .interval_outside = 1, .rate = STEP_LIMITER_NO_RATE}

// A step ends at now: the time it must wait for (0: none; with realtime off, only the steady clock of a picture every
// 2 steps gives one). Pure: the caller sleeps. Off from
// on, the decision's values go back to where the policies start; on from off, a clock and policies of its own. A step
// whose start is known (not the clock's first, nor a pause's) feeds the policy of where it ran: the match's at its
// level's rate (a step at another, the one after a change, says nothing of the level), or the one outside.
uint64_t step_limiter_next(StepLimiter *l, uint64_t now, const StepLimiterIn *in);

// Generated code: the entry of the game's frame limiter (recomp/versions.py FRAME_LIMITERS), with the address of the
// int the limiter reads its steps a second from (set to the step's rate, step_rate.h). 1 when the runtime's step
// clock paced the step (game-speed = realtime, or a cap of 30): the game's limiter returns at once; 0: it runs.
int frame_limiter_step(void *rate_int);
// What the step's decision reads (the game's main thread, after the limiter): the interval in the match (in_match)
// or outside it, and the match's rate (STEP_LIMITER_NO_RATE: none).
int step_limiter_interval(int in_match);
int step_limiter_rate(void);
// The diagnostic's step log: the clock's debt and the last step's busy time (the game's main thread).
uint64_t step_limiter_debt(void);
uint64_t step_limiter_busy(void);
// The game waited ns for the display (AcquireTexture, nvn_window.c): left out of the step's busy time, which the
// policy reads as what the PC needs for a step (frame-pipeline.md#policy). Any thread.
void step_limiter_display_wait(uint64_t ns);
// The run's totals for the end of the run's log: game time given up (ns), restarts, ups, downs, stalls.
void step_limiter_totals(uint64_t *lost, uint64_t *restarts, uint64_t *ups, uint64_t *downs, uint64_t *stalls);
