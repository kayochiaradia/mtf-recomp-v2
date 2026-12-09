// The CPU account. doc: docs/dev/reference/memory-budget.md#cpu-time
#include "cpu_account.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "log.h"
#include "platform/platform.h"

enum { MAX_SITES = 32, MAX_THREADS = 1024 };
static struct { char name[56]; uint64_t wakes, idle; } g_sites[MAX_SITES + 1];
static int g_nsites;
static PlatMutex g_lock = PLAT_MUTEX_INIT;
static int (*g_namer)(uint32_t, char *, size_t);
static uint64_t g_t0;

CaSite ca_site(const char *name) {
    plat_mutex_lock(&g_lock);
    if (!g_t0) g_t0 = plat_now_ns();
    int s = 0;
    for (int i = 1; i <= g_nsites && !s; i++)
        if (!strcmp(g_sites[i].name, name)) s = i;
    if (!s && g_nsites < MAX_SITES) {
        s = ++g_nsites;
        memset(&g_sites[s], 0, sizeof g_sites[s]);
        snprintf(g_sites[s].name, sizeof g_sites[s].name, "%s", name);
    }
    plat_mutex_unlock(&g_lock);
    return s;
}

void ca_wake(CaSite s, int had_work) {
    if (s <= 0 || s > MAX_SITES) return;
    __atomic_add_fetch(&g_sites[s].wakes, 1, __ATOMIC_RELAXED);
    if (!had_work) __atomic_add_fetch(&g_sites[s].idle, 1, __ATOMIC_RELAXED);
}

void ca_counts(CaSite s, uint64_t *wakes, uint64_t *idle) {
    *wakes = s > 0 && s <= MAX_SITES ? g_sites[s].wakes : 0;
    *idle = s > 0 && s <= MAX_SITES ? g_sites[s].idle : 0;
}

void ca_namer(int (*fn)(uint32_t, char *, size_t)) { __atomic_store_n(&g_namer, fn, __ATOMIC_RELEASE); }

int ca_label(uint32_t os_id, char *out, size_t n) {
    int (*fn)(uint32_t, char *, size_t) = __atomic_load_n(&g_namer, __ATOMIC_ACQUIRE);
    if (n) out[0] = 0;
    return fn && n && fn(os_id, out, n);
}

void ca_reset(void) {
    plat_mutex_lock(&g_lock);
    g_nsites = 0, g_t0 = 0;
    __atomic_store_n(&g_namer, NULL, __ATOMIC_RELEASE);
    plat_mutex_unlock(&g_lock);
}

// A thread's CPU time: by the processor's cycle counter where the system has it (platform.h: the tick-sampled user
// and kernel times overcharge a thread that wakes in step with the clock), else user + kernel.
static uint64_t cpu_of(const PlatThreadInfo *t) { return t->run_ns ? t->run_ns : t->user_ns + t->kernel_ns; }
uint64_t ca_thread_cpu(const PlatThreadInfo *t) { return cpu_of(t); }

static int by_cpu(const void *a, const void *b) {
    const PlatThreadInfo *x = a, *y = b;
    uint64_t p = cpu_of(x), q = cpu_of(y);
    return (p < q) - (p > q);
}

void ca_report(void) {
    PlatThreadInfo *t = calloc(MAX_THREADS, sizeof *t);
    if (!t) return;
    int n = plat_threads_list(t, MAX_THREADS);
    if (n < 0) {
        rt_log("cpu account: this system does not list the process's threads");
        free(t);
        return;
    }
    qsort(t, (size_t)n, sizeof *t, by_cpu);
    char path[1200];
    snprintf(path, sizeof path, "%s", log_path());
    char *dot = strrchr(path, '.');
    snprintf(dot ? dot : path + strlen(path), 32, "-cpu.tsv");
    FILE *f = *log_path() ? fopen(path, "w") : NULL;
    if (f) fprintf(f, "thread\tos_id\talive\tcpu_s\tuser_s\tkernel_s\tlabel\n");
    uint64_t sum = 0, proc = plat_process_cpu_ns(), small = 0;
    double wall = g_t0 ? (double)(plat_now_ns() - g_t0) / 1e9 : 0;
    int nsmall = 0;
    rt_log("cpu account: CPU time by host thread, seconds (in brackets the system's tick-sampled user + kernel), %d "
           "threads; the process used %.2f s by the tick-sampled count", n, (double)proc / 1e9);
    for (int i = 0; i < n; i++) {
        uint64_t cpu = cpu_of(&t[i]);
        char label[200] = "";
        ca_label(t[i].id, label, sizeof label);
        sum += cpu;
        if (f)
            fprintf(f, "%s\t%u\t%d\t%.3f\t%.3f\t%.3f\t%s\n", t[i].name[0] ? t[i].name : "(not the runtime's)", t[i].id,
                    t[i].alive, (double)cpu / 1e9, (double)t[i].user_ns / 1e9, (double)t[i].kernel_ns / 1e9, label);
        if (cpu < 50000000ull) {   // under 0.05 s: summed in one line
            small += cpu, nsmall++;
            continue;
        }
        rt_log("cpu account:   %-22s %8.2f (%6.2f + %6.2f)%s %s", t[i].name[0] ? t[i].name : "(not the runtime's)",
               (double)cpu / 1e9, (double)t[i].user_ns / 1e9, (double)t[i].kernel_ns / 1e9, t[i].alive ? "" : " ended",
               label);
    }
    if (nsmall) rt_log("cpu account:   %d threads under 0.05 s each %8.2f", nsmall, (double)small / 1e9);
    rt_log("cpu account:   sum of the threads %.2f s; not listed %.2f s (threads of a library or driver that ended)",
           (double)sum / 1e9, proc > sum ? (double)(proc - sum) / 1e9 : 0.0);
    if (f) fclose(f);
    for (int i = 1; i <= g_nsites; i++)
        rt_log("cpu account: wait '%s': %llu wake-ups, %llu with nothing to do%s", g_sites[i].name,
               (unsigned long long)g_sites[i].wakes, (unsigned long long)g_sites[i].idle,
               wall > 0 && g_sites[i].idle ? "" : "");
    free(t);
}
