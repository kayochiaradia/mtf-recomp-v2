// Steps without a picture: whether a step of the game shows a picture, and the runtime's step clock that replaces the
// game's limiter for game-speed = realtime.
// doc: docs/dev/reference/frame-pipeline.md#steps-without-a-picture
#pragma once
#include <stdint.h>

// 1 while the current step shows no picture. Written by draw_skip_point on the game's main thread; read by the game's
// generated code (recomp/versions.py DRAW_SKIP_SITES: the present stretch of the frame's end) and by the queue, which
// tags the step's submissions (frame-pipeline.md#light-replay).
extern int rt_draw_skip;

// Generated code: the game's frame function, once a step, between the wait for the step before's submit jobs and the
// start of this step's: the step's decision.
void draw_skip_point(void);
// Generated code: the entry of the game's frame limiter (recomp/versions.py FRAME_LIMITERS), with the address of the
// int the limiter reads its steps a second from (set to the step's rate, step_rate.h). 1 when the runtime's step
// clock paced the step (game-speed = realtime): the game's limiter returns at once; 0: it runs.
int frame_limiter_step(void *rate_int);
// The composition root: game-speed and frame-rate-cap read and watched (both apply live).
void draw_skip_settings(void);
// The game's current step (1 the first, 0 before it): what a submission made now belongs to. Any thread.
uint64_t draw_skip_step(void);
// The game presents a picture (nvn_window.c) with the interval it asked for: the interval to use (the diagnostic may
// force one). A present in a step without a picture (one the step's bypass does not cover) ends that step's "no
// picture" and is counted for the log (frame-pipeline.md#the-scope-of-no-picture).
int draw_skip_presented(int interval);
// A pad state the game just read (ov_hid_trace.c, with --frame-link 1): the diagnostic's record or replay by step.
void draw_skip_pad_read(void *state, int style, uint32_t pad);
// The steps without a picture right before the current one (0: the step before showed one): a present after them is
// shown when it is ready (nvn_window.c, frame-pipeline.md#pacing-after-steps-without-a-picture).
int draw_skip_unpictured_before(void);
// The game waited ns for the display (AcquireTexture, nvn_window.c): left out of the step's busy time, which the policy
// reads as what the PC needs for a step (frame-pipeline.md#policy). Any thread.
void draw_skip_display_wait(uint64_t ns);
// Steps so far and how many of them showed no picture.
void draw_skip_counts(uint64_t *steps, uint64_t *skipped);
// The end of the run: the counts in the log.
void draw_skip_finish(void);
