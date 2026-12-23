// The step rate: how many steps of the game run a second in a match, and what each of them is worth in game time.
// doc: docs/dev/reference/frame-pipeline.md#step-rate
#pragma once
#include <stdint.h>

#define STEP_RATE_NOMINAL 60     // the game's own: one step is 1/60 s
#define STEP_RATE_UNITS 3840     // a second of game time in the match's units, 64ths of a 1/60 s step (60 x 64)

// The game steps that begin in the current step: 1 in every step at 60, 0 or 1 above it. Written at each step's
// decision (step_rate_step); read by the game's generated code at the step counters of the match (recomp/versions.py
// STEP_TICK_SITES, STEP_TICK_BYPASSES): such a counter moves once a game step, not once a step.
extern int rt_step_tick;

// What step k (0 to rate - 1) of a second is worth at rate steps a second, in 64ths of a 1/60 s step: 3840 / rate,
// or, when that is not whole, its two neighbours in turn so that every second sums to exactly 3840. Pure.
int step_rate_advance(int rate, uint32_t k);
// The game steps that begin in a step worth `worth` 64ths that starts at game time acc (mod 64): the multiples of 64 in
// [acc, acc + worth). Pure.
int step_rate_ticks(uint32_t acc, int worth);
// The steps a second the match runs at from now on (STEP_RATE_NOMINAL: the game's own 1/60 s steps, nothing scaled).
// Out of 60-3840 it is refused (0 returned, nothing changed): below 60 a step would begin two game steps. 1 when set.
// Any thread; it takes effect at the next step.
int step_rate_set(int rate);
// A step's decision (the game's main thread, once a step): in the match (its game-speed float stored since the last
// decision) the step runs at the set rate, elsewhere at 60; its worth and rt_step_tick are fixed for the whole step.
void step_rate_step(void);
// The current step's rate, its period in ns (to the nearest: 16666667 at 60), whether it is in the match, its worth
// in 64ths of a 1/60 s step (64 at 60), and rt_step_tick.
int step_rate_now(void);
uint64_t step_rate_period_ns(void);
int step_rate_in_match(void);
int step_rate_worth(void);
int step_rate_tick(void);
// Generated code (recomp/versions.py STEP_SCALE_SITES): the bits of the game-speed float the game stores, scaled by
// the current step's worth (returned unchanged at 64/64); each call is the match signal for the next decision.
uint32_t step_rate_scale_bits(uint32_t bits);
// Generated code (recomp/versions.py STEP_SECONDS_SITES): the bits of a step's length in seconds, scaled the same way.
// No match signal: the scenery moves in every scene.
uint32_t step_rate_seconds_bits(uint32_t bits);
// Generated code (STEP_FRAME_SITES): the bits of a count of steps since the start (a float), less what the steps so far
// were worth less than a game step: the count at 60, the same time with a fraction above it.
uint32_t step_rate_frame_bits(uint32_t bits);
// The application's focus (sdk/services/applet.c, any thread): out of it (the settings menu standing for HOME, a library
// applet in front) the game is paused or behind the applet, and its steps run at 60 whatever it stores.
// doc: docs/dev/reference/frame-pipeline.md#the-match-signal
void step_rate_focus(int in_focus);
// The end of the run: steps at 60 and above it, and the switches, in the log.
void step_rate_finish(void);
