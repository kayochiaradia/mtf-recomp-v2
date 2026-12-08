// Self-tests of the sampling profiler: a thread busy in a known function is attributed to it, with its callers; a
// waiting thread is not stopped; the file holds the threads, chains, samples and frames; what profiling costs a busy
// thread. doc: docs/dev/reference/profiler.md#how-to-test-it
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/log.h"
#include "base/prof.h"
#include "platform/platform.h"
#include "selftest.h"

// The busy thread's three functions: each sample's chain should read spin_leaf, spin_mid, spin_top. Each is far
// smaller than SPAN bytes; the volatile store after each call keeps the call from becoming a jump (a tail call would
// leave the caller out of the chain).
#define SPAN 256u
static volatile uint64_t g_count, g_after;
static volatile int g_spin_stop, g_waiter_stop;
static volatile uint32_t g_spin_tid, g_waiter_tid;
static PlatMutex g_wait_lock = PLAT_MUTEX_INIT;
static PlatCond g_wait_cond = PLAT_COND_INIT;

__attribute__((noinline)) static void spin_leaf(void) {
    while (!g_spin_stop) g_count++;
}
__attribute__((noinline)) static void spin_mid(void) {
    spin_leaf();
    g_after++;
}
__attribute__((noinline)) static void spin_top(void *arg) {
    (void)arg;
    g_spin_tid = plat_thread_id();
    spin_mid();
    g_after++;
}

static void waiter(void *arg) {
    (void)arg;
    g_waiter_tid = plat_thread_id();
    plat_mutex_lock(&g_wait_lock);
    while (!g_waiter_stop) plat_cond_wait(&g_wait_cond, &g_wait_lock);
    plat_mutex_unlock(&g_wait_lock);
}

#define FN(f) ((uint64_t)(uintptr_t)(f))
static int in_fn(uint64_t pc, uint64_t fn) { return pc >= fn && pc < fn + SPAN; }

typedef struct { int busy, leaf, chain, waiter, waiter_idle; uint64_t cpu0, cpu1; } Counts;

static void count(void *ctx, const PlatSample *s) {
    Counts *n = ctx;
    if (s->id == g_spin_tid) {
        n->busy++;
        n->leaf += in_fn(s->pcs[0], FN(spin_leaf));
        n->chain += s->depth >= 3 && in_fn(s->pcs[0], FN(spin_leaf)) && in_fn(s->pcs[1], FN(spin_mid)) &&
                    in_fn(s->pcs[2], FN(spin_top));
    }
    if (s->id == g_waiter_tid) {
        if (!n->waiter) n->cpu0 = s->cpu_ns;
        n->cpu1 = s->cpu_ns;
        n->waiter++;
        n->waiter_idle += (s->flags & PLAT_SAMPLE_IDLE) != 0;
    }
}

static void start_threads(PlatThread **spin, PlatThread **wait) {
    g_spin_stop = g_waiter_stop = 0;
    g_spin_tid = g_waiter_tid = 0;
    *spin = plat_thread_start(spin_top, NULL, 0, "prof-test-spin");
    *wait = plat_thread_start(waiter, NULL, 0, "prof-test-wait");
    while ((*spin && !g_spin_tid) || (*wait && !g_waiter_tid)) plat_sleep_ns(1000000);
}

static void stop_threads(PlatThread *spin, PlatThread *wait) {
    g_spin_stop = 1;
    plat_mutex_lock(&g_wait_lock);
    g_waiter_stop = 1;
    plat_cond_broadcast(&g_wait_cond);
    plat_mutex_unlock(&g_wait_lock);
    if (spin) plat_thread_join(spin);
    if (wait) plat_thread_join(wait);
}

// The platform's rounds alone: 200 rounds 1 ms apart.
static void t_prof_sample(Cpu *c) {
    (void)c;
    char why[256] = "";
    PlatSampler *s = plat_sampler_open(why, sizeof why);
    if (!s) {   // a system without sampling says so; the profiler's own page lists which systems those are
        rt_log("self-test: prof-sample: no sampler on this system: %s", why);
        CHECK(why[0] != 0);
        return;
    }
    PlatThread *spin, *wait;
    start_threads(&spin, &wait);
    CHECK(spin && wait);
    Counts n = {0};
    int rounds = 200, visited = 0;
    for (int i = 0; i < rounds; i++) {
        visited += plat_sampler_round(s, count, &n);
        plat_sleep_ns(1000000);
    }
    stop_threads(spin, wait);
    plat_sampler_close(s);
    rt_log("self-test: prof-sample: %d rounds, %d samples; busy thread %d samples, %d in its function, %d with its "
           "two callers; waiting thread %d samples, %d not stopped, %.3f ms of its CPU over the rounds",
           rounds, visited, n.busy, n.leaf, n.chain, n.waiter, n.waiter_idle, (double)(n.cpu1 - n.cpu0) / 1e6);
    CHECK(visited >= rounds * 2);   // both threads in every round (and the process's others)
    CHECK(n.busy >= rounds * 9 / 10);
    CHECK(n.leaf * 10 >= n.busy * 9);    // at least 90 % in spin_leaf
    CHECK(n.chain * 10 >= n.busy * 8);   // at least 80 % with spin_mid and spin_top under it
    CHECK(n.waiter >= rounds * 9 / 10);
    CHECK(n.waiter_idle * 10 >= n.waiter * 9);   // a waiting thread is left alone
}

// ---- the file, read back
typedef struct { uint32_t parent; uint64_t pc; } TNode;

static uint64_t rd(const uint8_t *p, int n) {
    uint64_t v = 0;
    for (int i = n; i-- > 0;) v = v << 8 | p[i];
    return v;
}

typedef struct {
    int ok, threads_named, frames, kept, ended, samples_spin, leaf_spin, runs_wait, modules, exe_module;
    uint64_t rounds, sampler_cpu, wall;
} FileFacts;

static void read_back(const char *path, FileFacts *f) {
    memset(f, 0, sizeof *f);
    uint64_t size = 0;
    uint8_t *b = plat_file_read(path, &size);
    if (!b) return;
    static TNode nodes[1 << 16];
    uint64_t exe_base = 0, exe_size = 0;
    plat_exe_image(&exe_base, &exe_size);
    f->ok = size >= 8 && !memcmp(b, "MTFPROF1", 8);
    for (uint64_t o = 8; f->ok && o + 5 <= size;) {
        int kind = b[o];
        uint32_t n = (uint32_t)rd(b + o + 1, 4);
        const uint8_t *p = b + o + 5;
        if (o + 5 + n > size) {
            f->ok = 0;
            break;
        }
        if (kind == 'N' && rd(p, 4) < (1 << 16)) nodes[rd(p, 4)] = (TNode){(uint32_t)rd(p + 4, 4), rd(p + 8, 8)};
        if (kind == 'T' && rd(p, 4) == g_spin_tid) f->threads_named += !strcmp((const char *)p + 4, "prof-test-spin");
        if (kind == 'S' && rd(p + 16, 4) == g_spin_tid) {
            uint32_t node = (uint32_t)rd(p + 20, 4);
            f->samples_spin++;
            f->leaf_spin += node < (1 << 16) && in_fn(nodes[node].pc, FN(spin_leaf));
        }
        if (kind == 'R' && rd(p + 24, 4) == g_waiter_tid) f->runs_wait += (int)rd(p + 36, 4);
        if (kind == 'F') f->frames++;
        if (kind == 'K') f->kept++;
        if (kind == 'M') f->modules++, f->exe_module += rd(p, 8) == exe_base;
        if (kind == 'E') f->ended = 1, f->rounds = rd(p, 8), f->sampler_cpu = rd(p + 40, 8), f->wall = rd(p + 64, 8);
        o += 5 + n;
    }
    free(b);
}

static double spin_rate(uint64_t ms) {   // the busy thread's loop count per ms over ms
    uint64_t a = g_count, t = plat_now_ns();
    plat_sleep_ns(ms * 1000000ull);
    return (double)(g_count - a) / ((double)(plat_now_ns() - t) / 1e6);
}

// The profiler end to end: its file, its slow-frame windows, and what it costs the busy thread.
static void t_prof_file(Cpu *c) {
    (void)c;
    char dir[1100], path[1200];
    CHECK(st_folder("prof", dir, sizeof dir) && plat_mkdir_p(dir));
    snprintf(path, sizeof path, "%s/all-prof.bin", dir);
    PlatThread *spin, *wait;
    start_threads(&spin, &wait);
    double before = spin_rate(150);
    ProfConfig pc = {1000, 0, 0, 0, path};
    int on = prof_run(&pc);
    if (!on) {   // no sampler on this system: said in the log
        stop_threads(spin, wait);
        return;
    }
    for (uint64_t k = 1; k <= 20; k++) {
        prof_frame(k);
        plat_sleep_ns(16000000);
    }
    double during = spin_rate(150);
    prof_stop();
    double after = spin_rate(150);
    FileFacts f;
    read_back(path, &f);
    rt_log("self-test: prof-file: %d spin samples (%d in its function), %d waiting samples, %d frames, %d modules; "
           "%llu rounds, the sampler used %.1f %% of one core; the busy thread ran %.0f loops/ms before, %.0f while "
           "sampled every 1 ms (%.1f %% slower), %.0f after",
           f.samples_spin, f.leaf_spin, f.runs_wait, f.frames, f.modules, (unsigned long long)f.rounds,
           f.wall ? 100.0 * (double)f.sampler_cpu / (double)f.wall : 0.0, before, during,
           before > 0 ? 100.0 * (1 - during / ((before + after) / 2)) : 0.0, after);
    CHECK(f.ok && f.ended);
    CHECK(f.threads_named >= 1);
    CHECK(f.frames == 20);
    CHECK(f.modules >= 2 && f.exe_module >= 1);
    CHECK(f.samples_spin >= 250);   // ~470 ms sampled
    CHECK(f.leaf_spin * 10 >= f.samples_spin * 9);
    CHECK(f.runs_wait >= 250);   // the waiting thread's samples, in runs
    CHECK(during > 0 && during * 2 > (before + after) / 2);   // sampling costs the busy thread under half its speed

    // slow frames only: one frame of 120 ms among 16 ms ones; only it (and the 50 ms before) is written
    snprintf(path, sizeof path, "%s/slow-prof.bin", dir);
    ProfConfig ps = {1000, 0, 0, 100000000ull, path};
    CHECK(prof_run(&ps));
    for (uint64_t k = 1; k <= 12; k++) {
        prof_frame(k);
        plat_sleep_ns(k == 8 ? 120000000 : 16000000);
    }
    prof_frame(13);
    plat_sleep_ns(20000000);
    prof_stop();
    read_back(path, &f);
    stop_threads(spin, wait);
    rt_log("self-test: prof-file: slow frames only: %d windows, %d spin samples kept", f.kept, f.samples_spin);
    CHECK(f.ok && f.ended && f.kept == 1);
    CHECK(f.samples_spin >= 100 && f.samples_spin <= 220);   // 120 + 50 ms at 1 ms, with some rounds late
}

const SelfTest st_prof[] = {
    {"prof-sample", NULL, t_prof_sample},
    {"prof-file", NULL, t_prof_file},
    {NULL, NULL, NULL},
};
