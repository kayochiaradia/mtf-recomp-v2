// The sampling profiler. doc: docs/dev/reference/profiler.md
//
// One thread (sampler_main) owns everything here but the frame queue: the platform's sampler, the chain trie, each
// thread's run of waiting samples, the slow-frame ring and the file. The presenting thread only appends to the frame
// queue (prof_frame, lock-free); prof_stop only asks the sampler to finish and waits for it. Nothing here runs while a
// sampled thread is stopped: the platform calls on_sample after the thread runs again.
//
// The file, <log>-prof.bin: the 8 bytes "MTFPROF1", then records of one kind byte, a 32-bit payload length and the
// payload (little endian, packed), in the order written. tools/perf/prof_report.py is the reader; its docstring and
// profiler.md#the-file list the kinds.
#include "prof.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cfg.h"
#include "log.h"
#include "platform/platform.h"

enum { REC_INFO = 'I', REC_MODULE = 'M', REC_THREAD = 'T', REC_NODE = 'N', REC_SAMPLE = 'S', REC_RUN = 'R',
       REC_FRAME = 'F', REC_KEPT = 'K', REC_END = 'E' };
#define PROF_VERSION 1u

typedef struct __attribute__((packed)) { uint32_t version, interval_us, pid; uint64_t slow_ns, lo, hi, unix_ns; } RecInfo;
typedef struct __attribute__((packed)) { uint64_t base, size; } RecModule;   // then the path
typedef struct __attribute__((packed)) { uint32_t tid; } RecThread;   // then the system's name, NUL, the label, NUL
typedef struct __attribute__((packed)) { uint32_t id, parent; uint64_t pc; } RecNode;
typedef struct __attribute__((packed)) { uint64_t t, cpu_ns; uint32_t tid, node, frame; uint8_t flags; } RecSample;
typedef struct __attribute__((packed)) { uint64_t t0, t1, cpu_ns; uint32_t tid, node, frame, n; uint8_t flags; } RecRun;
typedef struct __attribute__((packed)) { uint64_t frame, t; } RecFrame;
typedef struct __attribute__((packed)) { uint64_t t0, t1, frame; } RecKept;
typedef struct __attribute__((packed)) {
    uint64_t rounds, samples, idle, dropped, nodes, sampler_cpu_ns, round_ns_sum, round_ns_max, wall_ns, threads;
} RecEnd;

// A run of waiting samples of one thread is written once the thread runs again, its chain changes, or it is this old:
// the reader spreads a run's samples evenly over [t0, t1], so its frames are known to within a run's length.
#define RUN_MAX_NS 100000000ull
// Slow frames (--prof-slow): the samples of the PRE_NS before the frame and of the frame itself are kept. The ring
// holds every sample for HOLD_NS before deciding: a frame longer than HOLD_NS - PRE_NS loses its beginning.
#define PROF_PRE_NS 50000000ull
#define HOLD_NS 12000000000ull

enum {
    THREADS = 4096,          // thread table slots (open addressing by OS id; a process has a few hundred at most)
    NODE_SLOTS = 1 << 21,    // the chain trie's hash table (32 MiB); emptied at 3/4 full, ids keep counting
    RING = 1 << 19,          // slow-frame ring entries (24 MiB): ~25 s of a match's busy samples
    FRAMES_Q = 256,          // presents between two rounds the sampler can take (at 100 ms rounds: 6)
    KEEPS = 64,              // slow-frame windows still inside the ring's time
};

typedef struct {
    uint32_t tid, node;
    uint32_t run_n, run_node, run_frame, run_flags;
    uint64_t run_t0, run_t1, run_cpu;
} Th;
typedef struct { uint64_t pc; uint32_t parent, id; } Node;
typedef struct { RecRun r; uint8_t kind; } Ev;

static struct {
    ProfConfig c;
    char path[1200];
    FILE *f;
    PlatSampler *s;
    PlatThread *thread;
    uint64_t t0, cur_frame, last_present;
    int in_window, slow;
    Th *th;
    int nth;
    Node *nodes;
    uint32_t nodes_used, next_id;
    Ev *ring;
    uint32_t ring_head, ring_tail;
    struct { uint64_t t0, t1; } keep[KEEPS];
    int nkeep;
    uint64_t fq_tail;
    RecEnd end;
} P;   // the sampler thread's alone, but for c, path, f before it starts and after it ends

static volatile int g_on, g_stop;   // g_on: prof_frame's one test
static PlatMutex g_done_lock = PLAT_MUTEX_INIT;   // leaf lock: the sampler's "file complete" for prof_stop
static PlatCond g_done_cond = PLAT_COND_INIT;
static int g_done;
static struct { uint64_t frame, t, seq; } g_fq[FRAMES_Q];
static uint64_t g_fq_head;
static int (*g_namer)(uint32_t, char *, size_t);

void prof_namer(int (*fn)(uint32_t os_id, char *out, size_t n)) { g_namer = fn; }

static uint64_t now_rel(void) { return plat_now_ns() - P.t0; }

static void rec(int kind, const void *a, uint32_t na, const void *b, uint32_t nb) {
    uint32_t n = na + nb;
    fputc(kind, P.f);
    fwrite(&n, 4, 1, P.f);
    fwrite(a, 1, na, P.f);
    if (nb) fwrite(b, 1, nb, P.f);
}

// ---- the chain trie: a chain is its innermost node; a node is (its caller's node, its pc), the outermost under 0
static uint32_t intern(uint32_t parent, uint64_t pc) {
    uint64_t h = (pc * 0x9E3779B97F4A7C15ull) ^ ((uint64_t)parent * 0xC2B2AE3D27D4EB4Full);
    for (uint32_t i = (uint32_t)(h >> 43) & (NODE_SLOTS - 1);; i = (i + 1) & (NODE_SLOTS - 1)) {
        Node *e = &P.nodes[i];
        if (e->id && e->pc == pc && e->parent == parent) return e->id;
        if (e->id) continue;
        *e = (Node){pc, parent, ++P.next_id};
        P.nodes_used++;
        RecNode r = {e->id, parent, pc};
        rec(REC_NODE, &r, sizeof r, NULL, 0);
        return e->id;
    }
}

static uint32_t intern_chain(const uint64_t *pcs, uint32_t depth) {
    if (P.nodes_used > NODE_SLOTS / 4 * 3) {   // full enough to slow the probes: start again (ids are never reused)
        memset(P.nodes, 0, (size_t)NODE_SLOTS * sizeof *P.nodes);
        P.nodes_used = 0;
    }
    uint32_t id = 0;
    for (uint32_t d = depth; d-- > 0;) id = intern(id, pcs[d]);
    return id;
}

// ---- the threads
static Th *th_get(uint32_t tid) {
    for (uint32_t i = (tid * 2654435761u) & (THREADS - 1), k = 0; k < THREADS; k++, i = (i + 1) & (THREADS - 1)) {
        if (P.th[i].tid == tid) return &P.th[i];
        if (P.th[i].tid) continue;
        P.th[i].tid = tid;
        P.nth++;
        return &P.th[i];
    }
    return NULL;
}

static PlatThreadInfo g_list[1024];   // the sampler thread's (write_names)

// A T record for each thread sampled, at the end: the names a thread has then, and the threads that ended still
// listed (plat_threads_list keeps the runtime's, the kernel its guest threads' labels). Listing the threads takes a
// system-wide snapshot (30-45 ms on a busy desktop): never between rounds.
static void write_names(void) {
    int n = plat_threads_list(g_list, 1024);
    for (int i = 0; i < THREADS; i++) {
        Th *t = &P.th[i];
        if (!t->tid) continue;
        // The OS reuses an ended thread's id: a live thread's name comes first, else the latest ended thread's
        const char *name = "";
        for (int k = 0; k < n; k++)
            if (g_list[k].id == t->tid) {
                name = g_list[k].name;
                if (g_list[k].alive) break;
            }
        char label[256] = "";
        if (g_namer && !g_namer(t->tid, label, sizeof label)) label[0] = 0;
        char text[320];
        size_t nn = strlen(name) + 1, nl = strlen(label) + 1;
        memcpy(text, name, nn);
        memcpy(text + nn, label, nl);
        RecThread r = {t->tid};
        rec(REC_THREAD, &r, sizeof r, text, (uint32_t)(nn + nl));
    }
}

static void on_module(void *ctx, uint64_t base, uint64_t size, const char *path) {
    (void)ctx;
    RecModule r = {base, size};
    rec(REC_MODULE, &r, sizeof r, path, (uint32_t)strlen(path));
}

// ---- slow frames: every sample waits in the ring until it is known whether a slow frame covers it
static int kept(const RecRun *r) {
    for (int i = 0; i < P.nkeep; i++)
        if (r->t1 >= P.keep[i].t0 && r->t0 <= P.keep[i].t1) return 1;
    return 0;
}

static void write_ev(const Ev *e) {
    if (e->kind == REC_RUN) {
        rec(REC_RUN, &e->r, sizeof e->r, NULL, 0);
        return;
    }
    RecSample s = {e->r.t0, e->r.cpu_ns, e->r.tid, e->r.node, e->r.frame, e->r.flags};
    rec(REC_SAMPLE, &s, sizeof s, NULL, 0);
}

static void ring_take_one(void) {
    Ev *e = &P.ring[P.ring_tail++ & (RING - 1)];
    if (kept(&e->r)) write_ev(e);
    else P.end.dropped += e->kind == REC_RUN ? e->r.n : 1;
}

static void ring_consume(uint64_t now, int all) {
    while (P.ring_tail != P.ring_head && (all || now - P.ring[P.ring_tail & (RING - 1)].r.t1 > HOLD_NS))
        ring_take_one();
}

static void emit(const Ev *e) {
    if (!P.slow) {
        write_ev(e);
        return;
    }
    if (P.ring_head - P.ring_tail == RING) ring_take_one();   // full: decided early, with the windows known so far
    P.ring[P.ring_head++ & (RING - 1)] = *e;
}

static void flush_run(Th *t) {
    if (!t->run_n) return;
    Ev e = {{t->run_t0, t->run_t1, t->run_cpu, t->tid, t->run_node, t->run_frame, t->run_n, (uint8_t)t->run_flags},
            REC_RUN};
    emit(&e);
    t->run_n = 0;
}

static void flush_runs(void) {
    for (int i = 0; i < THREADS; i++)
        if (P.th[i].tid) flush_run(&P.th[i]);
}

static void on_sample(void *ctx, const PlatSample *s) {
    (void)ctx;
    uint64_t t = now_rel();
    Th *th = th_get(s->id);
    if (!th) return;
    int idle = (s->flags & PLAT_SAMPLE_IDLE) != 0;
    uint32_t node = idle && th->node ? th->node : intern_chain(s->pcs, s->depth);
    th->node = node;
    P.end.samples++;
    uint32_t frame = (uint32_t)P.cur_frame + 1;   // the frame being made
    if (idle) {
        P.end.idle++;
        if (th->run_n && th->run_node == node && t - th->run_t0 < RUN_MAX_NS) {
            th->run_n++, th->run_t1 = t, th->run_cpu = s->cpu_ns;
            return;
        }
        flush_run(th);
        th->run_n = 1, th->run_t0 = th->run_t1 = t, th->run_cpu = s->cpu_ns;
        th->run_node = node, th->run_frame = frame, th->run_flags = s->flags;
        return;
    }
    flush_run(th);
    Ev e = {{t, t, s->cpu_ns, s->id, node, frame, 1, (uint8_t)s->flags}, REC_SAMPLE};
    emit(&e);
}

// ---- frames: the presenting thread queues each present; the sampler writes it and decides the slow windows
// doc: docs/dev/reference/profiler.md#frame-windows
void prof_frame(uint64_t frame) {
    if (!g_on) return;
    uint64_t i = __atomic_fetch_add(&g_fq_head, 1, __ATOMIC_RELAXED);
    g_fq[i % FRAMES_Q].frame = frame;
    g_fq[i % FRAMES_Q].t = now_rel();
    __atomic_store_n(&g_fq[i % FRAMES_Q].seq, i + 1, __ATOMIC_RELEASE);
}

static void take_frames(void) {
    uint64_t head = __atomic_load_n(&g_fq_head, __ATOMIC_ACQUIRE);
    if (head - P.fq_tail > FRAMES_Q) P.fq_tail = head - FRAMES_Q;   // overwritten before they were read: lost
    for (; P.fq_tail < head; P.fq_tail++) {
        uint64_t i = P.fq_tail % FRAMES_Q;
        if (__atomic_load_n(&g_fq[i].seq, __ATOMIC_ACQUIRE) != P.fq_tail + 1) break;   // not yet written: next round
        RecFrame f = {g_fq[i].frame, g_fq[i].t};
        rec(REC_FRAME, &f, sizeof f, NULL, 0);
        if (P.slow && P.last_present && f.t - P.last_present >= P.c.slow_ns) {
            RecKept k = {P.last_present > PROF_PRE_NS ? P.last_present - PROF_PRE_NS : 0, f.t, f.frame};
            rec(REC_KEPT, &k, sizeof k, NULL, 0);
            int w = 0;   // the windows the ring can still hold samples of, and this one
            for (int j = 0; j < P.nkeep; j++)
                if (P.keep[j].t1 + 2 * HOLD_NS > f.t) P.keep[w++] = P.keep[j];
            P.nkeep = w < KEEPS ? w : KEEPS - 1;
            P.keep[P.nkeep].t0 = k.t0, P.keep[P.nkeep].t1 = k.t1;
            P.nkeep++;
        }
        P.last_present = f.t;
        P.cur_frame = f.frame;
    }
}

static int window_open(void) {
    uint64_t making = P.cur_frame + 1;
    return !P.c.frame_hi || (making >= P.c.frame_lo && making < P.c.frame_hi);
}

static void finish(void) {
    take_frames();
    flush_runs();
    if (P.slow) ring_consume(0, 1);
    write_names();
    plat_modules(on_module, NULL);
    P.end.nodes = P.next_id;
    P.end.sampler_cpu_ns = plat_thread_cpu_ns();
    P.end.wall_ns = now_rel();
    P.end.threads = (uint64_t)P.nth;
    rec(REC_END, &P.end, sizeof P.end, NULL, 0);
    long size = ftell(P.f);
    fclose(P.f);
    P.f = NULL;
    double wall = (double)P.end.wall_ns / 1e9;
    rt_log("prof: %llu rounds (mean %.0f us, longest %.2f ms), %llu samples of %llu threads (%llu of waiting threads), "
           "%llu chain nodes, %llu samples left out (not in a slow frame); the sampler used %.2f s of CPU in %.1f s "
           "(%.1f %% of one core); %s, %.1f MiB",
           (unsigned long long)P.end.rounds, P.end.rounds ? (double)P.end.round_ns_sum / P.end.rounds / 1e3 : 0.0,
           P.end.round_ns_max / 1e6, (unsigned long long)P.end.samples, (unsigned long long)P.end.threads,
           (unsigned long long)P.end.idle, (unsigned long long)P.end.nodes, (unsigned long long)P.end.dropped,
           P.end.sampler_cpu_ns / 1e9, wall, wall > 0 ? 100.0 * (double)P.end.sampler_cpu_ns / 1e9 / wall : 0.0,
           P.path, size / 1048576.0);
}

static void sampler_main(void *arg) {
    (void)arg;
    uint64_t period = (uint64_t)P.c.interval_us * 1000ull, next = plat_now_ns();
    while (!__atomic_load_n(&g_stop, __ATOMIC_ACQUIRE)) {
        next += period;
        uint64_t now = plat_now_ns();
        if (next > now) plat_sleep_ns(next - now);
        else next = now;   // late (the machine is loaded): no burst of rounds to catch up
        take_frames();
        int open = window_open();
        if (open) {
            uint64_t a = plat_now_ns();
            plat_sampler_round(P.s, on_sample, NULL);
            uint64_t d = plat_now_ns() - a;
            P.end.rounds++, P.end.round_ns_sum += d;
            if (d > P.end.round_ns_max) P.end.round_ns_max = d;
        } else if (P.in_window) {
            flush_runs();   // the window closed: the waits so far end here
        }
        P.in_window = open;
        uint64_t t = now_rel();
        if (P.slow) ring_consume(t, 0);
    }
    finish();
    plat_mutex_lock(&g_done_lock);
    g_done = 1;
    plat_cond_broadcast(&g_done_cond);
    plat_mutex_unlock(&g_done_lock);
}

static void release(void) {
    if (P.s) plat_sampler_close(P.s);
    free(P.th), free(P.nodes), free(P.ring);
    P.s = NULL, P.th = NULL, P.nodes = NULL, P.ring = NULL;
}

int prof_run(const ProfConfig *c) {
    if (g_on) return 0;
    memset(&P, 0, sizeof P);
    P.c = *c;
    snprintf(P.path, sizeof P.path, "%s", c->path);
    P.c.path = P.path;
    P.slow = c->slow_ns != 0;
    char why[256] = "";
    P.s = plat_sampler_open(why, sizeof why);
    P.th = calloc(THREADS, sizeof *P.th);
    P.nodes = calloc(NODE_SLOTS, sizeof *P.nodes);
    P.ring = P.slow ? malloc((size_t)RING * sizeof *P.ring) : NULL;
    if (!P.s || !P.th || !P.nodes || (P.slow && !P.ring)) {
        rt_say("prof: not started: %s", P.s ? "out of memory for its tables (~60 MiB)" : why);
        release();
        return 0;
    }
    if (!(P.f = fopen(P.path, "wb"))) {
        rt_say("prof: not started: cannot write %s", P.path);
        release();
        return 0;
    }
    setvbuf(P.f, NULL, _IOFBF, 1 << 20);
    fwrite("MTFPROF1", 1, 8, P.f);
    P.t0 = plat_now_ns();
    RecInfo info = {PROF_VERSION, c->interval_us, plat_process_id(), c->slow_ns, c->frame_lo, c->frame_hi,
                    plat_unix_time_ns()};
    rec(REC_INFO, &info, sizeof info, NULL, 0);
    plat_modules(on_module, NULL);
    g_stop = 0, g_done = 0;
    __atomic_store_n(&g_fq_head, 0, __ATOMIC_RELAXED);
    memset(g_fq, 0, sizeof g_fq);
    g_on = 1;
    P.thread = plat_thread_start(sampler_main, NULL, 1 << 20, "prof-sampler");
    if (!P.thread) {
        g_on = 0;
        fclose(P.f);
        P.f = NULL;
        rt_say("prof: not started: no thread for the sampler");
        release();
        return 0;
    }
    rt_log("prof: sampling every thread every %u us, frames %s, %s -> %s", c->interval_us,
           c->frame_hi ? "in the window" : "all", c->slow_ns ? "keeping only slow frames" : "keeping every sample",
           P.path);
    if (c->frame_hi)
        rt_log("prof: the window is frames %llu to %llu", (unsigned long long)c->frame_lo,
               (unsigned long long)c->frame_hi - 1);
    if (c->slow_ns) rt_log("prof: a slow frame is %.1f ms or more between presents", c->slow_ns / 1e6);
    return 1;
}

// The sampler finishes the file before it says it is done. It names the threads through the kernel (its lock): an
// exit from a thread that holds that lock would wait for ever, so the wait is bounded and the file then left cut.
void prof_stop(void) {
    if (!__atomic_exchange_n(&g_on, 0, __ATOMIC_ACQ_REL)) return;
    __atomic_store_n(&g_stop, 1, __ATOMIC_RELEASE);
    plat_mutex_lock(&g_done_lock);
    uint64_t until = plat_now_ns() + 5000000000ull;
    while (!g_done && plat_now_ns() < until) plat_cond_wait_ns(&g_done_cond, &g_done_lock, 100000000ull);
    int done = g_done;
    plat_mutex_unlock(&g_done_lock);
    if (!done) {
        rt_say("prof: the sampler did not finish within 5 s: %s may be cut short", P.path);
        plat_thread_detach(P.thread);
        P.thread = NULL;
        return;   // its tables stay: it may still be using them
    }
    plat_thread_join(P.thread);
    P.thread = NULL;
    release();
}

// "LO-HI" (frames LO to HI-1); empty: every frame. 0 for a bad text (said in the log). doc: docs/dev/reference/profiler.md#options
static int parse_frames(const char *s, uint64_t *lo, uint64_t *hi) {
    *lo = *hi = 0;
    if (!*s) return 1;
    unsigned long long a, b;
    char tail;
    if (sscanf(s, "%llu-%llu%c", &a, &b, &tail) != 2 || a >= b) return 0;
    *lo = a, *hi = b;
    return 1;
}

int prof_start(void) {
    if (!cfg_bool("prof")) return 0;
    ProfConfig c = {(uint32_t)cfg_int("prof-interval"), 0, 0, (uint64_t)cfg_int("prof-slow") * 1000000ull, NULL};
    if (!parse_frames(cfg_str("prof-frames"), &c.frame_lo, &c.frame_hi))
        rt_say("prof: --prof-frames '%s' is not LO-HI with LO < HI: every frame is sampled", cfg_str("prof-frames"));
    char path[1200];
    snprintf(path, sizeof path, "%s", log_path());
    char *dot = strrchr(path, '.');
    snprintf(dot ? dot : path + strlen(path), 32, "-prof.bin");
    c.path = path;
    return prof_run(&c);
}
