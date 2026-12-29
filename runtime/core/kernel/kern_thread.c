// Guest threads and the six virtual cores. doc: docs/dev/reference/threads.md
//
// Adapted from mkw-recomp runtime/core/kernel/kernel.c and kernel_cores.c @ 6de36c19aea8e8818a0b20ae403e7e72a40a162a
// (MIT, Copyright (c) 2026 Adrià; itself from totk-pc-recomp and MacNativeGames, MIT). Kept: one host thread per guest
// thread with a large reserved host stack, the kernel lock and a condition variable per thread, the virtual cores a
// thread holds while it runs guest code and gives up where Horizon would switch threads, a better waiter asking a
// holder to give its core up at its next checkpoint (an SVC or an indirect call). Changed: Horizon's argument checks
// for priorities and core masks taken from the NPDM's ThreadInfo capability instead of constants, the thread limit,
// no fibers, preemption timers or scheduling diagnostics (later phases if a game needs them).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "base/frame_parts.h"
#include "base/log.h"
#include "base/mem_account.h"
#include "platform/plat_jmp.h"
#include "base/result.h"
#include "kern_int.h"
#include "memory/mem.h"

#define HOST_STACK (256ull << 20)   // reserved per guest thread: lifted code nests one C frame per guest call
#define THREAD_LIMIT 96             // the application's thread resource limit (nxnative's FreeThreadCount figure)
#define FIRST_THREAD_ID 0x51

static PlatMutex G = PLAT_MUTEX_INIT;
static PlatCond g_start_cv = PLAT_COND_INIT;   // a started thread reached the scheduler (thread_start_locked)
static KProcessInfo g_proc;
// The system process: the console's system modules run their own threads on cores the application does not have. Here
// it holds the threads that run console server code the SDK carries (the audio renderer's server, audio_server.c). Its
// NPDM is not known: the kernel's whole priority range and the two cores the application lacks are assumptions.
// doc: docs/dev/reference/threads.md#the-system-process
static const KProcessInfo g_sys = {.main_priority = 16, .main_core = 6, .prio_hi = 0, .prio_lo = 63, .core_mask = 0xc0};
static const KProcessInfo *proc_of(int sys) { return sys ? &g_sys : &g_proc; }
static _Thread_local RtThread *tls_self;
// The host thread owns its exit target, including after the last reference to the guest thread is released.
static _Thread_local PlatJmpBuf tls_exit;
RtThread *g_threads;
static int g_alive;
static uint64_t g_next_id = FIRST_THREAD_ID;

static unsigned g_spin_ns;   // read once at kernel initialization, before any guest runs
static int g_spin_handoff;
static int g_sleep_timer = 1;   // sleep-timer: threads.md#sleepthread
// SleepThread's lateness (its return under G less the deadline), for the run's log. Written under G.
static struct { uint64_t n, late_ns, max_ns, over_ms; } g_sleeps;
static KernWaitStats g_wait_stats;
static KernGrantSample g_samples[KERN_GRANT_SAMPLES];
static unsigned g_nsamples, g_samples_dropped;
static uint64_t g_interval_max_ns;
static int g_measure_waits;   // set once at kernel init, host threads can already be running
static int measure_waits(void) { return __atomic_load_n(&g_measure_waits, __ATOMIC_RELAXED); }
uint64_t kern_wait_clock(void) { return measure_waits() ? plat_now_ns() : 0; }
const unsigned kern_handover_upper_us[HANDOVER_BUCKETS - 1] = {8, 16, 32, 64, 128, 256, 512, 1000, 2000, 4000};

// doc: docs/dev/reference/threads.md#wait-counters
void kern_lock(void) {
    if (!measure_waits()) {
        plat_mutex_lock(&G);
        return;
    }
    if (plat_mutex_trylock(&G)) return;
    uint64_t start = plat_now_ns();
    plat_mutex_lock(&G);
    g_wait_stats.lock_wait_ns += plat_now_ns() - start;
    g_wait_stats.lock_contended++;
}

// doc: docs/dev/reference/threads.md#wait-counters
int kern_wait_stats_read(KernWaitStats *totals, uint64_t *interval_max_ns) {
    if (!measure_waits()) return 0;
    plat_mutex_lock(&G);   // reading the counters must not charge the reader's acquisition
    *totals = g_wait_stats;
    if (interval_max_ns) {
        *interval_max_ns = g_interval_max_ns;
        g_interval_max_ns = 0;
    }
    plat_mutex_unlock(&G);
    return 1;
}

void kern_unlock(void) { plat_mutex_unlock(&G); }

// doc: docs/dev/reference/threads.md#wait-counters
unsigned kern_grant_samples_take(KernGrantSample out[KERN_GRANT_SAMPLES], unsigned *dropped) {
    plat_mutex_lock(&G);
    unsigned n = g_nsamples;
    memcpy(out, g_samples, n * sizeof *out);
    *dropped = g_samples_dropped;
    g_nsamples = g_samples_dropped = 0;
    plat_mutex_unlock(&G);
    return n;
}
RtThread *kern_self(void) { return tls_self; }
RtThread *kern_thread_of(Cpu *c) { return (RtThread *)c->thread; }
const KProcessInfo *kern_process(void) { return &g_proc; }
uint64_t kern_process_id(void) { return 0x81; }   // an application's process id; system processes take the low ids

void kern_init(const KProcessInfo *p) {
    g_proc = *p;
    unsigned spin_us = (unsigned)cfg_int("mutex-spin");
    g_spin_ns = spin_us && plat_has_multiple_cores() ? spin_us * 1000 : 0;
    g_spin_handoff = cfg_bool("mutex-spin-handoff");
    __atomic_store_n(&g_sleep_timer, cfg_bool("sleep-timer"), __ATOMIC_RELAXED);
    __atomic_store_n(&g_measure_waits, cfg_bool("wait-stats"), __ATOMIC_RELAXED);
}

// ---- virtual cores. doc: docs/dev/reference/threads.md#virtual-cores
static RtThread *core_owner[NCORE];
static RtThread *core_wait;
static uint64_t core_seq;

static int better(const RtThread *a, const RtThread *b) {
    return a->prio < b->prio || (a->prio == b->prio && a->cseq < b->cseq);
}

static void grant(int c) {
    RtThread *best = NULL, **bp = NULL;
    for (RtThread **p = &core_wait; *p; p = &(*p)->cnext)
        if (((*p)->mask >> c & 1) && (!best || better(*p, best))) {
            best = *p;
            bp = p;
        }
    if (!best) return;
    *bp = best->cnext;
    best->cnext = NULL;
    best->cur_core = c;
    core_owner[c] = best;
    plat_cond_signal(&best->cv);
}

void core_put_locked(RtThread *t) {
    int c = t->cur_core;
    if (c < 0) return;
    if (t->has_pollers) sync_owner_off_core_locked(t);
    core_owner[c] = NULL;
    t->cur_core = -1;
    grant(c);
}

void core_take_locked(RtThread *t) {
    if (t->cur_core >= 0) return;
    int c = -1;
    if (t->ideal >= 0 && t->ideal < NCORE && (t->mask >> t->ideal & 1) && !core_owner[t->ideal]) c = t->ideal;
    for (int i = 0; c < 0 && i < NCORE; i++)
        if ((t->mask >> i & 1) && !core_owner[i]) c = i;
    if (c >= 0) {
        core_owner[c] = t;
        t->cur_core = c;
        return;
    }
    t->cseq = ++core_seq;
    RtThread **p = &core_wait;
    while (*p) p = &(*p)->cnext;
    *p = t;
    // Horizon runs a better thread at once: ask the worst holder it could replace to give its core up
    RtThread *worst = NULL;
    for (int i = 0; i < NCORE; i++) {
        RtThread *h = core_owner[i];
        if ((t->mask >> i & 1) && h && t->prio < h->prio && (!worst || h->prio > worst->prio)) worst = h;
    }
    if (worst) __atomic_store_n(&worst->cpu->preempt, 1, __ATOMIC_RELEASE);
    while (t->cur_core < 0) plat_cond_wait(&t->cv, &G);
}

void core_checkpoint(RtThread *t) {
    if (!__atomic_load_n(&t->cpu->preempt, __ATOMIC_ACQUIRE)) return;
    kern_lock();
    t->cpu->preempt = 0;
    int c = t->cur_core;
    int give = c >= 0 && !(t->mask >> c & 1);   // SetThreadCoreMask left this core out: move to one in the mask
    for (RtThread *w = core_wait; w && c >= 0 && !give; w = w->cnext)
        if ((w->mask >> c & 1) && w->prio < t->prio) give = 1;
    if (give) {
        core_put_locked(t);
        core_take_locked(t);
    }
    kern_unlock();
}

int core_number(RtThread *t) { return t->cur_core; }

void rt_preempt(Cpu *c) {
    RtThread *t = kern_thread_of(c);
    if (t) core_checkpoint(t);
}

// A pass of a spin wait (recomp/patches.py `spin`): a thread spinning on its core gives it to a waiter of the same
// or better priority, which on the console would run there while this one waits. doc:
// docs/dev/reference/threads.md#virtual-cores
void rt_spin_gate(Cpu *c, uint64_t head) {
    (void)head;
    RtThread *t = kern_thread_of(c);
    if (t) thread_yield(t, 0);
    else plat_yield();
}

void kern_core_leave(void) {
    RtThread *t = kern_self();
    if (!t) return;
    kern_lock();
    core_put_locked(t);
    kern_unlock();
}

void kern_core_enter(void) {
    RtThread *t = kern_self();
    if (!t) return;
    kern_lock();
    core_take_locked(t);
    kern_unlock();
}

// ---- sleeping and waking (G held)
// doc: docs/dev/reference/threads.md#wait-counters
static void record_handover(uint64_t ns) {
    g_wait_stats.handovers++;
    g_wait_stats.handover_ns += ns;
    if (ns > g_wait_stats.handover_max_ns) g_wait_stats.handover_max_ns = ns;
    if (ns > g_interval_max_ns) g_interval_max_ns = ns;
    unsigned bucket = 0;
    while (bucket < HANDOVER_BUCKETS - 1 && ns >= kern_handover_upper_us[bucket] * 1000u) bucket++;
    g_wait_stats.histogram[bucket]++;
}

// A transfer can keep an existing poll alive. Never start a new one here: a sleeping waiter needs its
// condition signal. The original polling loop owns the deadline, even across several transfers.
// doc: docs/dev/reference/threads.md#mutex-spin
void thread_transfer_poll_locked(RtThread *waiter, RtThread *owner) {
    if (!atomic_load_explicit(&waiter->polling, memory_order_relaxed)) return;
    // The winner is still in its own poll or returning to G. A sleeping winner needs a host wake first.
    if (atomic_load_explicit(&owner->polling, memory_order_relaxed) || g_spin_handoff) owner->has_pollers = 1;
    else atomic_store_explicit(&waiter->polling, 0, memory_order_relaxed);
}

// A winner already polling is awake even before it gets G back. Treat an arrival the same as
// a transferred waiter in that interval. Only the optional handoff mode bridges a host wake.
// doc: docs/dev/reference/threads.md#mutex-spin
int thread_owner_resuming_locked(const RtThread *owner) {
    return owner->cur_core < 0 && owner->wait_kind == WK_MUTEX &&
           atomic_load_explicit(&owner->woken, memory_order_relaxed) && owner->wait_result == R_OK &&
           (atomic_load_explicit(&owner->polling, memory_order_relaxed) || (g_spin_handoff && !owner->has_pollers));
}

// The caller has already queued and released its virtual core. Only this waiter's flags leave G.
// doc: docs/dev/reference/threads.md#mutex-spin
static uint64_t poll_mutex_locked(RtThread *t, int *expired) {
    t->lock_owner->has_pollers = 1;
    atomic_store_explicit(&t->polling, 1, memory_order_relaxed);
    kern_unlock();
    uint64_t start = plat_now_ns();
    unsigned spins = 0;
    while (!atomic_load_explicit(&t->woken, memory_order_acquire) &&
           atomic_load_explicit(&t->polling, memory_order_relaxed)) {
        __builtin_ia32_pause();   // both supported host variants are x86-64
        if ((++spins & 15) == 0 && plat_now_ns() - start >= g_spin_ns) {
            *expired = 1;
            break;
        }
    }
    uint64_t elapsed = plat_now_ns() - start;
    kern_lock();
    atomic_store_explicit(&t->polling, 0, memory_order_relaxed);
    return elapsed;
}

int thread_sleep_on_timer(int on) { return __atomic_exchange_n(&g_sleep_timer, on != 0, __ATOMIC_RELAXED); }

// SleepThread's wait. A thread in it is in no wait list and in no core's queue, so nothing wakes it: it needs no
// condition variable, and G is free meanwhile. 0: the system has no such timer. doc: threads.md#sleepthread
static int timer_sleep_locked(uint64_t end) {
    if (!__atomic_load_n(&g_sleep_timer, __ATOMIC_RELAXED)) return 0;
    kern_unlock();
    int slept = plat_sleep_timer(end);
    plat_mutex_lock(&G);   // not kern_lock: its contention counts leave the end of a wait out, as a condition's
    return slept;
}

static void note_sleep(uint64_t late) {
    g_sleeps.n++;
    g_sleeps.late_ns += late;
    g_sleeps.over_ms += late > 1000000;
    if (late > g_sleeps.max_ns) g_sleeps.max_ns = late;
}

// doc: docs/dev/reference/threads.md#wait-counters
int thread_sleep_locked(RtThread *t, int64_t timeout_ns) {
    int kind = t->wait_kind;   // a condition waiter can be requeued on the mutex during this single sleep
    core_put_locked(t);
    int measuring = measure_waits();
    uint64_t parted = frame_parts_clock();   // the performance monitor's
    int poll = 0, resuming = 0;
    if (kind == WK_MUTEX && g_spin_ns) {
        RtThread *owner = t->lock_owner;
        resuming = thread_owner_resuming_locked(owner);
        poll = owner->cur_core >= 0 || resuming;
    }
    int expired = 0;
    uint64_t spin_ns = poll ? poll_mutex_locked(t, &expired) : 0;
    int skipped_sleep = poll && atomic_load_explicit(&t->woken, memory_order_relaxed);
    uint64_t start = timeout_ns >= 0 || measuring ? plat_now_ns() : 0;
    uint64_t end = timeout_ns >= 0 ? start + (uint64_t)timeout_ns : 0;
    while (!t->woken) {
        if (timeout_ns < 0) {
            plat_cond_wait(&t->cv, &G);
            continue;
        }
        uint64_t now = plat_now_ns();
        if (now >= end) {
            if (kind == WK_SLEEP) note_sleep(now - end);
            break;
        }
        if (kind == WK_SLEEP && timer_sleep_locked(end)) continue;
        plat_cond_wait_ns(&t->cv, &G, end - now);
    }
    int woke = t->woken;
    if (t->wait_kind == WK_SLEEP) t->n_sleep++;
    else t->n_wait++, t->n_timeout += !woke;
    // Retaking a core can release G. A timed-out waiter must already be unreachable by a signal or grant.
    if (!woke && t->wlink) sync_forget_locked(t);
    t->wait_kind = WK_NONE;
    uint64_t locked = t->unlock_request_ns ? plat_now_ns() : 0;
    core_take_locked(t);
    frame_parts_wait(kind == WK_SLEEP ? FRAME_PACING : FRAME_WAIT_THREADS, parted);
    if (!measuring) return woke;
    uint64_t resumed = plat_now_ns();
    if (!skipped_sleep) {
        g_wait_stats.sleeps[kind]++;
        g_wait_stats.asleep_ns[kind] += resumed - start;
    }
    if (poll) {
        g_wait_stats.spin_ns += spin_ns;
        g_wait_stats.spin_timeouts += expired && !skipped_sleep;
        g_wait_stats.spin_handovers += skipped_sleep && t->wait_result == R_OK;
        g_wait_stats.resuming_polls += resuming;
        g_wait_stats.resuming_grants += resuming && skipped_sleep && t->wait_result == R_OK;
    }
    if (t->handover_start_ns) {
        if (t->unlock_request_ns) {
            g_wait_stats.unlock_grants++;
            if ((g_wait_stats.unlock_grants & 63u) == 0) {
                if (g_nsamples < KERN_GRANT_SAMPLES)
                    g_samples[g_nsamples++] = (KernGrantSample){t->handover_start_ns, locked, t->key, plat_thread_id()};
                else g_samples_dropped++;
            }
            g_wait_stats.request_to_grant_ns += t->handover_start_ns - t->unlock_request_ns;
            g_wait_stats.grant_to_lock_ns += locked - t->handover_start_ns;
            g_wait_stats.lock_to_core_ns += resumed - locked;
            t->unlock_request_ns = 0;
        }
        record_handover(resumed - t->handover_start_ns);
        t->handover_start_ns = 0;
    }
    return woke;
}

// doc: docs/dev/reference/threads.md#wait-counters
void thread_wake_locked(RtThread *t, uint32_t result) {
    atomic_store_explicit(&t->wait_result, result, memory_order_relaxed);
    atomic_store_explicit(&t->woken, 1, memory_order_release);
    if (t->wait_kind == WK_MUTEX && result == R_OK && measure_waits()) t->handover_start_ns = plat_now_ns();
    // A polling waiter must reacquire G and check woken before it can enter the condition wait.
    if (!atomic_load_explicit(&t->polling, memory_order_relaxed)) plat_cond_signal(&t->cv);
}

void thread_yield(RtThread *t, int kind) {
    (void)kind;   // 0, -1 and -2 differ in core migration, which the virtual cores do not model
    kern_lock();
    t->n_yield++;
    int c = t->cur_core, other = 0;
    for (RtThread *w = core_wait; w && c >= 0; w = w->cnext)
        if ((w->mask >> c & 1) && w->prio <= t->prio) other = 1;
    if (other) {
        core_put_locked(t);
        core_take_locked(t);
    }
    kern_unlock();
    if (!other) plat_yield();
}

// ---- creation, start, exit. doc: docs/dev/reference/threads.md#creating-and-starting
static int thread_signaled(KObject *o) { return ((RtThread *)o)->state == TS_EXITED; }

static void thread_destroy(KObject *o) {
    RtThread *t = (RtThread *)o;
    // the host thread is gone (exited) or never started; the TLR is reused by the next thread
    mem_kernel_free(t->tlr, TLR_SIZE);
    kern_lock();
    sync_owner_gone_locked(t);   // threads blocked on a mutex it still owned (it exited holding it)
    for (RtThread **p = &g_threads; *p; p = &(*p)->all_next)
        if (*p == t) {
            *p = t->all_next;
            break;
        }
    kern_unlock();
    free(t->cpu);
    free(t);
}

static uint32_t check_prio(int sys, int prio) {
    const KProcessInfo *p = proc_of(sys);
    return prio < p->prio_hi || prio > p->prio_lo ? R_INVALID_PRIORITY : R_OK;
}

uint32_t thread_create(int sys, uint64_t entry, uint64_t arg, uint64_t stack_top, int prio, int core,
                       RtThread **out) {
    const KProcessInfo *p = proc_of(sys);
    if (check_prio(sys, prio)) return R_INVALID_PRIORITY;
    if (core == -2) core = p->main_core;   // IdealCoreUseProcessValue
    if (core < 0 || core >= 64 || !(p->core_mask >> core & 1)) return R_INVALID_CORE_ID;
    RtThread *t = calloc(1, sizeof *t);
    Cpu *c = calloc(1, sizeof *c);
    uint64_t tlr = mem_kernel_alloc(TLR_SIZE);
    if (!t || !c || !tlr) {
        free(t);
        free(c);
        mem_kernel_free(tlr, TLR_SIZE);
        return R_OUT_OF_RESOURCE;
    }
    kern_lock();
    if (!sys && g_alive >= THREAD_LIMIT) {
        kern_unlock();
        free(t);
        free(c);
        mem_kernel_free(tlr, TLR_SIZE);
        return R_LIMIT_REACHED;
    }
    if (!sys) g_alive++;
    obj_init(&t->obj, KO_THREAD, thread_destroy, thread_signaled);
    t->cpu = c;
    t->id = g_next_id++;
    t->entry = entry;
    t->arg = arg;
    t->stack_top = stack_top;
    t->prio = prio;
    t->sys = sys;
    t->ideal = core;
    t->mask = 1ull << core;
    t->cur_core = -1;
    t->tlr = tlr;
    t->state = TS_CREATED;
    c->thread = t;
    c->x[0] = arg;
    c->sp = stack_top;
    c->tpidrro = tlr;
    c->pc = entry;
    t->all_next = g_threads;
    g_threads = t;
    kern_unlock();
    *out = t;
    return R_OK;
}

// ---- the CPU account's labels. doc: docs/dev/reference/memory-budget.md#cpu-time
// The name the game gave the thread: the SDK keeps a pointer to the thread's nn::os::ThreadType at TLR + 0x1f8 and
// the type holds a pointer to its name. The offset of that pointer is not measured on this SDK: the two places the
// Switch 1 layouts put it (Atmosphere's os::ThreadType) are tried, and a name counts only when it is printable text
// in mapped guest memory; otherwise the thread has no name here.
static void guest_name(const RtThread *t, char *out, size_t n) {
    out[0] = 0;
    uint64_t type = 0, p = 0;
    if (!t->tlr || !mem_guest_ok(t->tlr + 0x1f8, 8, 0)) return;
    memcpy(&type, (void *)(uintptr_t)(t->tlr + 0x1f8), 8);
    static const uint32_t AT[] = {0x1a0, 0x1a8};
    for (int k = 0; k < 2 && !out[0]; k++) {
        if (!type || !mem_guest_ok(type + AT[k], 8, 0)) return;
        memcpy(&p, (void *)(uintptr_t)(type + AT[k]), 8);
        if (!p || !mem_guest_ok(p, 32, 0)) continue;
        const char *s = (const char *)(uintptr_t)p;
        size_t len = 0;
        while (len < 31 && s[len] >= 0x20 && s[len] < 0x7f) len++;
        if (len >= 2 && !s[len]) snprintf(out, n, "%s", s);
    }
}

static void label_of(const RtThread *t, char *out, size_t n) {   // G held
    char name[40];
    guest_name(t, name, sizeof name);
    uint64_t com = 0, res = 0;
    if (t->host_stack_hi) plat_mem_usage(t->host_stack_lo, t->host_stack_hi - t->host_stack_lo, &com, &res);
    snprintf(out, n, "game thread %#llx%s%s%s%s prio %d: %llu SVCs, %llu sleeps, %llu yields, %llu waits (%llu timed out), "
                     "host stack %llu KiB committed %llu in RAM",
             (unsigned long long)t->id, t->sys ? " (system)" : "", name[0] ? " '" : "", name, name[0] ? "'" : "", t->prio,
             (unsigned long long)t->nsvc, (unsigned long long)t->n_sleep, (unsigned long long)t->n_yield,
             (unsigned long long)t->n_wait, (unsigned long long)t->n_timeout, (unsigned long long)(com >> 10),
             (unsigned long long)(res >> 10));
}

enum { MAX_ENDED = 256 };
static struct { uint32_t host_id; char label[200]; } g_ended[MAX_ENDED];   // guest threads that exited (G)
static int g_nended;

int kern_thread_label(uint32_t os_id, char *out, size_t n) {
    int found = 0;
    kern_lock();
    for (RtThread *t = g_threads; t && !found; t = t->all_next)
        if (t->host_id == os_id && t->state != TS_EXITED) label_of(t, out, n), found = 1;
    for (int i = 0; i < g_nended && !found; i++)
        if (g_ended[i].host_id == os_id) snprintf(out, n, "%s", g_ended[i].label), found = 1;
    kern_unlock();
    return found;
}

static void host_main(void *p) {
    RtThread *t = p;
    tls_self = t;
    t->host_id = plat_thread_id();
    uint64_t stack_lo = 0, stack_hi = 0;   // the host stack this thread runs generated C on: a row of the account
    if (plat_thread_stack(&stack_lo, &stack_hi))
        ma_range(ma_row(MA_HOST, "host stacks of the guest threads", NULL), stack_lo, stack_hi - stack_lo);
    t->host_stack_lo = stack_lo, t->host_stack_hi = stack_hi;
    Cpu *c = t->cpu;
    rt_fpcr_sync(c);
    long long delay = cfg_int("thread-start-delay");   // development: a host thread that starts late
    if (delay > 0) plat_sleep_ns((uint64_t)delay * 1000000ull);
    if (!plat_setjmp(tls_exit)) {
        kern_lock();
        t->scheduled = 1;   // from here it holds a core or waits in the queue for one: StartThread may return
        if (t->start_done) {
            *t->start_done = 1;
            t->start_done = NULL;
            plat_cond_broadcast(&g_start_cv);
        }
        core_take_locked(t);
        kern_unlock();
        c->pc = t->entry;
        rt_dispatch(c);
        // On the console a thread entry has nowhere to return to (x30 is 0): the process faults at address 0.
        char where[64];
        rt_say("kernel: thread %#llx returned from its entry %s; the console faults there (address 0)",
               (unsigned long long)t->id, rt_guest_name(t->entry, where, sizeof where));
        kern_exit_process(71, "a guest thread returned from its entry");
    }
    // ExitThread resumes here after bookkeeping. The jump restores only the frame and stack.
}

// Horizon's StartThread puts the thread on the scheduler before it returns: a thread with a free core runs at once,
// one without waits in the queue, and either way it is there before its creator's next instruction. Here the thread
// runs on a host thread the system starts later; StartThread waits (G released) until that host thread has reached
// the scheduler, at most thread-start-wait ms. Without the wait the creator may go on long before the thread exists
// and reuse what it passed it: the boot's six unpackers read one record on main's stack
// (doc: docs/dev/reference/threads.md#creating-and-starting).
//
// Callers hold G and must hold nothing G's release would invalidate (svc_start_thread, kern_run_main,
// kern_sys_thread_start: each holds only the thread, whose own reference keeps it until it exits). The flag the wait
// reads is on the caller's stack: the thread may have run and ended by the time the caller looks again.
uint32_t thread_start_locked(RtThread *t) {
    if (t->state != TS_CREATED) return R_INVALID_STATE;
    t->state = TS_RUNNABLE;
    char name[32];
    snprintf(name, sizeof name, "guest-%llx", (unsigned long long)t->id);
    long long wait_ms = cfg_int("thread-start-wait");
    int done = 0;
    t->start_done = wait_ms > 0 ? &done : NULL;
    t->obj.refs++;   // the running thread holds itself until it exits
    t->host = plat_thread_start(host_main, t, HOST_STACK, name);
    if (!t->host) {
        t->state = TS_CREATED;
        t->start_done = NULL;
        t->obj.refs--;
        return R_OUT_OF_RESOURCE;
    }
    plat_thread_detach(t->host);
    t->host = NULL;
    if (wait_ms <= 0) return R_OK;
    uint64_t start = plat_now_ns(), end = start + (uint64_t)wait_ms * 1000000ull;
    for (uint64_t now = start; !done && now < end; now = plat_now_ns()) plat_cond_wait_ns(&g_start_cv, &G, end - now);
    if (!done) {
        // Not there yet, so it has not run: its own reference keeps t. It will reach the scheduler later.
        t->start_done = NULL;
        rt_say("kernel: thread %#llx did not reach the scheduler within %lld ms of StartThread; StartThread returns "
               "without it (thread-start-wait, threads.md#creating-and-starting)",
               (unsigned long long)t->id, wait_ms);
    }
    return R_OK;
}

int kern_thread_scheduled(uint32_t handle) {
    kern_lock();
    RtThread *t = (RtThread *)handle_get_locked(handle, KO_THREAD);
    int r = t ? t->scheduled : -1;
    kern_unlock();
    return r;
}

void thread_exit_self(void) {
    RtThread *t = kern_self();
    kern_lock();
    if (g_nended < MAX_ENDED) {   // its label stays for the CPU account
        g_ended[g_nended].host_id = t->host_id;
        label_of(t, g_ended[g_nended].label, sizeof g_ended[g_nended].label);
        g_nended++;
    }
    t->state = TS_EXITED;
    if (!t->sys) g_alive--;
    sync_forget_locked(t);
    core_put_locked(t);
    obj_wake_waiters(&t->obj);
    kern_unlock();
    if (t->host_stack_hi) ma_range_gone(t->host_stack_lo);   // the host stack leaves the memory account with its thread
    tls_self = NULL;
    kern_obj_unref(&t->obj);
    plat_longjmp(tls_exit);
}

uint32_t thread_set_priority_locked(RtThread *t, int prio) {
    if (check_prio(t->sys, prio)) return R_INVALID_PRIORITY;
    t->prio = prio;
    return R_OK;
}

// svcSetThreadCoreMask's checks, as Horizon makes them (Atmosphère mesosphere, svc_thread.cpp SetThreadCoreMask and
// KThread::SetCoreMask). doc: docs/dev/reference/threads.md#core-masks
uint32_t thread_set_core_mask_locked(RtThread *t, int ideal, uint64_t mask) {
    const KProcessInfo *p = proc_of(t->sys);
    if (ideal == -2) {
        ideal = p->main_core;
        mask = 1ull << ideal;
    } else {
        if (mask == 0) return R_INVALID_COMBINATION;
        if (mask & ~p->core_mask) return R_INVALID_CORE_ID;
        if (ideal >= 0) {
            if (ideal >= 64 || !(p->core_mask >> ideal & 1)) return R_INVALID_CORE_ID;
            if (!(mask >> ideal & 1)) return R_INVALID_COMBINATION;
        } else if (ideal != -3 && ideal != -1) {
            return R_INVALID_CORE_ID;
        }
    }
    if (ideal == -3) {   // IdealCoreNoUpdate: keep it, unless the new mask leaves it out
        ideal = t->ideal;
        if (ideal >= 0 && !(mask >> ideal & 1)) ideal = 63 - __builtin_clzll(mask);
    }
    t->ideal = ideal;
    t->mask = mask;
    if (t->cur_core >= 0 && !(mask >> t->cur_core & 1)) __atomic_store_n(&t->cpu->preempt, 1, __ATOMIC_RELEASE);
    return R_OK;
}

// ---- the process. doc: docs/dev/reference/kernel.md#the-process
static PlatMutex g_exit_lock = PLAT_MUTEX_INIT;
static void (*g_exit_hook)(int code);

void kern_set_exit_hook(void (*fn)(int code)) { g_exit_hook = fn; }

void kern_exit_process(int code, const char *why) {
    plat_mutex_lock(&g_exit_lock);   // the first exit wins; any other thread stops here
    rt_say("kernel: process exit %d: %s", code, why);
    if (g_sleeps.n)   // read without G, which a thread that ends the process may hold
        rt_log("kernel: %llu SleepThread waits ended %.3f ms late on average, %.3f ms at worst, %llu over 1 ms "
               "(sleep-timer %d)", (unsigned long long)g_sleeps.n, g_sleeps.late_ns / 1e6 / (double)g_sleeps.n,
               g_sleeps.max_ns / 1e6, (unsigned long long)g_sleeps.over_ms, g_sleep_timer);
    if (g_exit_hook) g_exit_hook(code);
    log_flush();
    plat_exit(code);
}

void kern_run_main(uint64_t entry) {
    uint64_t top = mem_map_main_stack(g_proc.main_stack_size);
    RtThread *t;
    uint32_t r = thread_create(0, entry, 0, top, g_proc.main_priority, g_proc.main_core, &t);
    uint32_t h = 0;
    if (!r) {
        kern_lock();
        r = handle_add_locked(&t->obj, &h);
        t->self_handle = h;
        t->cpu->x[1] = h;   // Horizon starts the main thread with x0 = 0 and x1 = its own handle
        if (!r) r = thread_start_locked(t);
        kern_unlock();
    }
    if (r) {
        rt_say("kernel: the main thread could not start (%#x)", r);
        kern_exit_process(70, "no main thread");
    }
    rt_log("kernel: main thread id %#llx handle %#x priority %d core %d stack [%#llx, %#llx)",
           (unsigned long long)t->id, h, t->prio, t->ideal,
           (unsigned long long)(top - g_proc.main_stack_size), (unsigned long long)top);
    for (;;) plat_sleep_ns(1000000000ull);   // the process ends through kern_exit_process, from any thread
}

uint32_t kern_sys_thread_start(uint64_t entry, uint64_t arg, uint64_t stack_top, int prio, uint32_t *handle) {
    RtThread *t;
    uint32_t r = thread_create(1, entry, arg, stack_top, prio, -2, &t), h = 0;
    if (r) return r;
    kern_lock();
    r = handle_add_locked(&t->obj, &h);
    t->self_handle = h;
    if (!r) r = thread_start_locked(t);
    kern_unlock();
    kern_obj_unref(&t->obj);   // the handle holds it
    if (!r && handle) *handle = h;
    rt_log("kernel: system thread %#llx entry %#llx prio %d -> %#x", (unsigned long long)t->id,
           (unsigned long long)entry, prio, r);
    return r;
}

int kern_self_is_system(void) {
    RtThread *t = kern_self();
    return t && t->sys;
}

uint32_t kern_self_handle_value(void) {
    RtThread *t = kern_self();
    return t ? t->self_handle : 0;
}

void kern_dump_threads(void) {
    kern_lock();
    for (RtThread *t = g_threads; t; t = t->all_next) {
        char where[80];
        rt_say("  thread %#llx%s prio %d core %d/%d mask %#llx state %d wait %d last svc %#x at %s (%llu svcs)",
               (unsigned long long)t->id, t->sys ? " (system)" : "", t->prio, t->cur_core, t->ideal,
               (unsigned long long)t->mask, t->state, t->wait_kind, t->last_svc,
               rt_guest_name(t->last_pc, where, sizeof where),
               (unsigned long long)t->nsvc);
    }
    kern_unlock();
}
