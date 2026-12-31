// The performance monitor's model: the numbers it shows, made from its sources (UiPerfSource: the frame ring, the
// back end's GPU time, pipelines and counters, the host's GPU memory, RAM and CPU) at Longshot's paces: the rate every half second, the
// texts four times a second, the graph at every update, the Dev lines every half second. It reads nothing but its
// sources, so the self-tests give it fixed ones. doc: docs/dev/reference/perf-monitor.md#what-each-number-means
#pragma once
#include <stdint.h>

#include "backend/gfx_perf.h"
#include "base/perf_frames.h"

// The levels and corners in Longshot's order (perf-monitor and perf-position): F10 steps through the levels.
typedef enum {
    UI_PERF_OFF, UI_PERF_FPS, UI_PERF_FRAMETIME, UI_PERF_GRAPH, UI_PERF_BREAKDOWN, UI_PERF_DEV, UI_PERF_MODES
} UiPerfMode;
typedef enum { UI_PERF_TOP_RIGHT, UI_PERF_TOP_LEFT, UI_PERF_BOTTOM_RIGHT, UI_PERF_BOTTOM_LEFT, UI_PERF_CORNERS } UiPerfCorner;
#define UI_PERF_LEFT(c) (((c) & 1) != 0)     // bit 0: the left side
#define UI_PERF_BOTTOM(c) (((c) & 2) != 0)   // bit 1: the bottom
// The settings' values; anything else is off / top-right (the table checks them).
UiPerfMode ui_perf_mode_of(const char *value);
const char *ui_perf_mode_name(UiPerfMode m);
UiPerfCorner ui_perf_corner_of(const char *value);
const char *ui_perf_corner_name(UiPerfCorner c);

// The game's own pace, 60 pictures a second, where the source gives none. In a run the target is the rate the game is
// asked for now (UiPerfSource.pace: the frame rate cap's in a match, 60 at most elsewhere), or the PC display's with V-Sync on
// when that is slower (Longshot's rule): s->target_ms.
#define UI_PERF_GAME_HZ 60.0f
#define UI_PERF_TARGET_MS (1000.0f / UI_PERF_GAME_HZ)
#define UI_PERF_SLOT_NS 62500000ull  // a graph column: 62.5 ms, 64 of them in 4 s
enum {
    UI_PERF_COLS = 64,               // the graph's columns
    UI_PERF_KEEP = 68,               // kept: the one sliding out at the left, two waiting past the right edge, one filling
    UI_PERF_DEV_LINES = 13,          // VRAM, Textures, Draws, Dispatches, Passes, Skipped, Uploads, Pipelines,
    UI_PERF_DEV_WRITES = 8,          // Write-backs (Longshot's order), then the PC's RAM and CPU
    UI_PERF_DEV_RAM = 9,
    UI_PERF_DEV_CPU = 10,            // (the owner's: the machine's own figures, rows of their own under VRAM)
    UI_PERF_DEV_SLOTS = 11,          // the replay thread's waits for a picture slot, and its queue submissions
    UI_PERF_DEV_SUBMITS = 12,
};

// Where the numbers come from: ui_perf_source() in a run (ui_perf_source.c), fixed ones in the self-tests.
typedef struct UiPerfSource {
    int (*frames)(PerfFrame *out, int cap);                 // perf_frames_copy
    float (*gpu_ms)(uint64_t frame);                         // GfxPerf.frame_gpu_ms (< 0: not measured)
    uint64_t (*pipelines)(void);                             // GfxPerf.pipelines_made
    int (*counters)(GfxPerfCounters *c);                     // GfxPerf.counters (0: none)
    int (*gpu_memory)(uint64_t *used, uint64_t *budget);     // ma_gpu_memory: the host's VK_EXT_memory_budget (0: not told)
    // The PC's RAM: this process's private working set, the PC's physical memory in use and its total (0: not told)
    int (*ram)(uint64_t *process, uint64_t *used, uint64_t *total);
    uint64_t (*process_cpu_ns)(void);                        // this process's CPU time so far, all its threads
    uint32_t (*cpus)(void);                                  // the PC's logical processors
    int (*pace)(void);                                       // pictures a second the game is asked for now
    // A match played in a room (net_match.h): its ping (-1: none yet) and the steps of the last 64 that waited for the
    // other PC. 0: no such match.
    int (*room)(int *ping_ms, int *stalled);
} UiPerfSource;

// A graph column: the slowest frame presented in its 62.5 ms slot.
typedef struct {
    float age;          // slots from the column's start to now (the newest complete column: 1 to 2)
    float ms;           // its slowest frame's time; 0: no frame in it
    uint8_t spike;      // a red dot over it (decided once, when its first frame came)
    uint8_t marked;     // pipelines built or draws left out while it filled (a dot at the Breakdown)
    FrameParts parts;   // where that frame's time went (Breakdown and up; all zero: not measured)
} UiPerfCol;

// What the view draws.
typedef struct UiPerfStats {
    int shown;                     // a rate was measured and is above 0: Longshot shows nothing until then
    int rate;                      // frames presented a second over the last half second, held (Steady)
    uint32_t framegen;             // pictures frame generation shows for each of them (0: none): the number counts
                                   // those, and a line under it gives the game's own rate
    float fps;                     // that rate as measured (the colours' grade)
    int have_ms;                   // frames in the last half second: the frame time's row
    float frame_ms;                // their mean
    float low_ms;                  // the 1% low: the mean of the slowest 1% (at least one) of the last 10 s; < 0: none
    int room, ping_ms, stalled;    // a match in a room (UiPerfSource.room), read with the texts
    float target_ms;               // the pace the colours and the graph's dashed line compare with
    // Breakdown
    float gpu_ms;                  // the mean GPU time of the half second's frames that have one; < 0: none
    float neural_ms;               // DLSS 5's share of the GPU time; < 0: it does not run
    int have_parts;                // the half second has frames whose parts were measured: their means follow
    float part_ms[FRAME_PARTS], replay_ms[REPLAY_PARTS];   // frame_parts.h's
    float shown_ms;                // a picture's time from the game to the display; < 0: none
    uint32_t pipelines_built;        // pipelines built in the graph's 4 s
    uint32_t left_out;             // draws not drawn in those 4 s
    int counts_known;              // the back end keeps the draw counters (else "Draws left out" shows "-")
    // the graph (every update): the complete columns, oldest first
    int ncols;
    UiPerfCol cols[UI_PERF_KEEP];
    float top_ms;                  // the scale's top
    // Dev (every half second): the lines' values as Longshot formats them ("-": not measured, or no frame yet)
    char dev[UI_PERF_DEV_LINES][40];
    int vram_over;                 // the game uses more video memory than the driver allows it: VRAM in red
    char display[2][128];          // the footer's display lines: its name and refresh, then VRR and the present mode
    char render[2][96];            // the footer's render lines ("" before the first picture)
    // the log's (perf-monitor.md#what-it-costs): the presenting thread's CPU a frame, the process's in processors
    float thread_ms, cores;
    // given by the caller: the footer's version, CPU, GPU and driver
    const char *version, *cpu, *gpu, *driver;
} UiPerfStats;

typedef struct {
    uint64_t at, pipes, skipped;   // an update's time and counts
} UiPerfSample;
typedef struct {
    uint64_t slot;                 // the slot's number + 1 (0: a free entry)
    uint8_t spike, marked;         // spike: 0 not decided yet, 1 no dot, 2 a dot
} UiPerfSlot;

typedef struct UiPerfModel {
    PerfFrame *frames;             // PERF_FRAMES: the ring's copy
    float *sorted;                 // PERF_FRAMES: frame times for the 1% low
    uint64_t rate_at;              // the last rate's reading (0: none yet: the next starts the first half second)
    int have_texts, have_dev;
    uint64_t texts_at, dev_at, last_frame;
    uint64_t parts_at;             // the last reading of the frame's parts (0: none yet), with its counters
    GfxPerfCounters parts_last;
    UiPerfSample samples[256];     // the counts at each update (a ring)
    int nsamples, samples_head;
    UiPerfSlot slots[UI_PERF_KEEP];   // the columns' dots, by slot number modulo UI_PERF_KEEP
    float top_ms;                  // the scale shown; a lower one waits 2 s
    uint64_t lower_since;
    GfxPerfCounters dev_last;      // the counters at the last Dev reading
    uint64_t dev_cpu_ns;           // and the process's CPU time
    UiPerfStats s;
} UiPerfModel;

int ui_perf_model_init(UiPerfModel *m);   // 0: out of memory
void ui_perf_model_free(UiPerfModel *m);
void ui_perf_model_reset(UiPerfModel *m);   // shown again: nothing kept
// Brings m->s up to date at `now` (plat_now_ns's clock) for `mode`.
void ui_perf_model_update(UiPerfModel *m, const UiPerfSource *src, UiPerfMode mode, uint64_t now);
// Longshot's rules, exposed for the self-tests: the number held between readings (it moves once the rate is 0.75
// past it); the colour grade of a rate against a target (0 green, 1 amber, 2 red); the graph's top for the usual
// (90th percentile) column; a processor's or GPU's name without its marks ("(R)", "(TM)", the clock, " Processor").
int ui_perf_steady(int shown, float rate);
int ui_perf_grade(float fps, float target_ms);
float ui_perf_graph_top(float target_ms, float typical_ms);
void ui_perf_hardware_name(char *out, unsigned long n, const char *raw, int cpu);
