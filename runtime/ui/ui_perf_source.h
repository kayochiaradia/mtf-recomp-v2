// The performance monitor's sources in a run: each number read from the module that owns it, through its read-only
// getter. doc: docs/dev/reference/perf-monitor.md#the-sources
#pragma once
#include "ui_perf_model.h"

// The frame ring (core/base/perf_frames.h), the back end's GPU time, pipelines and counters (gfx/backend/gfx_perf.h),
// the GPU memory (mem_account's heaps: the host's VK_EXT_memory_budget), the PC's RAM, this process's CPU time and the
// PC's logical processors (platform/platform.h). Every figure the host's, none the console's. Any thread; the menu's
// reads it.
const UiPerfSource *ui_perf_source(void);
