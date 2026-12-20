// The diagnostic of steps without a picture (MTF_DIAG_* variables, all off by default): a forced pattern, a made-up
// cost of each picture, a log of the steps, the pad states recorded and given back by step, a one-time guest write.
// doc: docs/dev/reference/frame-pipeline.md#diagnostics-of-steps-without-a-picture
#pragma once
#include <stdint.h>

// A step began (draw_skip_point): -1 to keep the step's decision, 0 or 1 to force it (MTF_DIAG_DRAW_SKIP).
int draw_skip_diag_step(uint64_t step);
// The step's decision is made: its row of the step log.
void draw_skip_diag_decided(uint64_t step, int pictured, int interval, uint64_t debt_ns, uint64_t busy_ns);
// The game presented a picture: the made-up cost sleeps here.
void draw_skip_diag_cost(uint64_t step);
// The present interval the game asked for, or the forced one (MTF_DIAG_PRESENT_INTERVAL).
int draw_skip_diag_interval(int interval, uint64_t step);
// A pad state the game read (40 bytes of nn::hid::Npad*State, with --frame-link 1): recorded or given back by step.
void draw_skip_diag_pad(void *state, int style, uint32_t pad, uint64_t step);
// The end of the run: the files closed and the counts in the log.
void draw_skip_diag_finish(void);
