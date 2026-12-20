// Waiting: svcWaitSynchronization and CancelSynchronization, the user-mode mutex and condition variable SVCs
// (ArbitrateLock/Unlock, WaitProcessWideKeyAtomic, SignalProcessWideKey) and the address arbiter (WaitForAddress,
// SignalToAddress). doc: docs/dev/reference/threads.md#synchronization
//
// Adapted from mkw-recomp runtime/core/kernel/kernel_svc.c @ 6de36c19aea8e8818a0b20ae403e7e72a40a162a (MIT, Copyright
// (c) 2026 Adrià). The semantics are Horizon's as Atmosphère's mesosphere implements them (kern_k_condition_variable.cpp,
// kern_k_address_arbiter.cpp, kern_k_synchronization.cpp; read for behaviour, this code is ours). Changed from
// mkw-recomp: SignalToAddress type 2 with count <= 0 and waiters stores value - 2 (mesosphere; mkw-recomp stored
// value - 1, a fact nxnative's notes also record), condition variable waiters handed to the mutex owner keep their
// timeout, wake order is priority then arrival for every wait list.
#include <stdlib.h>
#include <string.h>

#include "base/log.h"
#include "base/result.h"
#include "kern_int.h"
#include "memory/mem.h"

// G guards all queues. A mutex hand-over visits only this owner's waiters. For the other two
// kinds, narrow searches by address and check the full key when choosing the winner.
// doc: docs/dev/reference/threads.md#mutexes-and-condition-variables
enum { WAIT_BUCKETS = 64 };
static RtThread *cv_wait[WAIT_BUCKETS], *addr_wait[WAIT_BUCKETS];
static uint64_t wait_seq;

static RtThread **kq_head(int kind, uint64_t key, RtThread *owner) {
    if (kind == WK_MUTEX) return &owner->mutex_waiters;
    unsigned slot = ((key >> 2) ^ (key >> 12)) % WAIT_BUCKETS;
    return kind == WK_CONDVAR ? &cv_wait[slot] : &addr_wait[slot];
}

static void kq_link(RtThread *t) {
    uint64_t key = t->wait_kind == WK_CONDVAR ? t->cv_key : t->key;
    RtThread **head = kq_head(t->wait_kind, key, t->lock_owner);
    t->wlink = head;
    t->wnext = *head;
    if (*head) (*head)->wlink = &t->wnext;
    *head = t;
}

static void kq_push(RtThread *t) {
    t->wseq = ++wait_seq;
    kq_link(t);
}

static void kq_remove(RtThread *t) {
    if (!t->wlink) return;
    *t->wlink = t->wnext;
    if (t->wnext) t->wnext->wlink = t->wlink;
    t->wnext = NULL;
    t->wlink = NULL;
}

// The best (priority, then arrival) waiter of a kind on a key, and how many there are.
static RtThread *kq_best(int kind, uint64_t key, RtThread *owner, int *count) {
    RtThread *best = NULL;
    int n = 0;
    for (RtThread *w = *kq_head(kind, key, owner); w; w = w->wnext) {
        if (kind == WK_CONDVAR ? w->cv_key != key : w->key != key) continue;
        n++;
        if (!best || w->prio < best->prio || (w->prio == best->prio && w->wseq < best->wseq)) best = w;
    }
    if (count) *count = n;
    return best;
}

// doc: docs/dev/reference/threads.md#mutex-spin
void sync_owner_off_core_locked(RtThread *owner) {
    for (RtThread *w = owner->mutex_waiters; w; w = w->wnext)
        atomic_store_explicit(&w->polling, 0, memory_order_relaxed);
    owner->has_pollers = 0;
}

static void wake_kq(RtThread *t, uint32_t result) {
    kq_remove(t);
    thread_wake_locked(t, result);
}

// mesosphere's KThread::Finalize cancels the wait of every thread blocked on a mutex the destroyed thread owns, with
// InvalidState. Without it they would wait for ever, their lock_owner naming freed memory (a thread created later at
// the same address would match it). doc: docs/dev/reference/threads.md#mutexes-and-condition-variables
void sync_owner_gone_locked(RtThread *t) {
    while (t->mutex_waiters) {
        RtThread *w = t->mutex_waiters;
        w->lock_owner = NULL;
        wake_kq(w, R_INVALID_STATE);
    }
}

void sync_forget_locked(RtThread *t) {
    kq_remove(t);
    for (int i = 0; i < t->nnodes; i++) {
        WaitNode *n = &t->nodes[i];
        for (WaitNode **p = &n->obj->waiters; *p; p = &(*p)->next)
            if (*p == n) {
                *p = n->next;
                break;
            }
    }
    t->nnodes = 0;
}

// ---- user memory, through the guest's books (an unmapped word is InvalidCurrentMemory, as on the console)
static int user_ok(uint64_t a, uint64_t n, int write) { return mem_guest_ok(a, n, write); }
static uint32_t *u32p(uint64_t a) { return (uint32_t *)(uintptr_t)a; }

// ---- svcWaitSynchronization. doc: docs/dev/reference/threads.md#waiting-on-handles
void obj_wake_waiters(KObject *o) {
    for (WaitNode *n = o->waiters; n; n = n->next) {
        RtThread *t = n->t;
        if (t->wait_kind != WK_SYNC || t->woken) continue;
        t->wait_index = (int)(n - t->nodes);
        thread_wake_locked(t, R_OK);
    }
}

uint32_t sync_wait(RtThread *t, uint64_t handles_addr, int n, int64_t timeout, int *index) {
    if (n < 0 || n > MAX_WAIT_OBJS) return R_OUT_OF_RANGE;
    if (n && !user_ok(handles_addr, (uint64_t)n * 4, 0)) return R_INVALID_POINTER;
    uint32_t hs[MAX_WAIT_OBJS];
    if (n) memcpy(hs, (const void *)(uintptr_t)handles_addr, (size_t)n * 4);
    kern_lock();
    KObject *objs[MAX_WAIT_OBJS];
    for (int i = 0; i < n; i++) {
        objs[i] = handle_get_locked(hs[i], 0);
        if (!objs[i] || !objs[i]->signaled) {
            kern_unlock();
            return R_INVALID_HANDLE;
        }
    }
    // mesosphere's order (KSynchronizationObject::Wait): a signalled object wins, then a zero timeout, then a
    // cancellation left by svcCancelSynchronization (consumed here)
    for (int i = 0; i < n; i++)
        if (objs[i]->signaled(objs[i])) {
            *index = i;
            kern_unlock();
            return R_OK;
        }
    if (timeout == 0) {
        kern_unlock();
        return R_TIMED_OUT;
    }
    if (t->cancel) {
        t->cancel = 0;
        kern_unlock();
        return R_CANCELLED;
    }
    t->nnodes = n;
    for (int i = 0; i < n; i++) {
        t->nodes[i] = (WaitNode){t, objs[i]->waiters, objs[i]};
        objs[i]->waiters = &t->nodes[i];
        objs[i]->refs++;
    }
    t->wait_kind = WK_SYNC;
    atomic_store_explicit(&t->woken, 0, memory_order_relaxed);
    int woke = thread_sleep_locked(t, timeout);
    sync_forget_locked(t);
    uint32_t r = woke ? t->wait_result : R_TIMED_OUT;
    if (woke && r == R_OK) *index = t->wait_index;
    KObject *dead[MAX_WAIT_OBJS];
    int nd = 0;
    for (int i = 0; i < n; i++)
        if (--objs[i]->refs == 0) dead[nd++] = objs[i];
    kern_unlock();
    for (int i = 0; i < nd; i++)
        if (dead[i]->destroy) dead[i]->destroy(dead[i]);
    return r;
}

uint32_t sync_cancel(uint32_t h) {
    kern_lock();
    RtThread *t = (RtThread *)handle_get_locked(h, KO_THREAD);
    if (t) {
        if (t->wait_kind == WK_SYNC && !t->woken) thread_wake_locked(t, R_CANCELLED);
        else t->cancel = 1;
    }
    kern_unlock();
    return t ? R_OK : R_INVALID_HANDLE;
}

// ---- mutexes: the tag word holds the owner's handle, with HANDLE_WAIT_MASK while others wait.
// doc: docs/dev/reference/threads.md#mutexes-and-condition-variables
uint32_t sync_arbitrate_lock(RtThread *t, uint32_t owner_h, uint64_t addr, uint32_t tag) {
    if (!user_ok(addr, 4, 0)) return R_INVALID_CURRENT_MEMORY;
    kern_lock();
    RtThread *owner = owner_h == HANDLE_PSEUDO_THREAD ? NULL : (RtThread *)handle_get_locked(owner_h, KO_THREAD);
    if (!owner) {
        kern_unlock();
        return R_INVALID_HANDLE;
    }
    uint32_t v = __atomic_load_n(u32p(addr), __ATOMIC_SEQ_CST);
    if (v != (owner_h | HANDLE_WAIT_MASK)) {
        kern_unlock();
        return R_OK;
    }
    t->wait_kind = WK_MUTEX;
    t->key = addr;
    t->key_value = tag;
    t->lock_owner = owner;
    atomic_store_explicit(&t->woken, 0, memory_order_relaxed);
    kq_push(t);
    thread_sleep_locked(t, -1);
    uint32_t r = t->wait_result;
    kern_unlock();
    return r;
}

// Hands the mutex at addr from t to its best waiter (G held); the new tag is written to addr.
static uint32_t hand_over(RtThread *t, uint64_t addr, uint64_t request_ns) {
    int n;
    RtThread *next = kq_best(WK_MUTEX, addr, t, &n);
    uint32_t v = 0;
    if (next) {
        v = next->key_value | (n > 1 ? HANDLE_WAIT_MASK : 0);
        if (n > 1) {   // the other waiters now wait on the new owner
            for (RtThread *w = t->mutex_waiters, *after; w; w = after) {
                after = w->wnext;
                if (w == next || w->key != addr) continue;
                kq_remove(w);
                w->lock_owner = next;
                kq_link(w);
                if (t->has_pollers) thread_transfer_poll_locked(w, next);
            }
        }
    }
    if (!user_ok(addr, 4, 1)) {
        if (next) wake_kq(next, R_INVALID_CURRENT_MEMORY);
        return R_INVALID_CURRENT_MEMORY;
    }
    __atomic_store_n(u32p(addr), v, __ATOMIC_SEQ_CST);
    if (next) {
        next->unlock_request_ns = request_ns;
        wake_kq(next, R_OK);
    }
    return R_OK;
}

uint32_t sync_arbitrate_unlock(RtThread *t, uint64_t addr) {
    uint64_t request_ns = kern_wait_clock();
    kern_lock();
    uint32_t r = hand_over(t, addr, request_ns);
    kern_unlock();
    return r;
}

// ---- condition variables
uint32_t sync_cv_wait(RtThread *t, uint64_t addr, uint64_t key, uint32_t tag, int64_t timeout) {
    if (!user_ok(key, 4, 1)) return R_INVALID_CURRENT_MEMORY;
    kern_lock();
    // the key's "has waiters" word is written before the mutex is released (mesosphere KConditionVariable::Wait)
    __atomic_store_n(u32p(key), 1, __ATOMIC_SEQ_CST);
    uint32_t r = hand_over(t, addr, 0);
    if (r || timeout == 0) {
        kern_unlock();
        return r ? r : R_TIMED_OUT;
    }
    t->wait_kind = WK_CONDVAR;
    t->cv_key = key;
    t->key = addr;
    t->key_value = tag;
    t->lock_owner = NULL;
    atomic_store_explicit(&t->woken, 0, memory_order_relaxed);
    kq_push(t);
    int woke = thread_sleep_locked(t, timeout);
    r = woke ? t->wait_result : R_TIMED_OUT;
    kern_unlock();
    return r;
}

// One signalled waiter takes the mutex if it is free, or waits on its owner (mesosphere SignalImpl).
static void cv_signal_one(RtThread *w) {
    uint64_t addr = w->key;
    if (!user_ok(addr, 4, 1)) {
        wake_kq(w, R_INVALID_CURRENT_MEMORY);
        return;
    }
    uint32_t prev = __atomic_load_n(u32p(addr), __ATOMIC_SEQ_CST);
    for (;;) {
        uint32_t want = prev == 0 ? w->key_value : prev | HANDLE_WAIT_MASK;
        if (__atomic_compare_exchange_n(u32p(addr), &prev, want, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) break;
    }
    if (prev == 0) {
        wake_kq(w, R_OK);
        return;
    }
    uint32_t oh = prev & ~HANDLE_WAIT_MASK;
    RtThread *owner = oh >= HANDLE_PSEUDO_THREAD ? NULL : (RtThread *)handle_get_locked(oh, KO_THREAD);
    if (!owner) {
        wake_kq(w, R_INVALID_STATE);
        return;
    }
    kq_remove(w);
    w->wait_kind = WK_MUTEX;
    w->lock_owner = owner;
    kq_link(w);   // keep the original arrival order and timeout
}

void sync_cv_signal(uint64_t key, int count) {
    kern_lock();
    int n = 0, left;
    RtThread *w;
    while ((count <= 0 || n < count) && (w = kq_best(WK_CONDVAR, key, NULL, &left)) != NULL) {
        cv_signal_one(w);
        n++;
    }
    if (!kq_best(WK_CONDVAR, key, NULL, NULL) && user_ok(key, 4, 1)) __atomic_store_n(u32p(key), 0, __ATOMIC_SEQ_CST);
    kern_unlock();
}

// ---- address arbiter. doc: docs/dev/reference/threads.md#address-arbiter
uint32_t sync_wait_for_address(RtThread *t, uint64_t addr, uint32_t type, int64_t value, int64_t timeout) {
    if (type > 3) return R_INVALID_ENUM_VALUE;
    uint64_t size = type == 3 ? 8 : 4;
    if (addr & (size - 1)) return R_INVALID_ADDRESS;
    if (!user_ok(addr, size, type == 1)) return R_INVALID_CURRENT_MEMORY;
    kern_lock();
    uint32_t r = R_OK;
    if (type == 0 || type == 1) {   // WaitIfLessThan, DecrementAndWaitIfLessThan
        int32_t v = (int32_t)__atomic_load_n(u32p(addr), __ATOMIC_SEQ_CST);
        if (type == 1)
            while (v < (int32_t)value &&
                   !__atomic_compare_exchange_n((int32_t *)u32p(addr), &v, v - 1, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) {}
        if (v >= (int32_t)value) r = R_INVALID_STATE;
    } else if (type == 2) {         // WaitIfEqual
        if ((int32_t)__atomic_load_n(u32p(addr), __ATOMIC_SEQ_CST) != (int32_t)value) r = R_INVALID_STATE;
    } else {                        // WaitIfEqual64
        if ((int64_t)__atomic_load_n((uint64_t *)(uintptr_t)addr, __ATOMIC_SEQ_CST) != value) r = R_INVALID_STATE;
    }
    if (!r && timeout == 0) r = R_TIMED_OUT;
    if (r) {
        kern_unlock();
        return r;
    }
    t->wait_kind = WK_ARBITER;
    t->key = addr;
    t->lock_owner = NULL;
    atomic_store_explicit(&t->woken, 0, memory_order_relaxed);
    kq_push(t);
    int woke = thread_sleep_locked(t, timeout);
    r = woke ? t->wait_result : R_TIMED_OUT;
    kern_unlock();
    return r;
}

static void wake_arbiter(uint64_t addr, int count) {
    int n = 0;
    RtThread *w;
    while ((count <= 0 || n < count) && (w = kq_best(WK_ARBITER, addr, NULL, NULL)) != NULL) {
        wake_kq(w, R_OK);
        n++;
    }
}

uint32_t sync_signal_to_address(uint64_t addr, uint32_t type, int32_t value, int count) {
    if (type > 2) return R_INVALID_ENUM_VALUE;
    if (addr & 3) return R_INVALID_ADDRESS;
    if (type && !user_ok(addr, 4, 1)) return R_INVALID_CURRENT_MEMORY;
    kern_lock();
    if (type) {
        int32_t nv;
        if (type == 1) {            // SignalAndIncrementIfEqual
            nv = value + 1;
        } else {                    // SignalAndModifyByWaitingCountIfEqual (mesosphere's arithmetic)
            int waiters;
            kq_best(WK_ARBITER, addr, NULL, &waiters);
            if (count <= 0) nv = waiters ? value - 2 : value + 1;
            else if (!waiters) nv = value + 1;
            else nv = waiters - 1 < count ? value - 1 : value;   // the waiters after the first, counted up to count
        }
        int32_t expect = value;
        if (!__atomic_compare_exchange_n((int32_t *)u32p(addr), &expect, nv, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) {
            kern_unlock();
            return R_INVALID_STATE;
        }
    }
    wake_arbiter(addr, count);
    kern_unlock();
    return R_OK;
}
