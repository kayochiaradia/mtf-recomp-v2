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

#include "base/log.h"
#include "base/result.h"
#include "kern_int.h"
#include "memory/mem.h"

#define HOST_STACK (256ull << 20)   // reserved per guest thread: lifted code nests one C frame per guest call
#define THREAD_LIMIT 96             // the application's thread resource limit (nxnative's FreeThreadCount figure)
#define FIRST_THREAD_ID 0x51

static PlatMutex G = PLAT_MUTEX_INIT;
static KProcessInfo g_proc;
// The system process: the console's system modules run their own threads on cores the application does not have. Here
// it holds the threads that run console server code the SDK carries (the audio renderer's server, audio_server.c). Its
// NPDM is not known: the kernel's whole priority range and the two cores the application lacks are assumptions.
// doc: docs/dev/reference/threads.md#the-system-process
static const KProcessInfo g_sys = {.main_priority = 16, .main_core = 6, .prio_hi = 0, .prio_lo = 63, .core_mask = 0xc0};
static const KProcessInfo *proc_of(int sys) { return sys ? &g_sys : &g_proc; }
static _Thread_local RtThread *tls_self;
RtThread *g_threads;
static int g_alive;
static uint64_t g_next_id = FIRST_THREAD_ID;

void kern_lock(void) { plat_mutex_lock(&G); }
void kern_unlock(void) { plat_mutex_unlock(&G); }
RtThread *kern_self(void) { return tls_self; }
RtThread *kern_thread_of(Cpu *c) { return (RtThread *)c->thread; }
const KProcessInfo *kern_process(void) { return &g_proc; }
uint64_t kern_process_id(void) { return 0x81; }   // an application's process id; system processes take the low ids

void kern_init(const KProcessInfo *p) { g_proc = *p; }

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
int thread_sleep_locked(RtThread *t, int64_t timeout_ns) {
    core_put_locked(t);
    uint64_t end = timeout_ns >= 0 ? plat_now_ns() + (uint64_t)timeout_ns : 0;
    while (!t->woken) {
        if (timeout_ns < 0) {
            plat_cond_wait(&t->cv, &G);
            continue;
        }
        uint64_t now = plat_now_ns();
        if (now >= end) break;
        plat_cond_wait_ns(&t->cv, &G, end - now);
    }
    int woke = t->woken;
    t->wait_kind = WK_NONE;
    core_take_locked(t);
    return woke;
}

void thread_wake_locked(RtThread *t, uint32_t result) {
    t->wait_result = result;
    t->woken = 1;
    plat_cond_signal(&t->cv);
}

void thread_yield(RtThread *t, int kind) {
    (void)kind;   // 0, -1 and -2 differ in core migration, which the virtual cores do not model
    kern_lock();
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

static void host_main(void *p) {
    RtThread *t = p;
    tls_self = t;
    Cpu *c = t->cpu;
    rt_fpcr_sync(c);
    if (!plat_setjmp(t->exit_jb)) {
        kern_lock();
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
    // ExitThread came here through plat_longjmp: the host thread ends
}

uint32_t thread_start_locked(RtThread *t) {
    if (t->state != TS_CREATED) return R_INVALID_STATE;
    t->state = TS_RUNNABLE;
    char name[32];
    snprintf(name, sizeof name, "guest-%llx", (unsigned long long)t->id);
    t->obj.refs++;   // the running thread holds itself until it exits
    t->host = plat_thread_start(host_main, t, HOST_STACK, name);
    if (!t->host) {
        t->state = TS_CREATED;
        t->obj.refs--;
        return R_OUT_OF_RESOURCE;
    }
    plat_thread_detach(t->host);
    t->host = NULL;
    return R_OK;
}

void thread_exit_self(void) {
    RtThread *t = kern_self();
    kern_lock();
    t->state = TS_EXITED;
    if (!t->sys) g_alive--;
    sync_forget_locked(t);
    core_put_locked(t);
    obj_wake_waiters(&t->obj);
    kern_unlock();
    kern_obj_unref(&t->obj);   // the reference the running thread held (thread_start_locked)
    plat_longjmp(t->exit_jb);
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
