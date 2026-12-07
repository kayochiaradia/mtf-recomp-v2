// The function-entry profiler (FN_ENTER in cpu.h). doc: docs/dev/reference/kernel.md#boot-report
#pragma once
#include <stdint.h>

#include "cpu.h"

typedef struct { uint64_t addr, count, first; } FnProfEntry;
void fnprof_enable(void);                  // allocates the table and sets g_fnprof
int fnprof_entries(FnProfEntry **out);     // every function entered, in first-entry order (malloc'd; free it)
