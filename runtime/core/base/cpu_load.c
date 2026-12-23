// The log's `cpu:` line. The line, its grouping by name and the core clock's measure are mkw-recomp's (runtime/core/
// diag/cpuload.c, MIT, Copyright (c) 2026 Adrià; THIRD_PARTY_NOTICES.md), on this runtime's own thread list.
// doc: docs/dev/reference/memory-budget.md#the-load-line
#include "cpu_load.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cpu_account.h"
#include "log.h"

enum { MAX_THREADS = 1024, SHOWN = 6 };
#define EVERY_NS 60000000000ull

typedef struct { const char *name; uint64_t ns; int threads; } Group;
typedef struct { char *out; size_t cap, at; } Text;

static void add(Text *t, const char *fmt, ...) {
    if (t->at + 1 >= t->cap) return;
    va_list ap;
    va_start(ap, fmt);
    int w = vsnprintf(t->out + t->at, t->cap - t->at, fmt, ap);
    va_end(ap);
    t->at += w > 0 ? (size_t)w : 0;
    if (t->at >= t->cap) t->at = t->cap - 1;
}

static uint64_t before(const CpuLoadSample *a, const PlatThreadInfo *t) {
    for (int i = 0; i < a->n; i++)   // an id is used again once its thread ended: the same thread has the same name
        if (a->threads[i].id == t->id && !strcmp(a->threads[i].name, t->name)) {
            uint64_t ns = ca_thread_cpu(&a->threads[i]);
            return ns <= ca_thread_cpu(t) ? ns : 0;
        }
    return 0;
}

static int by_time(const void *a, const void *b) {
    uint64_t x = ((const Group *)a)->ns, y = ((const Group *)b)->ns;
    return (x < y) - (x > y);
}

// The busiest threads, those of one name together, in percent of one processor.
static void busiest(Text *t, const CpuLoadSample *a, const CpuLoadSample *b, double ns) {
    static Group g[MAX_THREADS];   // the line's thread alone; the game's threads have over a hundred names
    int n = 0;
    for (int i = 0; i < b->n && i < MAX_THREADS; i++) {
        const char *name = b->threads[i].name[0] ? b->threads[i].name : "(not the runtime's)";
        int k = 0;
        while (k < n && strcmp(g[k].name, name)) k++;
        if (k == n) g[n++] = (Group){name, 0, 0};
        g[k].ns += ca_thread_cpu(&b->threads[i]) - before(a, &b->threads[i]);
        g[k].threads++;
    }
    qsort(g, (size_t)n, sizeof *g, by_time);
    for (int k = 0; k < n && k < SHOWN && 100.0 * (double)g[k].ns >= ns; k++) {   // from 1 %
        add(t, "%s%s %.0f%%", k ? ", " : "", g[k].name, 100.0 * (double)g[k].ns / ns);
        if (g[k].threads > 1) add(t, " (%d)", g[k].threads);
    }
}

void cpu_load_line(char *out, size_t cap, const CpuLoadSample *a, const CpuLoadSample *b, uint32_t processors,
                   double ghz) {
    if (!cap) return;
    out[0] = 0;
    double ns = b->at_ns > a->at_ns ? (double)(b->at_ns - a->at_ns) : 1;
    double game = 100.0 * (double)(b->process_ns - a->process_ns) / (ns * (processors ? processors : 1));
    Text t = {out, cap, 0};
    add(&t, "cpu: %.0f s: ", ns / 1e9);
    if (b->total_ns > a->total_ns) {
        double pc = 100.0 * (double)(b->busy_ns - a->busy_ns) / (double)(b->total_ns - a->total_ns);
        add(&t, "the PC %.0f%% busy: this game %.0f%%, other programs %.0f%%", pc, game, pc > game ? pc - game : 0);
    } else {
        add(&t, "this game %.0f%%", game);
    }
    add(&t, " (of %u processors); ", processors);
    if (ghz > 0) add(&t, "core clock %.2f GHz; ", ghz);
    add(&t, "%d threads, the busiest in %% of one processor: ", b->n);
    busiest(&t, a, b, ns);
}

// The clock of the core this thread is on: a chain of multiplications, 3 cycles each on the x86-64 processors of the
// last decade. The best of 5 ms of short rounds, since a core coming out of idle, or a thread taken off it, reads low.
static double core_ghz(void) {
    enum { MULS = 20000 };
    uint64_t start = plat_now_ns(), best = ~0ull, x = 3;
    for (uint64_t t0 = start; t0 - start < 5000000;) {
        for (int i = 0; i < MULS; i++) {
            x *= x;
            __asm__ volatile("" : "+r"(x));
        }
        uint64_t t1 = plat_now_ns();
        if (t1 > t0 && t1 - t0 < best) best = t1 - t0;
        t0 = t1;
    }
    return best == ~0ull ? 0 : 3.0 * MULS / (double)best;
}

static void take(CpuLoadSample *s) {
    s->n = plat_threads_list(s->threads, MAX_THREADS);
    if (s->n < 0) s->n = 0;
    s->at_ns = plat_now_ns();
    s->process_ns = plat_process_cpu_ns();
    if (!plat_machine_cpu_ns(&s->busy_ns, &s->total_ns)) s->busy_ns = s->total_ns = 0;
}

static void load_main(void *arg) {
    (void)arg;
    CpuLoadSample s[2] = {{.threads = calloc(MAX_THREADS, sizeof(PlatThreadInfo))},
                          {.threads = calloc(MAX_THREADS, sizeof(PlatThreadInfo))}};
    if (!s[0].threads || !s[1].threads) {
        free(s[0].threads), free(s[1].threads);
        return;
    }
    take(&s[0]);
    for (int k = 0;; k ^= 1) {
        plat_sleep_ns(EVERY_NS);
        take(&s[k ^ 1]);
        char line[600];
        cpu_load_line(line, sizeof line, &s[k], &s[k ^ 1], plat_cpu_count(), core_ghz());
        rt_log("%s", line);
    }
}

void cpu_load_start(void) {
    PlatThread *t = plat_thread_start(load_main, NULL, 1 << 20, "cpu-load");
    if (t) plat_thread_detach(t);
}
