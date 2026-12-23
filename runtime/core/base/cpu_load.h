// The log's `cpu:` line, once a minute: how busy the PC is, how much of it is the game, the core's clock and the game's
// busiest threads. doc: docs/dev/reference/memory-budget.md#the-load-line
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "platform/platform.h"

// One sample: the threads so far, the process's CPU time and the PC's (busy and total, all processors summed).
typedef struct {
    PlatThreadInfo *threads;
    int n;
    uint64_t at_ns, process_ns, busy_ns, total_ns;
} CpuLoadSample;

// The line between two samples; ghz 0: not measured. total_ns that did not move: the system does not say its load.
void cpu_load_line(char *out, size_t cap, const CpuLoadSample *a, const CpuLoadSample *b, uint32_t processors,
                   double ghz);
void cpu_load_start(void);   // the line every 60 s, on a thread of its own that sleeps in between
