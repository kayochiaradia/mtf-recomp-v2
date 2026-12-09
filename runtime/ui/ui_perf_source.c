// The performance monitor's sources in a run (see ui_perf_source.h). doc: docs/dev/reference/perf-monitor.md#the-sources
#include "ui_perf_source.h"

#include <stdio.h>
#include <string.h>

#include "backend/gfx_perf.h"
#include "base/cpu_account.h"
#include "base/mem_account.h"
#include "platform/platform.h"

static int frames(PerfFrame *out, int cap) { return perf_frames_copy(out, cap); }
static float gpu_ms(uint64_t frame) { return gfx_perf()->frame_gpu_ms(frame); }
static uint64_t pipelines(void) { return gfx_perf()->pipelines_made(); }
static uint32_t cpus(void) { return plat_cpu_count(); }

// The game's RAM: its private bytes in RAM now (the private commit where the system does not say), and the PC's.
static int ram(uint64_t *game, uint64_t *used, uint64_t *total) {
    PlatProcMem m;
    plat_process_memory_ex(&m);
    *game = m.private_ws ? m.private_ws : m.commit;
    *total = m.ram_total, *used = m.ram_total > m.ram_free ? m.ram_total - m.ram_free : 0;
    return m.ram_total != 0;
}

// A short name for a thread: the runtime's name for its own threads, the game's for a guest thread (from the
// account's namer: "game thread 0x51 'MainThread' prio 40: ..." gives MainThread), "" for the others. A guest
// thread's label is asked once (the namer takes the kernel's lock).
static struct { uint32_t id; char name[40]; } g_names[UI_PERF_MAX_THREADS];
static int g_nnames;

static void guest_name(uint32_t id, char *out, size_t n) {
    for (int i = 0; i < g_nnames; i++)
        if (g_names[i].id == id) {
            snprintf(out, n, "%s", g_names[i].name);
            return;
        }
    char label[256];
    out[0] = 0;
    if (ca_label(id, label, sizeof label)) {
        const char *q = strchr(label, '\''), *e = q ? strchr(q + 1, '\'') : NULL;
        const char *cut = strstr(label, " prio");
        if (q && e) snprintf(out, n, "%.*s", (int)(e - q - 1), q + 1);
        else snprintf(out, n, "%.*s", cut ? (int)(cut - label) : (int)strlen(label), label);
    }
    if (g_nnames < UI_PERF_MAX_THREADS) {
        g_names[g_nnames].id = id;
        snprintf(g_names[g_nnames++].name, sizeof g_names[0].name, "%s", out);
    }
}

static int threads(UiPerfThread *out, int cap) {
    static PlatThreadInfo t[UI_PERF_MAX_THREADS];
    int n = plat_threads_list(t, cap < UI_PERF_MAX_THREADS ? cap : UI_PERF_MAX_THREADS), k = 0;
    if (n < 0) return -1;
    for (int i = 0; i < n; i++) {
        if (!t[i].alive) continue;
        UiPerfThread *o = &out[k++];
        o->id = t[i].id, o->cpu_ns = ca_thread_cpu(&t[i]);
        if (t[i].name[0] && strncmp(t[i].name, "guest-", 6)) snprintf(o->name, sizeof o->name, "%s", t[i].name);
        else guest_name(t[i].id, o->name, sizeof o->name);
    }
    return k;
}

const UiPerfSource *ui_perf_source(void) {
    static const UiPerfSource s = {frames, gpu_ms, pipelines, ma_gpu_memory, ram, threads, cpus};
    return &s;
}
