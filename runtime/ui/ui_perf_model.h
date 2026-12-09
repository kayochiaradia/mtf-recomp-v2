// The performance monitor's model: the numbers it shows, made from its sources (UiPerfSource: the frame ring, the
// back end's GPU time and pipelines, the memory and CPU accounts) at paces a reader can follow. It reads nothing but
// its sources, so the self-tests give it fixed ones. doc: docs/dev/reference/perf-monitor.md#what-each-number-means
#pragma once
#include <stdint.h>

#include "base/perf_frames.h"

typedef enum { UI_PERF_OFF, UI_PERF_FPS, UI_PERF_FRAMETIME, UI_PERF_GRAPH, UI_PERF_FULL, UI_PERF_MODES } UiPerfMode;
typedef enum { UI_PERF_TOP_LEFT, UI_PERF_TOP_RIGHT, UI_PERF_BOTTOM_LEFT, UI_PERF_BOTTOM_RIGHT } UiPerfCorner;
// The perf-monitor and perf-position settings' values; anything else is off / top-right (the table checks them).
UiPerfMode ui_perf_mode_of(const char *value);
const char *ui_perf_mode_name(UiPerfMode m);
UiPerfCorner ui_perf_corner_of(const char *value);
const char *ui_perf_corner_name(UiPerfCorner c);

#define UI_PERF_TARGET_MS 16.6667f   // the console's 60 Hz display: one frame per slot
#define UI_PERF_GRAPH_S 4.0f         // the graph's width in seconds
enum { UI_PERF_THREADS = 3, UI_PERF_BARS = 1024, UI_PERF_TICKS = 64, UI_PERF_MAX_THREADS = 512 };

typedef struct {
    uint32_t id;
    uint64_t cpu_ns;   // CPU time so far (cpu_account's rule)
    char name[40];     // the game's name for its thread, the runtime's name for its own, "" for others
} UiPerfThread;

// Where the numbers come from: ui_perf_source() in a run (ui_perf_source.c), fixed ones in the self-tests.
typedef struct UiPerfSource {
    int (*frames)(PerfFrame *out, int cap);                         // perf_frames_copy
    float (*gpu_ms)(uint64_t frame);                                 // GfxPerf.frame_gpu_ms (< 0: not measured)
    uint64_t (*pipelines)(void);                                     // GfxPerf.pipelines_made
    int (*gpu_memory)(uint64_t *used, uint64_t *budget);             // ma_gpu_memory (0: not told)
    int (*ram)(uint64_t *game, uint64_t *used, uint64_t *total);     // 0: not told
    int (*threads)(UiPerfThread *out, int cap);                      // -1: the system does not list them
    uint32_t (*cpus)(void);                                          // logical processors
} UiPerfSource;

typedef struct {
    float x0, x1;          // seconds before now where the frame's bar starts (its previous present) and ends
    float ms, gpu_ms;      // the frame's time; its GPU time (< 0: none)
} UiPerfBar;

typedef struct {
    char name[40];
    float pct;             // of one processor
} UiPerfShare;

// What the view draws. The texts change four times a second, the graph at every update, the full mode's machine
// lines twice a second.
typedef struct UiPerfStats {
    int frames;                    // frames in the last half second (0 with have: the game shows none now)
    int have;                      // a frame was presented since the monitor was shown
    float fps, frame_ms;           // over the last half second (frame_ms: the wait so far when none came)
    float low1_ms, low01_ms;       // the 99th and 99.9th percentile frame times of the last 30 s; < 0: too few
    float gpu_ms;                  // the mean GPU time of the half second's frames that have one; < 0: none
    float thread_ms;               // the presenting thread's mean CPU per frame; < 0: not one thread
    float cores;                   // the process's CPU time per second of the half second, in processors
    int nbars;                     // the last four seconds' frames, oldest first
    UiPerfBar bars[UI_PERF_BARS];
    float top_ms;                  // the graph's scale: its top
    int nticks;                    // when pipelines were made (seconds before now), the last four seconds
    float ticks[UI_PERF_TICKS];
    int sampled;                   // the lines below were sampled (full mode)
    uint64_t pipes_total;
    uint32_t pipes_recent;         // made in the last four seconds
    int ram_known, vram_known;
    uint64_t ram_game, ram_used, ram_total, vram_used, vram_budget;
    int nthreads;                  // the busiest threads of the last half second
    UiPerfShare threads[UI_PERF_THREADS];
    uint32_t cpus;
    // given by the caller: the window, the V-Sync setting, the build, the GPU
    uint32_t win_w, win_h;
    int vsync;
    const char *version, *gpu;
} UiPerfStats;

typedef struct UiPerfModel {
    PerfFrame *frames;             // PERF_FRAMES: the ring's copy
    float *sorted;                 // PERF_FRAMES: frame times sorted for the percentiles
    UiPerfThread *prev, *cur;      // UI_PERF_MAX_THREADS each: the last thread sample and the new one
    int nprev, have_texts, have_slow;
    uint64_t prev_at, texts_at, slow_at;
    struct { uint64_t at, made; } pipes[256];   // pipeline counts sampled at each full-mode update (a ring)
    int npipes, pipes_head;
    uint64_t tick_at[UI_PERF_TICKS];            // when a sample saw new pipelines (a ring)
    int nticks_all, ticks_head;
    UiPerfStats s;
} UiPerfModel;

int ui_perf_model_init(UiPerfModel *m);   // 0: out of memory
void ui_perf_model_free(UiPerfModel *m);
void ui_perf_model_reset(UiPerfModel *m);   // shown again: no texts, samples or ticks kept
// Brings m->s up to date at `now` (plat_now_ns's clock) for `mode`: the graph every call, the texts when a quarter of a
// second passed, the full mode's lines when half a second passed.
void ui_perf_model_update(UiPerfModel *m, const UiPerfSource *src, UiPerfMode mode, uint64_t now);
