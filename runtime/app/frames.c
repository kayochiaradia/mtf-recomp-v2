// The run's frame log and its bounds: one line per presented frame, and the end of a bounded run (--frames,
// --seconds). doc: docs/dev/reference/frame-pipeline.md#measuring-a-run
//
// <log>-frames.tsv: the frame, when the console's display shows it, when it was presented (host time from the run's
// start), the CPU time the presenting thread used since its previous present, the whole process's CPU time since the
// previous present, and the process's memory every 60 frames. The summary goes to the log at the end.
#include "frames.h"

#include <stdio.h>
#include <string.h>

#include "base/cfg.h"
#include "base/log.h"
#include "base/perf_frames.h"
#include "base/prof.h"
#include "kernel/kernel.h"
#include "platform/platform.h"

static FILE *g_tsv;
static uint64_t g_start, g_last_wall, g_last_cpu, g_last_proc, g_limit_frames, g_limit_ns;
static uint64_t g_frames, g_cpu_sum, g_cpu_max, g_gap_sum, g_gap_max, g_over_period;
static uint64_t g_mem_peak;
static RtThread *g_presenter;   // the guest thread of the last present (its CPU time is per thread)
static uint64_t g_last_run;     // the monitor's clock of that thread at its last present while shown; 0: none

// The presenting thread's time for the monitor's ring (perf-monitor.md#the-frame-ring), only while it is shown: by the
// cycle counter, as plat_thread_cpu_ns moves in whole 15.6 ms ticks on Windows (most frames would read 0).
// PERF_NO_CPU when not known: the first frame shown, or another thread presented the previous one.
static uint64_t monitor_cpu(RtThread *self) {
    uint64_t run = perf_frames_on() ? plat_thread_run_ns() : 0;
    uint64_t d = run && g_last_run && g_presenter == self && run >= g_last_run ? run - g_last_run : PERF_NO_CPU;
    g_last_run = run;
    return d;
}

void frames_start(void) {
    g_start = plat_now_ns();
    g_limit_frames = (uint64_t)cfg_int("frames");
    g_limit_ns = (uint64_t)cfg_int("seconds") * 1000000000ull;
    char path[1200];
    snprintf(path, sizeof path, "%s", log_path());
    char *dot = strrchr(path, '.');
    snprintf(dot ? dot : path + strlen(path), 32, "-frames.tsv");
    if ((g_tsv = fopen(path, "w")))
        fprintf(g_tsv, "frame\tdisplay_ms\tpresent_ms\tthread_cpu_ms\tprocess_cpu_ms\tmemory_mib\n");
}

static void note_memory(uint64_t frame, char *out, size_t n) {
    uint64_t now, peak;
    out[0] = 0;
    if (frame % 60) return;
    plat_process_memory(&now, &peak);
    if (peak > g_mem_peak) g_mem_peak = peak;
    snprintf(out, n, "%.1f", (double)now / (1 << 20));
}

void frames_on_present(uint64_t frames, uint64_t display_ns) {
    uint64_t wall = plat_now_ns() - g_start, cpu = plat_thread_cpu_ns(), proc = plat_process_cpu_ns();
    RtThread *self = kern_self();
    uint64_t dcpu = g_presenter == self && g_frames ? cpu - g_last_cpu : 0, dproc = g_frames ? proc - g_last_proc : 0;
    uint64_t gap = g_frames ? wall - g_last_wall : 0;
    prof_frame(frames);
    perf_frames_push(frames, g_start + wall, gap, monitor_cpu(self), dproc);   // the on-screen monitor's ring
    g_frames = frames, g_presenter = self, g_last_cpu = cpu, g_last_proc = proc, g_last_wall = wall;
    g_cpu_sum += dcpu, g_gap_sum += gap;
    if (dcpu > g_cpu_max) g_cpu_max = dcpu;
    if (gap > g_gap_max) g_gap_max = gap;
    if (gap > 17000000) g_over_period++;
    char mem[32];
    note_memory(frames, mem, sizeof mem);
    if (g_tsv)
        fprintf(g_tsv, "%llu\t%.3f\t%.3f\t%.3f\t%.3f\t%s\n", (unsigned long long)frames, display_ns / 1e6, wall / 1e6,
                dcpu / 1e6, dproc / 1e6, mem);
    if ((g_limit_frames && frames >= g_limit_frames) || (g_limit_ns && wall >= g_limit_ns))
        kern_exit_process(0, g_limit_frames && frames >= g_limit_frames ? "--frames reached" : "--seconds reached");
}

void frames_report(void) {
    if (g_tsv) fclose(g_tsv), g_tsv = NULL;
    uint64_t now, peak;
    plat_process_memory(&now, &peak);
    if (peak > g_mem_peak) g_mem_peak = peak;
    double n = g_frames > 1 ? (double)(g_frames - 1) : 1;
    rt_log("frames: %llu presented in %.2f s; between presents avg %.2f ms, max %.2f ms, %llu over 17 ms; presenting "
           "thread CPU avg %.2f ms, max %.2f ms a frame; process CPU %.2f s; memory now %.0f MiB, peak %.0f MiB",
           (unsigned long long)g_frames, (plat_now_ns() - g_start) / 1e9, g_gap_sum / n / 1e6, g_gap_max / 1e6,
           (unsigned long long)g_over_period, g_cpu_sum / n / 1e6, g_cpu_max / 1e6, plat_process_cpu_ns() / 1e9,
           (double)now / (1 << 20), (double)g_mem_peak / (1 << 20));
}
