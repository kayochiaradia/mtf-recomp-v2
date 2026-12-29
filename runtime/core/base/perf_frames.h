// The last frames' times for the on-screen performance monitor: one ring, written by the game's present (one writer at
// a time: the presents are serialised), read by the monitor's thread without a lock. While the monitor is hidden a
// present costs one flag read here and records nothing. doc: docs/dev/reference/perf-monitor.md#the-frame-ring
#pragma once
#include <stdint.h>

#include "frame_parts.h"

// About 68 s of frames at 60 a second: the lows' 30 s window fits with room for faster rates.
enum { PERF_FRAMES = 4096 };
// A frame's thread time not known: the first frame shown, or the previous present was another thread's.
#define PERF_NO_CPU UINT64_MAX

typedef struct {
    uint64_t frame;     // the present's number (nvn_window_frames: the GPU-time ring's frame number too)
    uint64_t at_ns;     // when it was presented, plat_now_ns
    uint64_t gap_ns;    // since the previous present (0 for the run's first)
    uint64_t cpu_ns;    // CPU time the presenting thread used since its previous present, or PERF_NO_CPU
    uint64_t proc_ns;   // CPU time the whole process used since the previous present
    FrameParts parts;   // where the gap went (all zero: not measured, below the Breakdown)
} PerfFrame;

// The monitor shown (1) or hidden (0). Shown again, it starts empty: the frames of an earlier showing are not returned.
void perf_frames_enable(int on);
int perf_frames_on(void);
// One present (app/frames.c, on the presenting thread).
void perf_frames_push(uint64_t frame, uint64_t at_ns, uint64_t gap_ns, uint64_t cpu_ns, uint64_t proc_ns,
                      const FrameParts *parts);   // NULL: not measured
// The frames recorded since the monitor was last shown, oldest first: the newest `cap` of them (any thread; a frame
// the writer overwrote during the copy is left out). Returns how many were written.
int perf_frames_copy(PerfFrame *out, int cap);
// For the end-of-run log: frames recorded while shown, and presents while hidden (each cost one flag read).
void perf_frames_counts(uint64_t *recorded, uint64_t *hidden);
void perf_frames_reset(void);   // the self-tests: everything forgotten, hidden
