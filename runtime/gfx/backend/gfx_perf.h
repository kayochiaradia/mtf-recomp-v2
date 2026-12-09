// What a graphics back end measures for the on-screen performance monitor (runtime/ui/ui_perf*): the GPU's time per
// frame and the pipelines it made. A back end implements GfxPerf (the Strategy pattern, as GfxOverlay): Vulkan reads
// its timestamp ring and pipeline counters (gfx/vk/vk_gputime.c), the null one measures nothing. Read-only, from any
// thread, never blocking. Nothing here knows Vulkan or the menu. doc: docs/dev/reference/perf-monitor.md#the-sources
#pragma once
#include <stdint.h>

typedef struct GfxPerf {
    const char *name;
    // The GPU's time for the work of the frame presented as number `frame` (perf_frames.h's frame), milliseconds;
    // below 0 when it is not measured (no timestamps, not completed yet, or too old).
    float (*frame_gpu_ms)(uint64_t frame);
    // Pipelines (a shader set with its fixed state, compiled for the GPU) made since the start.
    uint64_t (*pipelines_made)(void);
} GfxPerf;

extern const GfxPerf gfx_null_perf;   // measures nothing: every GPU time below 0, no pipelines
// The back end's measurements: the null ones until the composition root sets the back end's.
const GfxPerf *gfx_perf(void);
void gfx_perf_set(const GfxPerf *p);
