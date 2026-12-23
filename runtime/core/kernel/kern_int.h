// The kernel's own state, shared by its files only. doc: docs/dev/reference/kernel.md
//
// Locking: one kernel lock, G (kern_lock/kern_unlock), guards every object, handle, wait list and core below. Each
// guest thread sleeps on its own condition variable under G. G is taken after no other runtime lock and nothing
// takes another lock under it except the log's leaf lock and the memory books' lock (mem.c, for TLS pages and user
// memory checks). The design is mkw-recomp's (runtime/core/kernel/kernel_int.h @ 6de36c19, MIT).
#pragma once
#include <stdatomic.h>
#include <stdint.h>

#include "kernel.h"
#include "wait_stats.h"
#include "platform/platform.h"
#include "dispatch.h"

#define NCORE 8                        // the Switch 2's cores: the application's 0..5 (its NPDM), the system's 6..7
#define MAX_WAIT_OBJS 64               // svcWaitSynchronization's limit (ArgumentHandleCountMax)
#define HANDLE_PSEUDO_THREAD 0xFFFF8000u
#define HANDLE_PSEUDO_PROCESS 0xFFFF8001u
#define HANDLE_WAIT_MASK 0x40000000u   // the "has waiters" bit of a mutex tag word
#define TLR_SIZE 0x200                 // a thread local region: IPC message buffer (0x100) and the SDK's fields

typedef struct WaitNode WaitNode;
struct KObject {
    int type, refs;
    void (*destroy)(KObject *o);
    int (*signaled)(KObject *o);       // NULL when the object cannot be waited on
    WaitNode *waiters;                 // threads in svcWaitSynchronization on it
};

struct WaitNode { RtThread *t; WaitNode *next; KObject *obj; };

enum { TS_CREATED, TS_RUNNABLE, TS_EXITED };
enum { WK_IPC = WK_COUNT };   // service execution off-core, outside thread_sleep_locked

struct RtThread {
    KObject obj;                       // signaled once exited
    Cpu *cpu;                          // guest registers (16-byte aligned, owned)
    uint64_t id, entry, arg, stack_top, tlr;
    int prio, ideal, cur_core, state;
    int sys;                           // 1: a thread of the system process (threads.md#the-system-process)
    uint64_t mask;
    uint32_t self_handle;              // the handle CreateThread returned (0 for none), for reports
    int scheduled;                     // its host thread has reached the scheduler: holds a core or waits for one
    int *start_done;                   // set while StartThread waits for that (threads.md#creating-and-starting)
    PlatCond cv;
    PlatThread *host;
    // waiting
    int wait_kind, cancel;
    atomic_int woken;
    atomic_int polling;                // only the waiting host thread can start a poll
    int has_pollers;                   // a poller joined this owner or followed a mutex transfer (G)
    uint64_t handover_start_ns;        // successful mutex grant, consumed on return to a core (G)
    uint64_t unlock_request_ns;        // ArbitrateUnlock entry of the matching successful grant (G)
    _Atomic uint32_t wait_result;
    int wait_index;
    WaitNode nodes[MAX_WAIT_OBJS];
    int nnodes;
    uint64_t key;                      // address of the mutex, condvar or arbiter word waited on
    uint32_t key_value;                // the tag to write when the mutex is handed over
    uint64_t cv_key;
    RtThread *lock_owner;              // WK_MUTEX: the owner it waits on
    RtThread *mutex_waiters;           // threads waiting for mutexes owned by this thread
    RtThread *wnext, **wlink;          // next waiter and link pointing to this one, NULL when unlinked
    uint64_t wseq;                     // arrival order, unchanged by a transfer between queues
    // virtual cores
    uint64_t cseq;                     // (the preemption request is cpu->preempt, which rt_dispatch reads)
    RtThread *cnext;
    // reports
    uint32_t last_svc;
    uint64_t last_pc, nsvc;
    uint64_t host_stack_lo, host_stack_hi;   // the host stack's reserved range (the account measures its use)
    uint32_t host_id;                  // the host thread's OS id (the CPU account names it)
    uint64_t n_sleep, n_yield, n_wait, n_timeout;   // SleepThread with a time, yields, waits and those that timed out
    RtThread *all_next;
};

void kern_lock(void);
uint64_t kern_wait_clock(void);        // zero while wait statistics are off
void kern_unlock(void);
RtThread *kern_thread_of(Cpu *c);

// objects (kern_object.c)
void obj_init(KObject *o, int type, void (*destroy)(KObject *), int (*signaled)(KObject *));
void obj_wake_waiters(KObject *o);                                 // G held: wakes svcWaitSynchronization waiters
uint32_t handle_add_locked(KObject *o, uint32_t *out);
KObject *handle_get_locked(uint32_t h, int type);                  // borrowed reference (G held)
uint32_t handle_close_locked(uint32_t h, KObject **closed);        // the object is unref'd by the caller, after G
void handle_count(int *used, int *max);

// threads and cores (kern_thread.c)
extern RtThread *g_threads;
// sys: the thread belongs to the system process (its priorities, cores and thread count), else to the application.
uint32_t thread_create(int sys, uint64_t entry, uint64_t arg, uint64_t stack_top, int prio, int core, RtThread **out);
uint32_t thread_start_locked(RtThread *t);
void thread_exit_self(void) __attribute__((noreturn));
// Sleeps the calling thread (G held) until t->woken or the timeout (ns; <0 forever). Leaves and retakes its core.
// Returns 1 when woken, 0 on timeout.
int thread_sleep_locked(RtThread *t, int64_t timeout_ns);
int thread_sleep_on_timer(int on);                                 // sets sleep-timer; what it was (self-tests)
void thread_wake_locked(RtThread *t, uint32_t result);
void thread_transfer_poll_locked(RtThread *waiter, RtThread *owner);
int thread_owner_resuming_locked(const RtThread *owner);
void core_put_locked(RtThread *t);
void core_take_locked(RtThread *t);
void core_checkpoint(RtThread *t);                                 // G not held
int core_number(RtThread *t);
uint32_t thread_set_priority_locked(RtThread *t, int prio);
uint32_t thread_set_core_mask_locked(RtThread *t, int ideal, uint64_t mask);
void thread_yield(RtThread *t, int kind);                          // svcSleepThread 0 / -1 / -2

// waits and arbiters (kern_sync.c)
uint32_t sync_wait(RtThread *t, uint64_t handles_addr, int n, int64_t timeout, int *index);
uint32_t sync_cancel(uint32_t h);
uint32_t sync_arbitrate_lock(RtThread *t, uint32_t owner_h, uint64_t addr, uint32_t tag);
uint32_t sync_arbitrate_unlock(RtThread *t, uint64_t addr);
uint32_t sync_cv_wait(RtThread *t, uint64_t addr, uint64_t key, uint32_t tag, int64_t timeout);
void sync_cv_signal(uint64_t key, int count);
uint32_t sync_wait_for_address(RtThread *t, uint64_t addr, uint32_t type, int64_t value, int64_t timeout);
uint32_t sync_signal_to_address(uint64_t addr, uint32_t type, int32_t value, int count);
void sync_owner_off_core_locked(RtThread *owner);
void sync_forget_locked(RtThread *t);                              // drop t from every wait list (timeout, exit)
void sync_owner_gone_locked(RtThread *t);                          // t is destroyed: its mutex waiters end their wait

// events (kern_object.c)
uint32_t event_create(uint32_t *w, uint32_t *r);
uint32_t event_signal_handle(uint32_t h);
uint32_t shm_map(uint32_t h, uint64_t a, uint64_t size, uint32_t perm);   // svcMapSharedMemory
uint32_t shm_unmap(uint32_t h, uint64_t a, uint64_t size);                // svcUnmapSharedMemory
uint32_t event_clear_handle(uint32_t h);
uint32_t event_reset_handle(uint32_t h);

// transfer memory (kern_transfer.c)
uint32_t tm_create(RtThread *t, uint64_t a, uint64_t size, uint32_t perm, uint32_t *out);   // svcCreateTransferMemory
uint32_t tm_map(RtThread *t, uint32_t h, uint64_t a, uint64_t size, uint32_t perm);         // svcMapTransferMemory
uint32_t tm_unmap(RtThread *t, uint32_t h, uint64_t a, uint64_t size);                      // svcUnmapTransferMemory

// IPC (kern_ipc.c)
uint32_t ipc_connect_named(uint64_t name_addr, uint32_t *out);
uint32_t ipc_send_sync(RtThread *t, uint32_t h, uint64_t msg, uint64_t size);

// crash reports (kern_crash.c)
void kern_crash_report(Cpu *c, const char *why);                   // registers and frame chain, to the log
