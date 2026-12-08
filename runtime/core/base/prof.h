// The sampling profiler: with --prof on, a thread of its own samples every other thread of the process each
// --prof-interval (platform.h: plat_sampler_round) and writes each call chain, with the thread, the time and the frame
// the game was making, to <log>-prof.bin; tools/perf/prof_report.py names the addresses afterwards. Off (the default):
// no thread exists and prof_frame tests one flag per present. doc: docs/dev/reference/profiler.md
#pragma once
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint32_t interval_us;      // between rounds
    uint64_t frame_lo, frame_hi;   // sample only while the game makes frames lo..hi-1; hi 0: every frame
    uint64_t slow_ns;          // keep only frames at least this long between presents (and PROF_PRE_NS before); 0: all
    const char *path;          // the file written
} ProfConfig;

// From the run's options (prof, prof-interval, prof-frames, prof-slow) to <log>-prof.bin. 1 when the profiler runs;
// 0 when it is off or could not start (the log says why).
int prof_start(void);
// The same with a configuration of the caller's (the self-tests). 1 when it runs.
int prof_run(const ProfConfig *c);
// The game presented frame `frame` (frames.c, on the presenting thread): the windows count frames from here.
void prof_frame(uint64_t frame);
// Stops the sampler and completes the file (the end-of-run report, the self-tests). Nothing when it is off.
void prof_stop(void);
// Names a thread the kernel knows (kern_thread_label: the game's name for a guest thread, its priority), written to
// the file beside the system's name of each thread. fn returns 0 for a thread that is not its own.
void prof_namer(int (*fn)(uint32_t os_id, char *out, size_t n));
