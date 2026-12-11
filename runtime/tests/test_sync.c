// Self-tests of handles, events and the synchronization SVCs: ArbitrateLock / ArbitrateUnlock (the SDK's mutex),
// WaitProcessWideKeyAtomic / SignalProcessWideKey (its condition variable), WaitForAddress / SignalToAddress.
// doc: docs/dev/reference/threads.md#how-to-test-it
#include <string.h>

#include "base/result.h"
#include "kernel/kernel.h"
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
    // tries to take the mutex again while the grantee still needs that core. Each round forces two sleeps.
    while (!(ld(addr) & W)) st_svc(c, 0x0B, 1, 0);
    for (int i = 0; i < HANDOVER_ROUNDS; i++) {
        unlock(c, addr, tag);
        lock(c, addr, tag);
    }
    unlock(c, addr, tag);
    CHECK(kern_wait_stats_read(&after, &max_ns));
    CHECK_EQ(after.sleeps[WK_MUTEX] - before.sleeps[WK_MUTEX], 2 * HANDOVER_ROUNDS);
    CHECK_EQ(after.handovers - before.handovers, 2 * HANDOVER_ROUNDS);
    uint64_t hold_ns = ((HandoverJob *)(uintptr_t)addr)->hold_ns;
    CHECK(hold_ns > 0 && max_ns >= hold_ns);
    CHECK(after.handover_max_ns >= max_ns);
    CHECK(after.handover_ns - before.handover_ns >= max_ns);
    CHECK(after.asleep_ns[WK_MUTEX] - before.asleep_ns[WK_MUTEX] >= after.handover_ns - before.handover_ns);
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
    j->flag = 1;
    st_svc(c, 0x1D, 2, j->key, (uint64_t)1);       // SignalProcessWideKey: wake one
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
}

// the thread entries, registered as guest code before the dispatch table is built
static void setup(void) {
    st_guest_fn("<selftest mutex worker>", mutex_worker);
    st_guest_fn("<selftest hand-over worker>", handover_worker);
    st_guest_fn("<selftest condvar consumer>", cv_consumer);
    st_guest_fn("<selftest arbiter waiter>", arb_waiter);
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
    {"wait-stats", NULL, t_wait_stats},
    {"condvar", NULL, t_condvar},
    {"arbiter", NULL, t_arbiter},
    {NULL, NULL, NULL},
};
