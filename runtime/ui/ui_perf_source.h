// The performance monitor's sources in a run: each number read from the module that owns it, through its read-only
// getter. doc: docs/dev/reference/perf-monitor.md#the-sources
#pragma once
#include "ui_perf_model.h"

// The frame ring (core/base/perf_frames.h), the back end's GPU time and pipelines (gfx/backend/gfx_perf.h), the GPU
// memory (mem_account's heaps), the threads' CPU time (cpu_account's rule and namer) and the platform's memory
// figures. Its thread names are cached: call it from one thread (the menu's).
const UiPerfSource *ui_perf_source(void);
