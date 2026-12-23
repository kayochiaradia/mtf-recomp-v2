// The pad states the game reads, recorded or given back by step (MTF_DIAG_PAD_RECORD, MTF_DIAG_PAD_REPLAY), and the
// count of reads for the step log: the runs of frame-pipeline.md#runs-of-steps-without-a-picture give a match the same
// inputs whatever its pictures.
// doc: docs/dev/reference/frame-pipeline.md#diagnostics-of-steps-without-a-picture
#pragma once
#include <stdint.h>

// Reads both variables and opens their files (the diagnostic's start, the game's main thread). Returns 1 when either
// is on.
int pad_trace_init(void);
// From here the reads are counted (and recorded or given back): the diagnostic is on.
void pad_trace_enable(void);
// A pad state the game read (40 bytes of nn::hid::Npad*State, with --frame-link 1, which installs the readers'
// wrappers), during step `step`: recorded, or the recorded state of the same step and order given back. Any thread.
void pad_trace_read(void *state, int style, uint32_t pad, uint64_t step);
uint32_t pad_trace_reads_take(void);   // the reads since the last call (the step log's column)
void pad_trace_flush(uint64_t step);   // the record written out every 256 steps
void pad_trace_finish(void);           // the record closed and the replay's counts in the log
