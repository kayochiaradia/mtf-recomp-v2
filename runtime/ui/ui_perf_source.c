// The performance monitor's sources in a run (see ui_perf_source.h). doc: docs/dev/reference/perf-monitor.md#the-sources
#include "ui_perf_source.h"

#include "backend/gfx_perf.h"
#include "base/mem_account.h"
#include "base/step_rate.h"
#include "base/step_settings.h"
#include "platform/platform.h"
#include "services/net_match.h"

static int frames(PerfFrame *out, int cap) { return perf_frames_copy(out, cap); }
static int room(int *ping_ms, int *stalled) {
    NetMatch n;
    if (!net_match_now(&n)) return 0;
    *ping_ms = n.ping_ms, *stalled = n.stalled;
    return 1;
}
static float gpu_ms(uint64_t frame) { return gfx_perf()->frame_gpu_ms(frame); }
static uint64_t pipelines(void) { return gfx_perf()->pipelines_made(); }
static int counters(GfxPerfCounters *c) { return gfx_perf()->counters(c); }

// The PC's RAM (plat_process_memory_ex: Windows K32GetProcessMemoryInfo and GlobalMemoryStatusEx, Linux /proc): this
// process's private working set (Task Manager's "Memory"), the PC's physical memory in use (all of it less what is
// available) and its total.
static int ram(uint64_t *process, uint64_t *used, uint64_t *total) {
    PlatProcMem m;
    plat_process_memory_ex(&m);
    *process = m.private_ws, *total = m.ram_total, *used = m.ram_total > m.ram_free ? m.ram_total - m.ram_free : 0;
    return m.ram_total != 0;
}

// Pictures a second the game is asked for now: the frame rate cap's in a match (realtime may run it at fewer: the monitor
// says so by its colours), at most 60 elsewhere, where the game keeps its own steps.
static int pace(void) {
    int cap = step_settings_cap();
    return cap < STEP_RATE_NOMINAL || step_rate_in_match() ? cap : STEP_RATE_NOMINAL;
}

const UiPerfSource *ui_perf_source(void) {
    static const UiPerfSource s = {frames,          gpu_ms, pipelines, counters, ma_gpu_memory, ram,
                                   plat_process_cpu_ns, plat_cpu_count, pace, room};
    return &s;
}
