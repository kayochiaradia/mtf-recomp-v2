// platform.h's thread sampler on Linux: a real-time signal sent to one thread at a time (tgkill); its handler takes
// the interrupted thread's chain with backtrace() into the sampler's one request buffer and says it is done; the
// sampler waits for it before the next thread. doc: docs/dev/reference/profiler.md#how-a-thread-is-sampled
//
// A thread whose CPU clock moved less than IDLE_NS since its previous sample is waiting: it gets no signal (a signal
// would end its wait with EINTR where SA_RESTART does not restart the call) and its previous chain is repeated.
// backtrace() unwinds through the signal frame by its unwind tables (glibc's libgcc_s, loaded by a first call in
// plat_sampler_open, outside any handler); the frames of the handler itself are dropped by finding the interrupted
// pc (the context's rip) in the chain. A thread that blocks the signal never answers: after a wait it is left out.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <dirent.h>
#include <errno.h>
#include <execinfo.h>
#include <link.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>

#include "../platform.h"
#include "plat_linux_int.h"

enum { MAX_THREADS = 1024, EXTRA = 8 };   // EXTRA: room for the handler's own frames above the chain
#define IDLE_NS 40000ull                  // CPU time under which a thread counts as waiting (the Windows side: 200,000 cycles)
#define REFRESH_NS 50000000ull            // /proc/self/task is read again every 50 ms
#define ANSWER_NS 50000000ull             // a thread that has not run its handler within 50 ms is left out

typedef struct {
    uint32_t id, depth, cut, deaf;   // deaf: did not answer a signal; never sent another
    uint64_t cpu;
    uint64_t pcs[PLAT_SAMPLE_DEPTH];
} Slot;

struct PlatSampler {
    Slot *t, *next;
    int n, sig;
    uint64_t refresh_at;
};

// The one request in flight: the sampler writes the thread asked (`tid`) and a new `want`; that thread's handler
// fills the chain and then stores `done = want`. A handler that runs late, after the sampler gave up on it
// (ANSWER_NS), is another thread's than `tid` and writes nothing.
static struct {
    void *buf[PLAT_SAMPLE_DEPTH + EXTRA];
    int depth;
    uint64_t rip;
    uint32_t tid;
    uint64_t want, done;
} g_req;
static int g_open;   // one sampler at a time: the request buffer is the process's

static void on_sample_signal(int sig, siginfo_t *si, void *uc_) {
    (void)sig, (void)si;
    int saved = errno;
    uint64_t want = __atomic_load_n(&g_req.want, __ATOMIC_ACQUIRE);
    if (__atomic_load_n(&g_req.tid, __ATOMIC_ACQUIRE) == (uint32_t)syscall(SYS_gettid) &&
        __atomic_load_n(&g_req.done, __ATOMIC_ACQUIRE) != want) {
        g_req.depth = backtrace(g_req.buf, PLAT_SAMPLE_DEPTH + EXTRA);
        g_req.rip = (uint64_t)((ucontext_t *)uc_)->uc_mcontext.gregs[REG_RIP];
        __atomic_store_n(&g_req.done, want, __ATOMIC_RELEASE);
    }
    errno = saved;
}

static uint64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

// Another thread's CPU clock: the kernel's encoding of a per-thread clock id, (~tid << 3) | CPUCLOCK_PERTHREAD (4) |
// CPUCLOCK_SCHED (2), readable for any thread of the same process.
static int thread_cpu(uint32_t tid, uint64_t *ns) {
    struct timespec ts;
    clockid_t id = (clockid_t)((~(unsigned)tid << 3) | 6u);
    if (clock_gettime(id, &ts)) return 0;
    *ns = (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
    return 1;
}

PlatSampler *plat_sampler_open(char *why, size_t cap) {
    if (__atomic_exchange_n(&g_open, 1, __ATOMIC_ACQ_REL)) {
        snprintf(why, cap, "a sampler is already open in this process");
        return NULL;
    }
    PlatSampler *s = calloc(1, sizeof *s);
    if (s) {
        s->t = calloc(MAX_THREADS, sizeof *s->t);
        s->next = calloc(MAX_THREADS, sizeof *s->next);
    }
    if (!s || !s->t || !s->next) {
        snprintf(why, cap, "out of memory for the sampler's tables");
        if (s) free(s->t), free(s->next), free(s);
        __atomic_store_n(&g_open, 0, __ATOMIC_RELEASE);
        return NULL;
    }
    void *warm[4];
    backtrace(warm, 4);   // loads the unwinder now, not inside a handler
    s->sig = SIGRTMIN + 7;   // the runtime uses no real-time signal (plat_linux.c handles faults only)
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_sample_signal;
    sa.sa_flags = SA_SIGINFO | SA_RESTART;
    sigemptyset(&sa.sa_mask);
    if (sigaction(s->sig, &sa, NULL)) {
        snprintf(why, cap, "sigaction failed (errno %d)", errno);
        free(s->t), free(s->next), free(s);
        __atomic_store_n(&g_open, 0, __ATOMIC_RELEASE);
        return NULL;
    }
    return s;
}

void plat_sampler_close(PlatSampler *s) {
    if (!s) return;
    // A late handler finds itself not asked and writes nothing. The handler stays installed: a signal still pending
    // for a thread that has not run yet would end the process under the default action of a real-time signal.
    __atomic_store_n(&g_req.tid, 0, __ATOMIC_RELEASE);
    free(s->t), free(s->next), free(s);
    __atomic_store_n(&g_open, 0, __ATOMIC_RELEASE);
}

static void refresh(PlatSampler *s) {
    DIR *d = opendir("/proc/self/task");
    if (!d) return;
    uint32_t self = (uint32_t)syscall(SYS_gettid);
    int n = 0;
    for (struct dirent *e; n < MAX_THREADS && (e = readdir(d));) {
        if (e->d_name[0] < '0' || e->d_name[0] > '9') continue;
        uint32_t id = (uint32_t)strtoul(e->d_name, NULL, 10);
        if (id == self) continue;
        Slot *old = NULL;
        for (int i = 0; i < s->n && !old; i++)
            if (s->t[i].id == id) old = &s->t[i];
        if (old) s->next[n++] = *old;
        else s->next[n++] = (Slot){.id = id};
    }
    closedir(d);
    Slot *swap = s->t;
    s->t = s->next, s->next = swap, s->n = n;
}

// The chain from the handler's backtrace: from the interrupted pc on (the frames above it are the handler's and the
// signal trampoline's). 0 when the pc is not in it: the chain is then the pc alone, marked cut.
static uint32_t take_chain(Slot *t) {
    int n = g_req.depth, from = -1;
    for (int i = 0; i < n && i < EXTRA + 2 && from < 0; i++)
        if ((uint64_t)(uintptr_t)g_req.buf[i] == g_req.rip) from = i;
    if (from < 0) {
        t->pcs[0] = g_req.rip;
        t->depth = 1, t->cut = 1;
        return 1;
    }
    uint32_t d = 0;
    for (int i = from; i < n && d < PLAT_SAMPLE_DEPTH; i++) t->pcs[d++] = (uint64_t)(uintptr_t)g_req.buf[i];
    t->depth = d;
    t->cut = n == PLAT_SAMPLE_DEPTH + EXTRA;   // the buffer filled: the outer frames are missing
    return d;
}

int plat_sampler_round(PlatSampler *s, PlatSampleFn fn, void *ctx) {
    uint64_t now = now_ns();
    if (now >= s->refresh_at) refresh(s), s->refresh_at = now + REFRESH_NS;
    static PlatSample out;
    pid_t pid = getpid();
    int visited = 0;
    for (int i = 0; i < s->n; i++) {
        Slot *t = &s->t[i];
        uint64_t cpu;
        if (t->deaf || !thread_cpu(t->id, &cpu)) continue;   // left out, or ended since the refresh
        out.flags = 0;
        if (t->depth && cpu - t->cpu < IDLE_NS) {
            out.flags = PLAT_SAMPLE_IDLE;
        } else {
            uint64_t want = __atomic_load_n(&g_req.want, __ATOMIC_RELAXED) + 1;
            __atomic_store_n(&g_req.tid, t->id, __ATOMIC_RELEASE);
            __atomic_store_n(&g_req.want, want, __ATOMIC_RELEASE);
            if (syscall(SYS_tgkill, pid, t->id, s->sig)) continue;   // ended
            uint64_t until = now_ns() + ANSWER_NS;
            while (__atomic_load_n(&g_req.done, __ATOMIC_ACQUIRE) != want && now_ns() < until) {
                struct timespec ts = {0, 20000};
                nanosleep(&ts, NULL);
            }
            if (__atomic_load_n(&g_req.done, __ATOMIC_ACQUIRE) != want) {
                t->deaf = 1;   // blocks the signal (or was stopped): not asked again
                continue;
            }
            take_chain(t);
            thread_cpu(t->id, &cpu);
            t->cpu = cpu;
        }
        out.id = t->id, out.depth = t->depth, out.cpu_ns = cpu;
        out.flags |= t->cut ? PLAT_SAMPLE_CUT : 0;
        memcpy(out.pcs, t->pcs, t->depth * sizeof t->pcs[0]);
        fn(ctx, &out);
        visited++;
    }
    return visited;
}

typedef struct { PlatModuleFn fn; void *ctx; int n; } ModWalk;

static int on_object(struct dl_phdr_info *info, size_t size, void *arg) {
    (void)size;
    ModWalk *w = arg;
    uint64_t lo = UINT64_MAX, hi = 0;
    for (int i = 0; i < info->dlpi_phnum; i++) {
        const ElfW(Phdr) *p = &info->dlpi_phdr[i];
        if (p->p_type != PT_LOAD) continue;
        if (p->p_vaddr < lo) lo = p->p_vaddr;
        if (p->p_vaddr + p->p_memsz > hi) hi = p->p_vaddr + p->p_memsz;
    }
    if (hi <= lo) return 0;
    char exe[1024] = "";
    const char *path = info->dlpi_name;
    if (!path || !*path) {   // the executable itself
        ssize_t k = readlink("/proc/self/exe", exe, sizeof exe - 1);
        if (k > 0) exe[k] = 0;
        path = exe;
    }
    // base: where the lowest loaded byte is (prof_report.py subtracts the file's lowest PT_LOAD address)
    w->fn(w->ctx, info->dlpi_addr + lo, hi - lo, path);
    w->n++;
    return 0;
}

int plat_modules(PlatModuleFn fn, void *ctx) {
    ModWalk w = {fn, ctx, 0};
    dl_iterate_phdr(on_object, &w);
    return w.n;
}
