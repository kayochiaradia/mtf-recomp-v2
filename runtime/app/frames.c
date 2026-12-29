// The run's frame log and its bounds: one line per presented frame, and the end of a bounded run (--frames,
// --seconds). doc: docs/dev/reference/frame-pipeline.md#measuring-a-run
//
// <log>-frames.tsv: the frame, when the console's display shows it, when it was presented (host time from the run's
// start), the CPU time the presenting thread used since its previous present, the whole process's CPU time since the
// previous present, the process's memory every 60 frames, and kernel waits completed between presents.
#include "frames.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "base/cfg.h"
#include "base/log.h"
#include "base/perf_frames.h"
#include "base/prof.h"
#include "kernel/kernel.h"
#include "kernel/wait_stats.h"
#include "platform/platform.h"

static FILE *g_tsv;
static FILE *g_grants;
static uint64_t g_start, g_last_wall, g_last_cpu, g_last_proc, g_limit_frames, g_limit_ns;
static uint64_t g_frames, g_cpu_sum, g_cpu_max, g_gap_sum, g_gap_max, g_over_period;
static uint64_t g_mem_peak;
static KernWaitStats g_last_waits;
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
    if ((g_tsv = fopen(path, "w"))) {
        uint64_t max_ns;
        kern_wait_stats_read(&g_last_waits, &max_ns);
        if (cfg_bool("wait-stats")) { // the game's kernel is initialized after frames_start
            snprintf(dot ? dot : path + strlen(path), 32, "-grants.tsv");
            g_grants = fopen(path, "w");
            if (g_grants) {
                fprintf(g_grants, "frame\ttid\tmutex\tgrant_ns\tlocked_ns\n");
                rt_log("frames: grant sample clock origin %" PRIu64 " ns (present_ms = monotonic time minus origin)", g_start);
            } else rt_log("frames: could not open grant sample log %s", path);
        }
        fprintf(g_tsv, "frame\tdisplay_ms\tpresent_ms\tthread_cpu_ms\tprocess_cpu_ms\tmemory_mib"
                       "\tmutex_sleeps\tmutex_handover_ms\tmutex_handover_max_ms\tkern_lock_contended\tkern_lock_wait_ms"
                       "\tcondvar_sleeps\taddress_sleeps\tsync_sleeps\tthread_sleeps"
                       "\tmutex_spin_handovers\tmutex_spin_timeouts\tmutex_spin_ms\tunlock_grants"
                       "\tmutex_request_to_grant_ms\tmutex_grant_to_lock_ms\tmutex_lock_to_core_ms\n");
    }
}

static void note_memory(uint64_t frame, char *out, size_t n) {
    uint64_t now, peak;
    out[0] = 0;
    if (frame % 60) return;
    plat_process_memory(&now, &peak);
    if (peak > g_mem_peak) g_mem_peak = peak;
    snprintf(out, n, "%.1f", (double)now / (1 << 20));
}

// doc: docs/dev/reference/threads.md#wait-counters
static const char *wait_columns(char *out, size_t cap) {
    KernWaitStats w;
    uint64_t max_ns;
    if (!kern_wait_stats_read(&w, &max_ns)) return "\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t";   // sixteen empty fields
    uint64_t sleeps[WK_COUNT];
    for (int k = 0; k < WK_COUNT; k++) sleeps[k] = w.sleeps[k] - g_last_waits.sleeps[k];
    snprintf(out, cap, "%" PRIu64 "\t%.6f\t%.6f\t%" PRIu64 "\t%.6f\t%" PRIu64 "\t%" PRIu64 "\t%" PRIu64 "\t%" PRIu64
                       "\t%" PRIu64 "\t%" PRIu64 "\t%.6f\t%" PRIu64 "\t%.6f\t%.6f\t%.6f",
             sleeps[WK_MUTEX], (w.handover_ns - g_last_waits.handover_ns) / 1e6, max_ns / 1e6,
             w.lock_contended - g_last_waits.lock_contended, (w.lock_wait_ns - g_last_waits.lock_wait_ns) / 1e6,
             sleeps[WK_CONDVAR], sleeps[WK_ARBITER], sleeps[WK_SYNC], sleeps[WK_SLEEP],
             w.spin_handovers - g_last_waits.spin_handovers, w.spin_timeouts - g_last_waits.spin_timeouts,
             (w.spin_ns - g_last_waits.spin_ns) / 1e6, w.unlock_grants - g_last_waits.unlock_grants,
             (w.request_to_grant_ns - g_last_waits.request_to_grant_ns) / 1e6,
             (w.grant_to_lock_ns - g_last_waits.grant_to_lock_ns) / 1e6,
             (w.lock_to_core_ns - g_last_waits.lock_to_core_ns) / 1e6);
    g_last_waits = w;
    return out;
}

void frames_on_present(uint64_t frames, uint64_t display_ns) {
    uint64_t wall = plat_now_ns() - g_start, cpu = plat_thread_cpu_ns(), proc = plat_process_cpu_ns();
    RtThread *self = kern_self();
    if (g_grants) {
        static KernGrantSample samples[KERN_GRANT_SAMPLES]; // the frame logger's batch, formatted after releasing G
        unsigned dropped;
        unsigned n = kern_grant_samples_take(samples, &dropped);
        for (unsigned i = 0; i < n; i++) {
            const KernGrantSample *s = &samples[i];
            fprintf(g_grants, "%" PRIu64 "\t%u\t%" PRIx64 "\t%" PRIu64 "\t%" PRIu64 "\n",
                    frames, s->tid, s->key, s->grant_ns, s->locked_ns);
        }
        if (dropped) rt_log("frames: %u grant samples exceeded the buffer at frame %" PRIu64, dropped, frames);
    }
    uint64_t dcpu = g_presenter == self && g_frames ? cpu - g_last_cpu : 0, dproc = g_frames ? proc - g_last_proc : 0;
    uint64_t gap = g_frames ? wall - g_last_wall : 0;
    prof_frame(frames);
    FrameParts parts;
    int split = frame_parts_present(gap, &parts);
    perf_frames_push(frames, g_start + wall, gap, monitor_cpu(self), dproc, split ? &parts : NULL);   // the on-screen monitor's ring
    g_frames = frames, g_presenter = self, g_last_cpu = cpu, g_last_proc = proc, g_last_wall = wall;
    g_cpu_sum += dcpu, g_gap_sum += gap;
    if (dcpu > g_cpu_max) g_cpu_max = dcpu;
    if (gap > g_gap_max) g_gap_max = gap;
    if (gap > 17000000) g_over_period++;
    char mem[32];
    note_memory(frames, mem, sizeof mem);
    if (g_tsv) {
        char waits[384];
        fprintf(g_tsv, "%" PRIu64 "\t%.3f\t%.3f\t%.3f\t%.3f\t%s\t%s\n", frames, display_ns / 1e6, wall / 1e6,
                dcpu / 1e6, dproc / 1e6, mem, wait_columns(waits, sizeof waits));
    }
    if ((g_limit_frames && frames >= g_limit_frames) || (g_limit_ns && wall >= g_limit_ns))
        kern_exit_process(0, g_limit_frames && frames >= g_limit_frames ? "--frames reached" : "--seconds reached");
}

// doc: docs/dev/reference/threads.md#wait-counters
static void report_waits(void) {
    static const char *const names[WK_COUNT] = {
        [WK_MUTEX] = "ArbitrateLock", [WK_CONDVAR] = "WaitProcessWideKeyAtomic", [WK_ARBITER] = "WaitForAddress",
        [WK_SYNC] = "WaitSynchronization", [WK_SLEEP] = "SleepThread",
    };
    KernWaitStats w;
    if (!kern_wait_stats_read(&w, NULL)) return;
    for (int k = 1; k < WK_COUNT; k++)
        rt_log("waits: %s %" PRIu64 " sleeps, %.6f ms asleep", names[k], w.sleeps[k], w.asleep_ns[k] / 1e6);
    rt_log("waits: mutex hand-overs %" PRIu64 ", %.6f ms total, %.6f ms max",
           w.handovers, w.handover_ns / 1e6, w.handover_max_ns / 1e6);
    rt_log("waits: mutex spin %" PRIu64 " hand-overs without sleep, %" PRIu64 " timeouts into sleep, %.6f ms polling",
           w.spin_handovers, w.spin_timeouts, w.spin_ns / 1e6);
    if (w.resuming_polls)
        rt_log("waits: mutex owner resuming, %" PRIu64 " polls, %" PRIu64 " grants without sleep",
               w.resuming_polls, w.resuming_grants);
    unsigned lower = 0;
    for (int i = 0; i < HANDOVER_BUCKETS - 1; i++) {
        unsigned upper = kern_handover_upper_us[i];
        rt_log("waits: mutex hand-over [%u, %u) us: %" PRIu64, lower, upper, w.histogram[i]);
        lower = upper;
    }
    rt_log("waits: mutex hand-over >= %u us: %" PRIu64, lower, w.histogram[HANDOVER_BUCKETS - 1]);
    rt_log("waits: kern_lock %" PRIu64 " contended, %.6f ms waiting", w.lock_contended, w.lock_wait_ns / 1e6);
}

void frames_report(void) {
    if (g_grants) fclose(g_grants), g_grants = NULL;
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
    report_waits();
}
