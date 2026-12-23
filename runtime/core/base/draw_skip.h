// Steps without a picture: whether a step of the game shows a picture, and where a present ends a step's "no picture".
// The settings are step_settings.h's, the runtime's limiter for game-speed = realtime step_limiter.h's.
// doc: docs/dev/reference/frame-pipeline.md#steps-without-a-picture
#pragma once
#include <stdint.h>

// 1 while the current step shows no picture. Written by draw_skip_point on the game's main thread; read by the game's
// generated code (recomp/versions.py DRAW_SKIP_SITES: the present stretch of the frame's end). The runtime's modules
// read it through draw_skip_now.
extern int rt_draw_skip;

// Generated code: the game's frame function, once a step, between the wait for the step before's submit jobs and the
// start of this step's: the step's decision.
void draw_skip_point(void);
// The game's current step (1 the first, 0 before it): what a submission made now belongs to. Any thread.
uint64_t draw_skip_step(void);
// 1 while the current step shows no picture (rt_draw_skip): the queue tags the step's submissions with it
// (frame-pipeline.md#light-replay). Any thread.
int draw_skip_now(void);
// The game presents a picture (nvn_window.c) with the interval it asked for: the interval to use (the diagnostic may
// force one). A present in a step without a picture (one the step's bypass does not cover) ends that step's "no
// picture" and is counted for the log (frame-pipeline.md#the-scope-of-no-picture).
int draw_skip_presented(int interval);
// The steps without a picture right before the current one (0: the step before showed one, or the current step has
// presented already): a present after them is shown when it is ready (nvn_window.c,
// frame-pipeline.md#pacing-after-steps-without-a-picture). A step whose "no picture" a present ended counts as one
// with a picture.
int draw_skip_unpictured_before(void);
// The end of the run: the counts in the log.
void draw_skip_finish(void);
