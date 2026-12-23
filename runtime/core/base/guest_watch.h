// Guest bytes watched in the step log (MTF_DIAG_WATCH) or dumped in binary every step (MTF_DIAG_DUMP): a census of the
// game's per-step counters for the next developer. Off unless set; the environment is read once.
// doc: docs/dev/reference/frame-pipeline.md#diagnostics-of-steps-without-a-picture
#pragma once
#include <stdint.h>
#include <stdio.h>

// Reads MTF_DIAG_WATCH and MTF_DIAG_DUMP (once, from the step log's thread). Returns 1 when the dump is on (the step
// log's own variable turns the watch's output on).
int guest_watch_init(void);
int guest_watch_items(void);           // the watched items (the diagnostic's start line)
void guest_watch_write(FILE *f);       // the watched items' bytes now, '|' between items, '-' for one not mapped
void guest_watch_dump(uint64_t step);  // one record of the dump when step is in its range
void guest_watch_finish(void);         // the dump's file closed
