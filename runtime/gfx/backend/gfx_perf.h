// What a graphics back end measures for the on-screen performance monitor (runtime/ui/ui_perf*): the GPU's time per
// frame, the pipelines it made and its own counters (the monitor's Dev level). A back end implements GfxPerf (the Strategy pattern, as GfxOverlay): Vulkan reads
// its timestamp ring and pipeline counters (gfx/vk/vk_gputime.c), the null one measures nothing. Read-only, from any
// thread, never blocking. Nothing here knows Vulkan or the menu. doc: docs/dev/reference/perf-monitor.md#the-sources
#pragma once
#include <stdint.h>

// The back end's counters (gfx_perf()->counters). Totals since the start unless said; read from another thread, each
// may be a moment older than the next.
typedef struct {
    uint64_t draws, dispatches, passes, skipped;   // recorded; skipped: draws not drawn (each reason logged)
    uint64_t textures, texture_bytes;              // held now
    uint64_t upload_bytes;                         // copied into textures from guest memory
    uint64_t write_back_bytes;                     // GPU-written guest memory copied back for the CPU
    uint32_t in_w, in_h, out_w, out_h;             // the game's last picture, and the size it was shown at (0: none)
    uint32_t refresh_hz;                           // the host display's refresh under the window (0: not told)
    uint32_t vsync;                                // 1 while presents wait for the display (V-Sync on, FIFO)
    uint64_t compute_skipped;                      // compute dispatches omitted
    int fxaa;                                      // the last picture went through the game's FXAA pass
    char display[128];                             // current output, mode refresh, VRR decision and present mode
    int smaa;                                      // SMAA preset on the composed frame (0..3)
    uint32_t framegen;                             // pictures shown per game frame by frame generation (0: none made)
    uint64_t record_ns;                            // the replay thread's work: the game's calls made the GPU's
    uint64_t game_wait_ns;                         // the game's threads waiting for the GPU
    uint64_t shown_ns, shown;                      // pictures' time from the game's present to the display's, and how many
    uint64_t slot_ns, submit_ns;                   // the replay thread's waits for a picture slot, and its queue submissions
    float neural_ms;                               // DLSS 5's share of the GPU time; < 0: it does not run
} GfxPerfCounters;

typedef struct GfxPerf {
    const char *name;
    // The GPU's time for the work of the frame presented as number `frame` (perf_frames.h's frame), milliseconds;
    // below 0 when it is not measured (no timestamps, not completed yet, or too old).
    float (*frame_gpu_ms)(uint64_t frame);
    // Pipelines (a shader set with its fixed state, compiled for the GPU) made since the start.
    uint64_t (*pipelines_made)(void);
    // The counters above; 0 when the back end keeps none.
    int (*counters)(GfxPerfCounters *c);
} GfxPerf;

extern const GfxPerf gfx_null_perf;   // measures nothing: every GPU time below 0, no pipelines, no counters
// The back end's measurements: the null ones until the composition root sets the back end's.
const GfxPerf *gfx_perf(void);
void gfx_perf_set(const GfxPerf *p);
