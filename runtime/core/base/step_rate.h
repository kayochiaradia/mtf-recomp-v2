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
// Generated code (recomp/versions.py STEP_PART_SITES, STEP_HOLD_SITES), what the match moves by the step, for the part w of
// a game step this step is worth; at a whole one each returns what it is given. The bits of a float: a factor k of
// x += k (target - x); a factor of x = k x; what is added beside a keep of 0.9; the sum old + speed the game cuts to a
// whole count.
// doc: docs/dev/reference/frame-pipeline.md#movements-by-the-step
uint32_t step_rate_ease_bits(uint32_t k);
uint32_t step_rate_keep_bits(uint32_t k);
uint32_t step_rate_push_bits(uint32_t add);
// What a move over the step is multiplied by to be a speed: the inverse of step_rate_seconds_bits.
uint32_t step_rate_per_bits(uint32_t bits);
uint32_t step_rate_count_bits(uint32_t sum, uint32_t old);
// The game-speed float as the game stored it, for a test on its value; and the sum old + added of a place whose speed
// already takes the game speed.
uint32_t step_rate_own_bits(uint32_t speed);
uint32_t step_rate_moved_bits(uint32_t sum, uint32_t added, uint32_t old);
// A draw of 0-99 that acts when low: 99 on a step that begins no game step.
uint32_t step_rate_chance(uint32_t draw);
// The ball's: its wait after a contact, minus that wait less what is left of the step; the 64ths and the distance (a
// float's bits) of a pass as of a whole step, the count of whole steps at rest; whether a pass keeps the hold's count.
uint32_t step_rate_ball_wait(uint32_t wait, uint32_t used);
uint32_t step_rate_ball_owed(uint32_t minus_wait, uint32_t left);
uint32_t step_rate_ball_used(uint32_t used);
uint32_t step_rate_ball_moved(uint32_t distance, uint32_t used);
uint32_t step_rate_ball_still(uint32_t count, uint32_t phase, uint32_t used);
int step_rate_ball_holds(uint32_t count, uint32_t phase, uint32_t used);
// A stroke's frame (floats' bits): the sum old + speed, or the frame of the contact when the step would pass it.
uint32_t step_rate_swing(uint32_t sum, uint32_t old, uint32_t contact);
// Generated code (STEP_KIND_SITES), just before the game-speed float is stored: what the match is. Only an ordinary one
// runs at the set rate; Adventure's battles, its trials, the missions and a mode not known here stay at 60.
// doc: docs/dev/reference/frame-pipeline.md#ordinary-matches
void step_rate_kind(uint64_t adventure, uint64_t special, uint32_t kind, uint32_t mode, uint32_t flags,
                    uint32_t replay);
// Generated code (STEP_PART_SITES), the game's replays between points. Each step of the match has a number (0 to 4095)
// its input is kept under: played, this keeps the step's decision with it; replayed, the next step takes the decision
// kept for its number (also after a pause: step_rate_begin). step_rate_replay: the state went back to that of `number`. Both return the number.
// doc: docs/dev/reference/frame-pipeline.md#replays
uint32_t step_rate_record(uint32_t number, uint32_t replay);
uint32_t step_rate_replay(uint32_t number);
// A replay runs a second step in this frame: it takes the decision kept for the next number. Returns what it is given.
uint32_t step_rate_again(uint32_t same);
// The match step starts: in a replay, after a pause, it takes the decision kept for its number. Returns what it is given.
uint32_t step_rate_begin(uint32_t same);
// Generated code (STEP_WHOLE_SITES), around a call that runs whole, once a game step: 1 when this step passes it by.
// Otherwise, up to the end, `speed` (the game-speed float) is the game's own and this thread's step is worth 64.
// doc: docs/dev/reference/frame-pipeline.md#whole-steps
int step_rate_whole_begin(uint32_t *speed);
void step_rate_whole_end(uint32_t *speed);
// Generated code (STEP_PART_SITES), the server's walk for a part of a game step: the new speed, from the old one and
// the game's; the place it moves to, from the game's, the place, the old speed and the new one; what the end of the
// line cut off the move, as a speed. At a whole game step each returns the game's own bits.
// doc: docs/dev/reference/frame-pipeline.md#movements-by-the-step
uint32_t step_rate_walk_speed(uint32_t old, uint32_t game);
uint32_t step_rate_walk_place(uint32_t game, uint32_t place, uint32_t old, uint32_t speed);
uint32_t step_rate_walk_cut(uint32_t cut, uint32_t old, uint32_t speed);
// Generated code (STEP_SOUND_SITES), the pass of the game's sound: its counts (delays and fades) move while
// rt_sound_tick is not 0. step_rate_sound_sent: the step's job asks for this pass (its thread, just before it);
// step_rate_sound_begin: a pass begins, under the game's lock. A pass the job asked for counts once a game step; one a
// load's or a movie's own loop asks for always counts, as no step begins there.
// doc: docs/dev/reference/audio.md#sounds-by-the-step
extern int rt_sound_tick;
void step_rate_sound_sent(void);
void step_rate_sound_begin(void);
// The application's focus (sdk/services/applet.c, any thread): out of it (the settings menu standing for HOME, a library
// applet in front) the game is paused or behind the applet, and its steps run at 60 whatever it stores.
// doc: docs/dev/reference/frame-pipeline.md#the-match-signal
void step_rate_focus(int in_focus);
int step_rate_in_focus(void);
// The end of the run: steps at 60 and above it, and the switches, in the log.
void step_rate_finish(void);
