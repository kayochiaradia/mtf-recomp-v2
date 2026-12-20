// Self-tests of handles, events and the synchronization SVCs: ArbitrateLock / ArbitrateUnlock (the SDK's mutex),
// WaitProcessWideKeyAtomic / SignalProcessWideKey (its condition variable), WaitForAddress / SignalToAddress.
// doc: docs/dev/reference/threads.md#how-to-test-it
#include <string.h>

#include "base/cfg.h"
#include "base/log.h"
#include "base/result.h"
#include "kernel/kern_int.h"
#include "kernel/wait_stats.h"
#include "selftest.h"

#define W 0x40000000u   // the waiters bit of a mutex word

static uint32_t ld(uint64_t a) { return __atomic_load_n((uint32_t *)(uintptr_t)a, __ATOMIC_ACQUIRE); }
static int cas(uint64_t a, uint32_t *expect, uint32_t v) {
    return __atomic_compare_exchange_n((uint32_t *)(uintptr_t)a, expect, v, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}

// The SDK's mutex (nn::os InternalCriticalSection): the owner's handle in the word, the waiters bit when contended.
static void lock(Cpu *c, uint64_t a, uint32_t tag) {
    for (;;) {
        uint32_t v = 0;
        if (cas(a, &v, tag)) return;
        if (!(v & W)) {
            uint32_t want = v | W;
            if (!cas(a, &v, want)) continue;
            v = want;
        }
        uint64_t r = st_svc(c, 0x1A, 3, (uint64_t)(v & ~W), a, (uint64_t)tag);
        if (r != 0 && r != R_INVALID_HANDLE) st_fail(__FILE__, __LINE__, "ArbitrateLock result", r, 0);
        if ((ld(a) & ~W) == tag) return;
    }
}

static void unlock(Cpu *c, uint64_t a, uint32_t tag) {
    uint32_t v = tag;
    if (cas(a, &v, 0)) return;
    CHECK_EQ(st_svc(c, 0x1B, 1, a), 0);
}

static void t_events(Cpu *c) {
    CHECK_EQ(st_svc(c, 0x45, 0), 0);
    uint32_t w = (uint32_t)c->x[1], r = (uint32_t)c->x[2];
    CHECK(w != r);
    uint64_t hs = st_alloc(0x1000);
    *(uint32_t *)(uintptr_t)hs = r;
    CHECK_EQ(st_svc(c, 0x18, 4, (uint64_t)0, hs, (uint64_t)1, (uint64_t)0), R_TIMED_OUT);
    CHECK_EQ(st_svc(c, 0x11, 1, (uint64_t)w), 0);
    CHECK_EQ(st_svc(c, 0x18, 4, (uint64_t)0, hs, (uint64_t)1, (uint64_t)0), 0);
    CHECK_EQ(c->x[1], 0);   // index of the signalled handle
    CHECK_EQ(st_svc(c, 0x18, 4, (uint64_t)0, hs, (uint64_t)1, (uint64_t)0), 0);   // stays signalled until cleared
    CHECK_EQ(st_svc(c, 0x17, 1, (uint64_t)r), 0);                                  // ResetSignal on the readable side
    CHECK_EQ(st_svc(c, 0x18, 4, (uint64_t)0, hs, (uint64_t)1, (uint64_t)0), R_TIMED_OUT);
    CHECK_EQ(st_svc(c, 0x17, 1, (uint64_t)r), R_INVALID_STATE);                    // not signalled
    CHECK_EQ(st_svc(c, 0x11, 1, (uint64_t)r), R_INVALID_HANDLE);                   // the readable side cannot signal
    CHECK_EQ(st_svc(c, 0x16, 1, (uint64_t)w), 0);
    CHECK_EQ(st_svc(c, 0x16, 1, (uint64_t)r), 0);
    CHECK_EQ(st_svc(c, 0x16, 1, (uint64_t)r), R_INVALID_HANDLE);                   // closed already
    // the pseudo-handle of the current thread
    CHECK_EQ(st_svc(c, 0x25, 2, (uint64_t)0, (uint64_t)0xFFFF8000), 0);
    CHECK(c->x[1] != 0);
}

typedef struct {
    uint64_t mutex;          // guest address of the mutex word
    uint32_t handles[2];     // the workers' own handles (their mutex tags)
    uint64_t counter;
    int per_thread;
} MutexJob;

static void mutex_worker(Cpu *c) {
    uint64_t a = c->x[0];
    MutexJob *j = (MutexJob *)(uintptr_t)a;
    // which worker: wait until the starter has written our handle
    CHECK_EQ(st_svc(c, 0x25, 2, (uint64_t)0, (uint64_t)0xFFFF8000), 0);
    uint32_t tag = 0;
    while (!tag) {
        for (int i = 0; i < 2; i++) {
            uint32_t h = __atomic_load_n(&j->handles[i], __ATOMIC_ACQUIRE);
            uint64_t id = c->x[1];
            if (h && st_svc(c, 0x25, 2, (uint64_t)0, (uint64_t)h) == 0 && c->x[1] == id) tag = h;
            c->x[1] = id;
        }
        if (!tag) st_svc(c, 0x0B, 1, (uint64_t)0);
    }
    for (int i = 0; i < j->per_thread; i++) {
        lock(c, j->mutex, tag);
        uint64_t v = j->counter;   // not atomic: only the mutex makes this right
        if ((i & 63) == 0) st_svc(c, 0x0B, 1, (uint64_t)0);
        j->counter = v + 1;
        unlock(c, j->mutex, tag);
    }
    st_svc(c, 0x0A, 0);   // ExitThread
}

static void t_mutex(Cpu *c) {
    uint64_t a = st_alloc(0x1000);
    MutexJob *j = (MutexJob *)(uintptr_t)a;
    j->mutex = st_alloc(0x1000);
    j->per_thread = 20000;
    uint32_t h0 = st_thread(c, mutex_worker, a, 44, 1);
    uint32_t h1 = st_thread(c, mutex_worker, a, 44, 2);
    __atomic_store_n(&j->handles[0], h0, __ATOMIC_RELEASE);
    __atomic_store_n(&j->handles[1], h1, __ATOMIC_RELEASE);
    uint64_t hs = st_alloc(0x1000);
    for (int i = 0; i < 2; i++) {
        *(uint32_t *)(uintptr_t)hs = i ? h1 : h0;
        CHECK_EQ(st_svc(c, 0x18, 4, (uint64_t)0, hs, (uint64_t)1, (uint64_t)-1), 0);   // the thread ended
    }
    CHECK_EQ(j->counter, 2ull * (uint64_t)j->per_thread);
    CHECK_EQ(ld(j->mutex), 0);
    st_svc(c, 0x16, 1, (uint64_t)h0);
    st_svc(c, 0x16, 1, (uint64_t)h1);
}

enum { HANDOVER_ROUNDS = 4 };
typedef struct {
    uint32_t mutex;
    uint64_t hold_ns;
} HandoverJob;

static void handover_worker(Cpu *c) {
    uint64_t addr = c->x[0];   // the mutex is the first word
    HandoverJob *job = (HandoverJob *)(uintptr_t)addr;
    uint32_t tag = kern_self_handle_value();
    for (int i = 0; i < HANDOVER_ROUNDS; i++) {
        lock(c, addr, tag);
        unlock(c, addr, tag);
    }
    // Main is awake but cannot resume until this worker gives up their shared virtual core.
    uint64_t start = plat_now_ns();
    plat_sleep_ns(2000000);
    job->hold_ns = plat_now_ns() - start;
    st_svc(c, 0x0A, 0);
}

// doc: docs/dev/reference/threads.md#wait-counters
static void t_wait_stats(Cpu *c) {
    uint64_t addr = st_alloc(sizeof(HandoverJob));
    uint32_t tag = kern_self_handle_value();
    lock(c, addr, tag);
    KernWaitStats before = {0}, after = {0}, idle = {0};
    uint64_t max_ns = 0;
    CHECK(kern_wait_stats_read(&before, &max_ns));
    uint32_t worker = st_thread(c, handover_worker, addr, 44, (int)st_svc(c, 0x10, 0));
    // On one core, seeing W after a yield proves the worker reached its kernel sleep. After each grant the owner
    // tries to take the mutex again while the grantee still needs that core. Each round forces two hand-overs.
    while (!(ld(addr) & W)) st_svc(c, 0x0B, 1, 0);
    for (int i = 0; i < HANDOVER_ROUNDS; i++) {
        unlock(c, addr, tag);
        lock(c, addr, tag);
    }
    unlock(c, addr, tag);
    CHECK(kern_wait_stats_read(&after, &max_ns));
    uint64_t slept = after.sleeps[WK_MUTEX] - before.sleeps[WK_MUTEX];
    CHECK_EQ(slept + after.spin_handovers - before.spin_handovers, 2 * HANDOVER_ROUNDS);
    CHECK_EQ(after.handovers - before.handovers, 2 * HANDOVER_ROUNDS);
    uint64_t hold_ns = ((HandoverJob *)(uintptr_t)addr)->hold_ns;
    CHECK(hold_ns > 0 && max_ns >= hold_ns);
    CHECK(after.handover_max_ns >= max_ns);
    CHECK(after.handover_ns - before.handover_ns >= max_ns);
    CHECK_EQ(after.unlock_grants - before.unlock_grants, after.handovers - before.handovers);
    CHECK(after.request_to_grant_ns > before.request_to_grant_ns);
    CHECK_EQ(after.grant_to_lock_ns - before.grant_to_lock_ns + after.lock_to_core_ns - before.lock_to_core_ns,
             after.handover_ns - before.handover_ns);
    if (after.spin_ns == before.spin_ns)
        CHECK(after.asleep_ns[WK_MUTEX] - before.asleep_ns[WK_MUTEX] >= after.handover_ns - before.handover_ns);
    else if (slept) CHECK(after.asleep_ns[WK_MUTEX] > before.asleep_ns[WK_MUTEX]);
    uint64_t count = 0;
    for (int i = 0; i < HANDOVER_BUCKETS; i++) count += after.histogram[i] - before.histogram[i];
    CHECK_EQ(count, after.handovers - before.handovers);
    CHECK(kern_wait_stats_read(&idle, &max_ns));
    CHECK_EQ(max_ns, 0);
    CHECK_EQ(idle.handover_ns, after.handover_ns);
    CHECK_EQ(idle.sleeps[WK_MUTEX], after.sleeps[WK_MUTEX]);
    CHECK_EQ(st_svc(c, 0x16, 1, worker), 0);

    // A poll and then a timeout of each remaining kind: only the second call sleeps.
    uint64_t key = st_alloc(4);
    for (int ns = 0; ns <= 1000000; ns += 1000000) {
        lock(c, addr, tag);
        CHECK_EQ(st_svc(c, 0x1C, 4, addr, key, tag, ns), R_TIMED_OUT);
        CHECK_EQ(st_svc(c, 0x34, 4, addr, 2, 0, ns), R_TIMED_OUT);
        CHECK_EQ(st_svc(c, 0x18, 4, 0, 0, 0, ns), R_TIMED_OUT);
        st_svc(c, 0x0B, 1, ns);   // zero yields
    }
    CHECK(kern_wait_stats_read(&after, &max_ns));
    for (int k = 1; k < WK_COUNT; k++) {
        CHECK_EQ(after.sleeps[k] - idle.sleeps[k], k != WK_MUTEX);
        if (k != WK_MUTEX) CHECK(after.asleep_ns[k] > idle.asleep_ns[k]);
    }
    CHECK_EQ(max_ns, 0);
}

typedef struct {
    uint64_t mutex, key;
    uint32_t tag_consumer;
    uint32_t flag, seen;
} CvJob;

static void cv_consumer(Cpu *c) {
    CvJob *j = (CvJob *)(uintptr_t)c->x[0];
    while (!__atomic_load_n(&j->tag_consumer, __ATOMIC_ACQUIRE)) st_svc(c, 0x0B, 1, (uint64_t)0);
    uint32_t tag = j->tag_consumer;
    lock(c, j->mutex, tag);
    while (!j->flag) {
        uint64_t r = st_svc(c, 0x1C, 4, j->mutex, j->key, (uint64_t)tag, (uint64_t)-1);
        CHECK(r == 0);
        // the kernel gave the mutex back before returning
        CHECK_EQ(ld(j->mutex) & ~W, tag);
    }
    j->seen = 1;
    unlock(c, j->mutex, tag);
    st_svc(c, 0x0A, 0);
}

static void t_condvar(Cpu *c) {
    uint64_t a = st_alloc(0x1000);
    CvJob *j = (CvJob *)(uintptr_t)a;
    j->mutex = st_alloc(0x1000);
    j->key = st_alloc(0x1000);
    uint32_t h = st_thread(c, cv_consumer, a, 44, 3);
    __atomic_store_n(&j->tag_consumer, h, __ATOMIC_RELEASE);
    // give the consumer time to block on the condition variable
    for (int i = 0; i < 200 && !*(volatile uint32_t *)(uintptr_t)j->key; i++) st_svc(c, 0x0B, 1, (uint64_t)1000000);
    CHECK_EQ(*(uint32_t *)(uintptr_t)j->key, 1);   // the kernel marks the key while a thread waits on it
    uint32_t owner = kern_self_handle_value();
    lock(c, j->mutex, owner);
    st_svc(c, 0x1D, 2, j->key + 256, (uint64_t)1);   // same bucket, another key
    CHECK_EQ(ld(j->key), 1);
    CHECK_EQ(ld(j->mutex), owner);
    st_svc(c, 0x1D, 2, j->key, (uint64_t)1);
    CHECK_EQ(ld(j->mutex), owner | W);   // moved from the condition queue to this owner's mutex queue
    unlock(c, j->mutex, owner);
    // The predicate is still false, so the consumer waits again. Signal this time with the mutex free.
    for (int i = 0; i < 200 && !ld(j->key); i++) st_svc(c, 0x0B, 1, (uint64_t)1000000);
    CHECK_EQ(ld(j->key), 1);
    j->flag = 1;
    st_svc(c, 0x1D, 2, j->key, (uint64_t)1);
    uint64_t hs = st_alloc(0x1000);
    *(uint32_t *)(uintptr_t)hs = h;
    CHECK_EQ(st_svc(c, 0x18, 4, (uint64_t)0, hs, (uint64_t)1, (uint64_t)-1), 0);
    CHECK_EQ(j->seen, 1);
    CHECK_EQ(*(uint32_t *)(uintptr_t)j->key, 0);   // no waiter left
    // a timed wait with nobody to signal: TimedOut, and the mutex stays released (the caller locks it again, as
    // the SDK does after a timeout; Horizon's kernel re-takes it only for a signalled waiter)
    uint64_t m = st_alloc(0x1000), k = st_alloc(0x1000);
    uint32_t tag = h;   // any valid thread handle works as a tag for a mutex only this thread uses
    lock(c, m, tag);
    CHECK_EQ(st_svc(c, 0x1C, 4, m, k, (uint64_t)tag, (uint64_t)1000000), R_TIMED_OUT);
    CHECK_EQ(ld(m), 0);
    // the key keeps its waiters flag (mesosphere's KConditionVariable clears it only in Signal, when it finds no
    // waiter left); a signal with nobody waiting clears it
    CHECK_EQ(*(uint32_t *)(uintptr_t)k, 1);
    st_svc(c, 0x1D, 2, k, (uint64_t)1);
    CHECK_EQ(*(uint32_t *)(uintptr_t)k, 0);
    st_svc(c, 0x16, 1, (uint64_t)h);
}

typedef struct { uint64_t addr; uint32_t result; } ArbJob;

static void arb_waiter(Cpu *c) {
    ArbJob *j = (ArbJob *)(uintptr_t)c->x[0];
    j->result = (uint32_t)st_svc(c, 0x34, 4, j->addr, (uint64_t)2, (uint64_t)5, (uint64_t)-1);   // WaitIfEqual 5
    st_svc(c, 0x0A, 0);
}

static void arb_timeout(Cpu *c) {
    ArbJob *j = (ArbJob *)(uintptr_t)c->x[0];
    j->result = (uint32_t)st_svc(c, 0x34, 4, j->addr, 2, 0, 1000000);
    st_svc(c, 0x0A, 0);
}

static void t_arbiter(Cpu *c) {
    uint64_t a = st_alloc(0x1000);
    *(int32_t *)(uintptr_t)a = 5;
    CHECK_EQ(st_svc(c, 0x34, 4, a, (uint64_t)2, (uint64_t)4, (uint64_t)-1), R_INVALID_STATE);   // value differs
    CHECK_EQ(st_svc(c, 0x34, 4, a, (uint64_t)2, (uint64_t)5, (uint64_t)0), R_TIMED_OUT);
    CHECK_EQ(st_svc(c, 0x34, 4, a, (uint64_t)0, (uint64_t)5, (uint64_t)0), R_INVALID_STATE);    // 5 < 5 is false
    CHECK_EQ(st_svc(c, 0x34, 4, a, (uint64_t)0, (uint64_t)6, (uint64_t)0), R_TIMED_OUT);        // 5 < 6
    CHECK_EQ(st_svc(c, 0x34, 4, a, (uint64_t)1, (uint64_t)6, (uint64_t)0), R_TIMED_OUT);        // decrements first
    CHECK_EQ(*(int32_t *)(uintptr_t)a, 4);
    CHECK_EQ(st_svc(c, 0x34, 4, a, (uint64_t)9, (uint64_t)0, (uint64_t)0), R_INVALID_ENUM_VALUE);
    *(int32_t *)(uintptr_t)a = 5;
    uint64_t jb = st_alloc(0x1000);
    ArbJob *j = (ArbJob *)(uintptr_t)jb;
    j->addr = a;
    j->result = 0xffffffff;
    uint32_t h = st_thread(c, arb_waiter, jb, 44, 4);
    st_svc(c, 0x0B, 1, (uint64_t)20000000);   // let it wait
    // The colliding address has no waiter, so type 2 adds one there.
    CHECK_EQ(st_svc(c, 0x35, 4, a + 256, (uint64_t)2, (uint64_t)0, (uint64_t)1), R_OK);
    CHECK_EQ(ld(a + 256), 1);
    // SignalAndIncrementIfEqual with the wrong value: nothing happens
    CHECK_EQ(st_svc(c, 0x35, 4, a, (uint64_t)1, (uint64_t)7, (uint64_t)1), R_INVALID_STATE);
    CHECK_EQ(*(int32_t *)(uintptr_t)a, 5);
    CHECK_EQ(st_svc(c, 0x35, 4, a, (uint64_t)1, (uint64_t)5, (uint64_t)1), 0);   // 5 -> 6, wakes one
    CHECK_EQ(*(int32_t *)(uintptr_t)a, 6);
    uint64_t hs = st_alloc(0x1000);
    *(uint32_t *)(uintptr_t)hs = h;
    CHECK_EQ(st_svc(c, 0x18, 4, (uint64_t)0, hs, (uint64_t)1, (uint64_t)-1), 0);
    CHECK_EQ(j->result, 0);
    // SignalAndModifyByWaitingCountIfEqual with no waiter: value + 1, whatever the count (mesosphere's
    // KAddressArbiter; doc: docs/dev/reference/threads.md#address-arbiter)
    CHECK_EQ(st_svc(c, 0x35, 4, a, (uint64_t)2, (uint64_t)6, (uint64_t)1), 0);
    CHECK_EQ(*(int32_t *)(uintptr_t)a, 7);
    CHECK_EQ(st_svc(c, 0x35, 4, a, (uint64_t)2, (uint64_t)7, (uint64_t)0), 0);
    CHECK_EQ(*(int32_t *)(uintptr_t)a, 8);
    st_svc(c, 0x16, 1, (uint64_t)h);
    // Hold the worker's only virtual core past its timeout. The signal must see zero waiters even
    // though the worker cannot return from its SVC until we join it.
    j->addr = a + 8;
    h = st_thread(c, arb_timeout, jb, 44, (int)st_svc(c, 0x10, 0));
    st_svc(c, 0x0B, 1, 0);
    uint64_t start = plat_now_ns();
    for (;;) {
        kern_lock();
        RtThread *t = (RtThread *)handle_get_locked(h, KO_THREAD);
        int expired = t && t->n_timeout && t->wait_kind == WK_NONE;
        kern_unlock();
        if (expired) break;
        if (plat_now_ns() - start > 5000000000ull) rt_fatal("selftest: address wait never timed out");
        plat_sleep_ns(100000);
    }
    CHECK_EQ(st_svc(c, 0x35, 4, j->addr, 2, 0, 1), R_OK);
    CHECK_EQ(ld(j->addr), 1);
    *(uint32_t *)(uintptr_t)hs = h;
    CHECK_EQ(st_svc(c, 0x18, 4, 0, hs, 1, 5000000000ull), R_OK);
    CHECK_EQ(j->result, R_TIMED_OUT);
    st_svc(c, 0x16, 1, h);
}

enum { SPIN_ROUNDS = 12 };
typedef struct {
    uint32_t mutex, counter, order[2 * SPIN_ROUNDS], count;
} SpinMutex;

typedef struct {
    SpinMutex *mutex;
    atomic_int go, done;
    int cancel;
} SpinWorker;

// The owner keeps running while arranging contention. A broken queue fails the test with its blocked phase.
static void await_step(atomic_int *step, int want) {
    uint64_t start = plat_now_ns();
    while (atomic_load_explicit(step, memory_order_acquire) < want) {
        if (plat_now_ns() - start > 5000000000ull) rt_fatal("selftest: mutex-spin step %d timed out", want);
        __builtin_ia32_pause();
    }
}

static void join_spin_worker(Cpu *c, uint32_t h, uint64_t slot) {
    *(uint32_t *)(uintptr_t)slot = h;
    CHECK_EQ(st_svc(c, 0x18, 4, 0, slot, 1, 5000000000ull), R_OK);
    CHECK_EQ(st_svc(c, 0x16, 1, h), R_OK);
}

static void spin_worker(Cpu *c) {
    SpinWorker *w = (SpinWorker *)(uintptr_t)c->x[0];
    SpinMutex *m = w->mutex;
    uint32_t tag = kern_self_handle_value();
    for (int i = 1; i <= SPIN_ROUNDS; i++) {
        await_step(&w->go, i);
        lock(c, (uintptr_t)m, tag);
        m->order[m->count++] = ld((uintptr_t)m);
        m->counter++;
        unlock(c, (uintptr_t)m, tag);
        if (w->cancel) {
            CHECK_EQ(st_svc(c, 0x18, 4, 0, 0, 0, 1000000), R_CANCELLED);
            CHECK_EQ(st_svc(c, 0x18, 4, 0, 0, 0, 1), R_TIMED_OUT);
        }
        atomic_store_explicit(&w->done, i, memory_order_release);
    }
    st_svc(c, 0x0A, 0);
}

// Seeing the guest's waiters bit alone doesn't prove a thread has entered arbitration.
static int queued(uint32_t handle, int require_sleep) {
    uint64_t start = plat_now_ns();
    for (;;) {
        kern_lock();
        RtThread *t = (RtThread *)handle_get_locked(handle, KO_THREAD);
        int polling = t && atomic_load_explicit(&t->polling, memory_order_relaxed);
        int waiting = t && t->wait_kind == WK_MUTEX && !t->woken && (!require_sleep || !polling);
        kern_unlock();
        if (waiting) return polling;
        if (plat_now_ns() - start > 5000000000ull) rt_fatal("selftest: mutex-spin waiter failed to queue");
        __builtin_ia32_pause();
    }
}

static void queue_worker(Cpu *c) {
    uint64_t addr = c->x[0];
    SpinMutex *m = (SpinMutex *)(uintptr_t)addr;
    uint32_t tag = kern_self_handle_value();
    lock(c, addr, tag);
    m->order[m->count++] = ld(addr);
    unlock(c, addr, tag);
    st_svc(c, 0x0A, 0);
}

// Transferring one of two mutexes held by the same owner must leave the other queue intact.
// doc: docs/dev/reference/threads.md#mutexes-and-condition-variables
static void t_mutex_queues(Cpu *c) {
    uint64_t a = st_alloc(sizeof(SpinMutex)), b = st_alloc(sizeof(SpinMutex)), slot = st_alloc(4);
    SpinMutex *first = (SpinMutex *)(uintptr_t)a, *other = (SpinMutex *)(uintptr_t)b;
    uint32_t owner = kern_self_handle_value(), h[4];
    lock(c, a, owner);
    lock(c, b, owner);
    for (int i = 0; i < 4; i++) {
        h[i] = st_thread(c, queue_worker, i == 1 ? b : a, 44, i + 1);
        queued(h[i], 1);
    }
    unlock(c, a, owner);
    for (int i = 0; i < 4; i++)
        if (i != 1) join_spin_worker(c, h[i], slot);
    CHECK_EQ(first->count, 3);
    CHECK_EQ(first->order[0], h[0] | W);
    CHECK_EQ(first->order[1], h[2] | W);
    CHECK_EQ(first->order[2], h[3]);
    CHECK_EQ(ld(b), owner | W);
    unlock(c, b, owner);
    join_spin_worker(c, h[1], slot);
    CHECK_EQ(other->count, 1);
    CHECK_EQ(other->order[0], h[1]);
}

// Model a handover with a poll already in flight, without racing the expiry of a real host timer.
// doc: docs/dev/reference/threads.md#mutex-spin
static void t_mutex_transfer(Cpu *c) {
    (void)c;
    uint64_t addr = st_alloc(4);
    RtThread owner = {.has_pollers = 1};
    RtThread first = {.wait_kind = WK_MUTEX, .key = addr, .key_value = 11, .prio = 40, .polling = 1};
    RtThread second = {.wait_kind = WK_MUTEX, .key = addr, .key_value = 12, .prio = 41, .polling = 1};
    RtThread asleep = {.wait_kind = WK_MUTEX, .key = addr, .key_value = 13, .prio = 42};
    owner.mutex_waiters = &asleep;
    asleep.wlink = &owner.mutex_waiters, asleep.wnext = &second;
    second.wlink = &asleep.wnext, second.wnext = &first;
    first.wlink = &second.wnext;
    first.lock_owner = second.lock_owner = asleep.lock_owner = &owner;
    CHECK_EQ(sync_arbitrate_unlock(&owner, addr), R_OK);
    CHECK_EQ(ld(addr), 11 | W);
    CHECK(first.woken && !owner.mutex_waiters);
    CHECK(second.lock_owner == &first && asleep.lock_owner == &first);
    CHECK(!asleep.polling && !asleep.woken && !second.woken);
    CHECK(second.polling && first.has_pollers);
    kern_lock();
    first.cur_core = -1;
    CHECK(thread_owner_resuming_locked(&first));   // a new arrival while the polling winner returns to G
    first.woken = 0;
    CHECK(!thread_owner_resuming_locked(&first));
    first.woken = 1;
    first.wait_result = R_INVALID_STATE;
    CHECK(!thread_owner_resuming_locked(&first));
    first.wait_result = R_OK;
    first.wait_kind = WK_NONE;
    CHECK(!thread_owner_resuming_locked(&first));   // no polling for a thread queued for a virtual core
    first.wait_kind = WK_MUTEX;
    sync_owner_off_core_locked(&first);
    kern_unlock();
    CHECK(!second.polling && !first.has_pollers);
    // A sleeping winner takes the optional path. The transfer cannot start a poll on a sleeping waiter.
    kern_lock();
    first.polling = 0;
    CHECK_EQ(thread_owner_resuming_locked(&first), cfg_bool("mutex-spin-handoff"));
    second.polling = 1;
    thread_transfer_poll_locked(&second, &first);
    thread_transfer_poll_locked(&asleep, &first);
    kern_unlock();
    CHECK_EQ(second.polling, cfg_bool("mutex-spin-handoff"));
    CHECK_EQ(first.has_pollers, second.polling);
    CHECK(!asleep.polling);
}

// doc: docs/dev/reference/threads.md#mutex-spin
static void t_mutex_spin(Cpu *c) {
    uint64_t addr = st_alloc(sizeof(SpinMutex)), slot = st_alloc(sizeof(uint32_t));
    SpinMutex *m = (SpinMutex *)(uintptr_t)addr;
    SpinWorker low = {.mutex = m}, high = {.mutex = m, .cancel = 1};
    uint32_t a = st_thread(c, spin_worker, (uintptr_t)&low, 45, 1);
    uint32_t b = st_thread(c, spin_worker, (uintptr_t)&high, 42, 2);
    uint32_t tag = kern_self_handle_value();
    KernWaitStats before, after;
    CHECK(kern_wait_stats_read(&before, NULL));
    int cancelled_during_poll = 0;
    for (int i = 1; i <= SPIN_ROUNDS; i++) {
        lock(c, addr, tag);
        m->counter++;
        if (i == 1) kern_core_leave();   // an off-core owner must send both waiters straight to sleep
        atomic_store_explicit(&low.go, i, memory_order_release);
        queued(a, 1);   // low arrived first and has entered the condition wait before high starts
        atomic_store_explicit(&high.go, i, memory_order_release);
        int polling = queued(b, 0);
        if (i == 1) kern_core_enter();
        CHECK_EQ(st_svc(c, 0x19, 1, b), R_OK);
        cancelled_during_poll += queued(b, 0) && polling;
        // Both waiters are enrolled. The winner can run its CHECKs as soon as this SVC releases G.
        uint64_t grant = st_svc(c, 0x1B, 1, addr);
        await_step(&low.done, i);
        await_step(&high.done, i);
        CHECK_EQ(grant, R_OK);
        CHECK_EQ(m->order[2 * i - 2], b | W);
        CHECK_EQ(m->order[2 * i - 1], a);
        if (i == 1) {
            CHECK(kern_wait_stats_read(&after, NULL));
            CHECK_EQ(after.spin_ns, before.spin_ns);
        }
    }
    CHECK_EQ(m->counter, 3 * SPIN_ROUNDS);
    CHECK_EQ(m->count, 2 * SPIN_ROUNDS);
    CHECK_EQ(ld(addr), 0);
    CHECK(kern_wait_stats_read(&after, NULL));
    CHECK_EQ(after.handovers - before.handovers, 2 * SPIN_ROUNDS);
    CHECK_EQ(after.sleeps[WK_MUTEX] - before.sleeps[WK_MUTEX] + after.spin_handovers - before.spin_handovers,
             2 * SPIN_ROUNDS);
    if (cfg_int("mutex-spin") && plat_has_multiple_cores()) {
        CHECK(after.spin_timeouts - before.spin_timeouts >= SPIN_ROUNDS - 1);
        CHECK(after.spin_ns > before.spin_ns);
        if (cfg_int("mutex-spin") == 200) {
            CHECK(cancelled_during_poll > 0);
            CHECK(after.spin_handovers > before.spin_handovers);
        }
    } else {
        CHECK_EQ(after.spin_ns, before.spin_ns);
        CHECK_EQ(after.spin_timeouts, before.spin_timeouts);
        CHECK_EQ(after.spin_handovers, before.spin_handovers);
    }
    join_spin_worker(c, a, slot);
    join_spin_worker(c, b, slot);
}

typedef struct {
    uint32_t mutex;
    atomic_int holders, release, contend, seventh;
} BusyCores;

static void hold_core(Cpu *c) {
    BusyCores *job = (BusyCores *)(uintptr_t)c->x[0];
    atomic_fetch_add(&job->holders, 1);
    while (!atomic_load(&job->release)) plat_sleep_ns(100000);
    st_svc(c, 0x0A, 0);
}

static void contend_on_core(Cpu *c) {
    BusyCores *job = (BusyCores *)(uintptr_t)c->x[0];
    atomic_fetch_add(&job->holders, 1);
    await_step(&job->contend, 1);
    uint32_t tag = kern_self_handle_value();
    lock(c, (uintptr_t)job, tag);
    unlock(c, (uintptr_t)job, tag);
    st_svc(c, 0x0A, 0);
}

static void seventh_on_core(Cpu *c) {
    BusyCores *job = (BusyCores *)(uintptr_t)c->x[0];
    atomic_store(&job->seventh, 1);
    st_svc(c, 0x0A, 0);
}

// doc: docs/dev/reference/threads.md#mutex-spin
static void t_spin_cores(Cpu *c) {
    uint64_t addr = st_alloc(sizeof(BusyCores)), slot = st_alloc(sizeof(uint32_t));
    BusyCores *job = (BusyCores *)(uintptr_t)addr;
    uint32_t tag = kern_self_handle_value(), workers[6];
    lock(c, addr, tag);
    workers[0] = st_thread(c, contend_on_core, addr, 44, 1);
    for (int i = 1; i < 5; i++) workers[i] = st_thread(c, hold_core, addr, 44, i + 1);
    await_step(&job->holders, 5);   // main still owns core 0
    workers[5] = st_thread(c, seventh_on_core, addr, 44, 1);
    CHECK_EQ(kern_thread_scheduled(workers[5]), 1);
    CHECK_EQ(atomic_load(&job->seventh), 0);
    atomic_store(&job->contend, 1);
    await_step(&job->seventh, 1);   // the mutex wait gave core 1 to the seventh thread before the grant
    unlock(c, addr, tag);
    atomic_store(&job->release, 1);
    for (int i = 0; i < 6; i++) join_spin_worker(c, workers[i], slot);
    CHECK_EQ(ld(addr), 0);
}

// ---- an owner that exits holding a mutex. doc: docs/dev/reference/threads.md#mutexes-and-condition-variables
// When its thread object goes (its last handle closed), the thread blocked on the mutex ends its wait with
// InvalidState, as mesosphere's KThread::Finalize cancels it; before, it waited for ever (the join below timed out).
typedef struct {
    uint64_t mutex;
    atomic_int held, go;
    _Atomic uint64_t result;
} GoneJob;

static void gone_owner(Cpu *c) {
    GoneJob *j = (GoneJob *)(uintptr_t)c->x[0];
    lock(c, j->mutex, kern_self_handle_value());
    atomic_store(&j->held, 1);
    while (!atomic_load(&j->go)) st_svc(c, 0x0B, 1, (uint64_t)1000000);
    st_svc(c, 0x0A, 0);   // ExitThread, still holding it
}

static void gone_waiter(Cpu *c) {
    GoneJob *j = (GoneJob *)(uintptr_t)c->x[0];
    uint32_t owner = __atomic_fetch_or((uint32_t *)(uintptr_t)j->mutex, W, __ATOMIC_ACQ_REL) & ~W;
    atomic_store(&j->result, st_svc(c, 0x1A, 3, (uint64_t)owner, j->mutex, (uint64_t)kern_self_handle_value()));
    st_svc(c, 0x0A, 0);
}

static int blocked_on_mutex(uint32_t h) {
    kern_lock();
    RtThread *t = (RtThread *)handle_get_locked(h, KO_THREAD);
    int w = t && t->wait_kind == WK_MUTEX && !atomic_load(&t->woken);
    kern_unlock();
    return w;
}

static void t_owner_gone(Cpu *c) {
    GoneJob *j = (GoneJob *)(uintptr_t)st_alloc(sizeof(GoneJob));
    uint64_t slot = st_alloc(4);
    j->mutex = st_alloc(4);
    atomic_store(&j->result, ~0ull);
    uint32_t o = st_thread(c, gone_owner, (uintptr_t)j, 50, 1);
    uint64_t start = plat_now_ns();
    while (!atomic_load(&j->held)) {
        if (plat_now_ns() - start > 5000000000ull) rt_fatal("selftest: the owner never took the mutex");
        plat_sleep_ns(50000);
    }
    uint32_t w = st_thread(c, gone_waiter, (uintptr_t)j, 40, 2);
    while (!blocked_on_mutex(w)) {
        if (plat_now_ns() - start > 5000000000ull) rt_fatal("selftest: the waiter never blocked on the mutex");
        plat_sleep_ns(50000);
    }
    atomic_store(&j->go, 1);
    join_spin_worker(c, o, slot);   // waits for its end, then closes its last handle: the thread object goes
    join_spin_worker(c, w, slot);
    CHECK_EQ(atomic_load(&j->result), R_INVALID_STATE);
}

// the thread entries, registered as guest code before the dispatch table is built
static void setup(void) {
    st_guest_fn("<selftest spin waiter>", spin_worker);
    st_guest_fn("<selftest queue waiter>", queue_worker);
    st_guest_fn("<selftest occupied core>", hold_core);
    st_guest_fn("<selftest contended core>", contend_on_core);
    st_guest_fn("<selftest seventh thread>", seventh_on_core);
    st_guest_fn("<selftest mutex worker>", mutex_worker);
    st_guest_fn("<selftest hand-over worker>", handover_worker);
    st_guest_fn("<selftest condvar consumer>", cv_consumer);
    st_guest_fn("<selftest arbiter waiter>", arb_waiter);
    st_guest_fn("<selftest arbiter timeout>", arb_timeout);
    st_guest_fn("<selftest gone owner>", gone_owner);
    st_guest_fn("<selftest gone waiter>", gone_waiter);
}

// ClearEvent (either side); CancelSynchronization of a thread that is not waiting (its next wait that would block
// returns Cancelled, once; a signalled object or a zero timeout comes first, as in mesosphere); OutputDebugString; a
// Break notification (bit 31: the kernel returns, no debugger attached); SynchronizePreemptionState.
static void t_events_more(Cpu *c) {
    CHECK_EQ(st_svc(c, 0x45, 0), 0);
    uint32_t w = (uint32_t)c->x[1], r = (uint32_t)c->x[2];
    uint64_t hs = st_alloc(0x1000);
    *(uint32_t *)(uintptr_t)hs = r;
    CHECK_EQ(st_svc(c, 0x11, 1, (uint64_t)w), 0);
    CHECK_EQ(st_svc(c, 0x12, 1, (uint64_t)w), 0);   // ClearEvent on the writable side
    CHECK_EQ(st_svc(c, 0x18, 4, (uint64_t)0, hs, (uint64_t)1, (uint64_t)0), R_TIMED_OUT);
    CHECK_EQ(st_svc(c, 0x11, 1, (uint64_t)w), 0);
    CHECK_EQ(st_svc(c, 0x12, 1, (uint64_t)r), 0);   // and on the readable side
    CHECK_EQ(st_svc(c, 0x18, 4, (uint64_t)0, hs, (uint64_t)1, (uint64_t)0), R_TIMED_OUT);
    CHECK_EQ(st_svc(c, 0x12, 1, (uint64_t)0x1234), R_INVALID_HANDLE);
    CHECK_EQ(st_svc(c, 0x19, 1, (uint64_t)0xFFFF8000), 0);   // CancelSynchronization of this thread
    CHECK_EQ(st_svc(c, 0x18, 4, (uint64_t)0, hs, (uint64_t)1, (uint64_t)0), R_TIMED_OUT);   // zero timeout first
    CHECK_EQ(st_svc(c, 0x11, 1, (uint64_t)w), 0);
    CHECK_EQ(st_svc(c, 0x18, 4, (uint64_t)0, hs, (uint64_t)1, (uint64_t)1000000000), 0);   // signalled first
    CHECK_EQ(st_svc(c, 0x12, 1, (uint64_t)w), 0);
    CHECK_EQ(st_svc(c, 0x18, 4, (uint64_t)0, hs, (uint64_t)1, (uint64_t)1000000000), R_CANCELLED);
    CHECK_EQ(st_svc(c, 0x18, 4, (uint64_t)0, hs, (uint64_t)1, (uint64_t)1000000), R_TIMED_OUT);   // only once
    CHECK_EQ(st_svc(c, 0x19, 1, (uint64_t)0x1234), R_INVALID_HANDLE);
    CHECK_EQ(st_svc(c, 0x16, 1, (uint64_t)w), 0);
    CHECK_EQ(st_svc(c, 0x16, 1, (uint64_t)r), 0);
    uint64_t s = st_alloc(0x1000);
    memcpy((void *)(uintptr_t)s, "selftest", 8);
    CHECK_EQ(st_svc(c, 0x27, 2, s, (uint64_t)8), 0);                        // OutputDebugString
    CHECK(st_svc(c, 0x27, 2, (uint64_t)0x10, (uint64_t)8) != 0);            // from memory the process lacks
    CHECK_EQ(st_svc(c, 0x26, 3, (uint64_t)0x80000003, s, (uint64_t)8), 0);  // Break, notification only
    st_svc(c, 0x36, 0);                                                     // SynchronizePreemptionState: no result
    CHECK(1);
}

const SelfTest st_sync[] = {
    {"handles-events", setup, t_events},
    {"events-cancel-debug", NULL, t_events_more},
    {"mutex", NULL, t_mutex},
    {"mutex-queues", NULL, t_mutex_queues},
    {"mutex-owner-gone", NULL, t_owner_gone},
    {"wait-stats", NULL, t_wait_stats},
    {"mutex-spin", NULL, t_mutex_spin},
    {"mutex-transfer", NULL, t_mutex_transfer},
    {"mutex-spin-cores", NULL, t_spin_cores},
    {"condvar", NULL, t_condvar},
    {"arbiter", NULL, t_arbiter},
    {NULL, NULL, NULL},
};
