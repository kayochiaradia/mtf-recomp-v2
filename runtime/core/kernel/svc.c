// The SVC table: rt_svc (called by the generated C for every SVC instruction) decodes each SVC's registers as the
// Horizon AArch64 ABI defines them and calls the kernel. One row per SVC the game's code contains; a row without a
// handler is a fatal error naming the SVC, never a silent return. doc: docs/dev/reference/kernel.md#the-svc-table
//
// Adapted from mkw-recomp runtime/core/kernel/svc.c and kernel_svc.c @ 6de36c19aea8e8818a0b20ae403e7e72a40a162a (MIT,
// Copyright (c) 2026 Adrià): the register mapping, GetInfo's answers, Break and OutputDebugString. Changed: a table
// instead of a switch (a new SVC is a row), IPC SVCs served (kern_ipc.c) instead of fatal, per-SVC counts in
// first-reached order for the boot report.
#include <stdio.h>
#include <string.h>

#include "base/cfg.h"
#include "base/log.h"
#include "base/result.h"
#include "kern_int.h"
#include "memory/mem.h"

typedef void (*SvcFn)(Cpu *c, RtThread *t);

static void ret(Cpu *c, uint32_t r) { c->x[0] = r; }
static int64_t s64(uint64_t v) { return (int64_t)v; }

// ---- memory
static void svc_set_heap_size(Cpu *c, RtThread *t) {
    (void)t;
    uint64_t a = 0;
    ret(c, mem_set_heap_size(c->x[1], &a));
    c->x[1] = a;
}
static void svc_set_memory_permission(Cpu *c, RtThread *t) { (void)t; ret(c, mem_set_permission(c->x[0], c->x[1], (uint32_t)c->x[2])); }
static void svc_set_memory_attribute(Cpu *c, RtThread *t) {
    (void)t;
    ret(c, mem_set_attribute(c->x[0], c->x[1], (uint32_t)c->x[2], (uint32_t)c->x[3]));
}
static void svc_map_memory(Cpu *c, RtThread *t) { (void)t; ret(c, mem_map(c->x[0], c->x[1], c->x[2])); }
static void svc_unmap_memory(Cpu *c, RtThread *t) { (void)t; ret(c, mem_unmap(c->x[0], c->x[1], c->x[2])); }
static void svc_map_shared_memory(Cpu *c, RtThread *t) {
    (void)t;
    ret(c, shm_map((uint32_t)c->x[0], c->x[1], c->x[2], (uint32_t)c->x[3]));
}
static void svc_unmap_shared_memory(Cpu *c, RtThread *t) {
    (void)t;
    ret(c, shm_unmap((uint32_t)c->x[0], c->x[1], c->x[2]));
}
// doc: docs/dev/reference/kernel.md#transfer-memory
static void svc_create_transfer_memory(Cpu *c, RtThread *t) {
    uint32_t h = 0;
    ret(c, tm_create(t, c->x[1], c->x[2], (uint32_t)c->x[3], &h));
    c->x[1] = h;
}
static void svc_map_transfer_memory(Cpu *c, RtThread *t) {
    ret(c, tm_map(t, (uint32_t)c->x[0], c->x[1], c->x[2], (uint32_t)c->x[3]));
}
static void svc_unmap_transfer_memory(Cpu *c, RtThread *t) {
    ret(c, tm_unmap(t, (uint32_t)c->x[0], c->x[1], c->x[2]));
}
static void svc_query_memory(Cpu *c, RtThread *t) {
    (void)t;
    MemInfo mi;
    mem_query(c->x[2], &mi);
    if (!mem_guest_ok(c->x[0], sizeof mi, 1)) {
        ret(c, R_INVALID_POINTER);
        return;
    }
    memcpy((void *)(uintptr_t)c->x[0], &mi, sizeof mi);
    ret(c, R_OK);
    c->x[1] = 0;   // PageInfo: flags, always 0
}
static void svc_map_physical(Cpu *c, RtThread *t) { (void)t; ret(c, mem_map_physical(c->x[0], c->x[1])); }
static void svc_unmap_physical(Cpu *c, RtThread *t) { (void)t; ret(c, mem_unmap_physical(c->x[0], c->x[1])); }

// ---- process
static void svc_exit_process(Cpu *c, RtThread *t) {
    (void)c;
    (void)t;
    kern_exit_process(0, "the game called svcExitProcess");
}

// ---- threads. doc: docs/dev/reference/threads.md
static void svc_create_thread(Cpu *c, RtThread *t) {
    RtThread *n;   // a thread of the caller's process (threads.md#the-system-process)
    uint32_t r = thread_create(t->sys, c->x[1], c->x[2], c->x[3], (int)(int32_t)c->x[4], (int)(int32_t)c->x[5], &n);
    uint32_t h = 0;
    if (!r) {
        kern_lock();
        r = handle_add_locked(&n->obj, &h);
        if (!r) n->self_handle = h;
        n->cpu->fpcr = c->fpcr;   // Horizon gives a thread its creator's FPCR (threads.md#creating-and-starting)
        kern_unlock();
        kern_obj_unref(&n->obj);   // the handle holds it now (or nothing does, on failure)
    }
    rt_log("kernel: CreateThread entry %#llx arg %#llx stack %#llx prio %d core %d -> %#x handle %#x",
           (unsigned long long)c->x[1], (unsigned long long)c->x[2], (unsigned long long)c->x[3],
           (int)(int32_t)c->x[4], (int)(int32_t)c->x[5], r, h);
    ret(c, r);
    c->x[1] = h;
}

static RtThread *thread_handle(uint32_t h) { return (RtThread *)handle_get_locked(h, KO_THREAD); }

static void svc_start_thread(Cpu *c, RtThread *t) {
    (void)t;
    kern_lock();
    RtThread *n = thread_handle((uint32_t)c->x[0]);
    uint64_t id = n ? n->id : 0;   // read now: the start waits with the lock released, and n may end by its return
    uint32_t r = n ? thread_start_locked(n) : R_INVALID_HANDLE;
    kern_unlock();
    if (n && !r) rt_log("kernel: StartThread %#llx (handle %#x)", (unsigned long long)id, (uint32_t)c->x[0]);
    ret(c, r);
}

static void svc_exit_thread(Cpu *c, RtThread *t) {
    (void)c;
    rt_log("kernel: ExitThread %#llx", (unsigned long long)t->id);
    thread_exit_self();
}

static void svc_sleep_thread(Cpu *c, RtThread *t) {
    int64_t ns = s64(c->x[0]);
    if (ns <= 0) {
        thread_yield(t, (int)ns);
        return;   // svcSleepThread returns nothing
    }
    kern_lock();
    t->wait_kind = WK_SLEEP;
    atomic_store_explicit(&t->woken, 0, memory_order_relaxed);
    thread_sleep_locked(t, ns);
    kern_unlock();
}

static void svc_get_thread_priority(Cpu *c, RtThread *t) {
    (void)t;
    kern_lock();
    RtThread *n = thread_handle((uint32_t)c->x[1]);
    ret(c, n ? R_OK : R_INVALID_HANDLE);
    if (n) c->x[1] = (uint64_t)n->prio;
    kern_unlock();
}

static void svc_set_thread_priority(Cpu *c, RtThread *t) {
    (void)t;
    kern_lock();
    RtThread *n = thread_handle((uint32_t)c->x[0]);
    ret(c, n ? thread_set_priority_locked(n, (int)(int32_t)c->x[1]) : R_INVALID_HANDLE);
    kern_unlock();
}

static void svc_get_thread_core_mask(Cpu *c, RtThread *t) {
    (void)t;
    kern_lock();
    RtThread *n = thread_handle((uint32_t)c->x[2]);
    ret(c, n ? R_OK : R_INVALID_HANDLE);
    if (n) {
        c->x[1] = (uint64_t)(uint32_t)n->ideal;
        c->x[2] = n->mask;
    }
    kern_unlock();
}

static void svc_set_thread_core_mask(Cpu *c, RtThread *t) {
    (void)t;
    kern_lock();
    RtThread *n = thread_handle((uint32_t)c->x[0]);
    ret(c, n ? thread_set_core_mask_locked(n, (int)(int32_t)c->x[1], c->x[2]) : R_INVALID_HANDLE);
    kern_unlock();
}

static void svc_get_current_processor_number(Cpu *c, RtThread *t) { c->x[0] = (uint64_t)(uint32_t)core_number(t); }

static void svc_get_thread_id(Cpu *c, RtThread *t) {
    (void)t;
    kern_lock();
    RtThread *n = thread_handle((uint32_t)c->x[1]);
    ret(c, n ? R_OK : R_INVALID_HANDLE);
    if (n) c->x[1] = n->id;
    kern_unlock();
}

// ---- events and handles
static void svc_signal_event(Cpu *c, RtThread *t) { (void)t; ret(c, event_signal_handle((uint32_t)c->x[0])); }
static void svc_clear_event(Cpu *c, RtThread *t) { (void)t; ret(c, event_clear_handle((uint32_t)c->x[0])); }
static void svc_reset_signal(Cpu *c, RtThread *t) { (void)t; ret(c, event_reset_handle((uint32_t)c->x[0])); }

static void svc_create_event(Cpu *c, RtThread *t) {
    (void)t;
    uint32_t w = 0, r = 0, res = event_create(&w, &r);
    ret(c, res);
    c->x[1] = w;
    c->x[2] = r;
}

static void svc_close_handle(Cpu *c, RtThread *t) {
    (void)t;
    KObject *dead;
    kern_lock();
    uint32_t r = handle_close_locked((uint32_t)c->x[0], &dead);
    kern_unlock();
    if (dead && dead->destroy) dead->destroy(dead);
    ret(c, r);
}

// ---- synchronization
static void svc_wait_synchronization(Cpu *c, RtThread *t) {
    int idx = -1;
    uint32_t r = sync_wait(t, c->x[1], (int)(int32_t)c->x[2], s64(c->x[3]), &idx);
    ret(c, r);
    c->x[1] = (uint64_t)(uint32_t)idx;
}
static void svc_cancel_synchronization(Cpu *c, RtThread *t) { (void)t; ret(c, sync_cancel((uint32_t)c->x[0])); }

static void svc_arbitrate_lock(Cpu *c, RtThread *t) {
    if (c->x[1] & 3) {
        ret(c, R_INVALID_ADDRESS);
        return;
    }
    ret(c, sync_arbitrate_lock(t, (uint32_t)c->x[0], c->x[1], (uint32_t)c->x[2]));
}

static void svc_arbitrate_unlock(Cpu *c, RtThread *t) {
    ret(c, c->x[0] & 3 ? R_INVALID_ADDRESS : sync_arbitrate_unlock(t, c->x[0]));
}

static void svc_wait_process_wide_key_atomic(Cpu *c, RtThread *t) {
    if (c->x[0] & 3) {
        ret(c, R_INVALID_ADDRESS);
        return;
    }
    ret(c, sync_cv_wait(t, c->x[0], c->x[1], (uint32_t)c->x[2], s64(c->x[3])));
}

static void svc_signal_process_wide_key(Cpu *c, RtThread *t) {
    (void)t;
    sync_cv_signal(c->x[0], (int)(int32_t)c->x[1]);   // svcSignalProcessWideKey returns nothing
}

static void svc_wait_for_address(Cpu *c, RtThread *t) {
    uint32_t type = (uint32_t)c->x[1];
    int64_t v = type == 3 ? s64(c->x[2]) : (int64_t)(int32_t)c->x[2];
    ret(c, sync_wait_for_address(t, c->x[0], type, v, s64(c->x[3])));
}

static void svc_signal_to_address(Cpu *c, RtThread *t) {
    (void)t;
    ret(c, sync_signal_to_address(c->x[0], (uint32_t)c->x[1], (int32_t)c->x[2], (int)(int32_t)c->x[3]));
}

// SynchronizePreemptionState clears the calling thread's "preempted by the scheduled rotation" state. The virtual
// cores have no scheduled rotation (threads.md), so there is never a state to clear.
static void svc_synchronize_preemption_state(Cpu *c, RtThread *t) {
    (void)c;
    (void)t;
}

// ---- IPC
static void svc_connect_to_named_port(Cpu *c, RtThread *t) {
    (void)t;
    uint32_t h = 0;
    ret(c, ipc_connect_named(c->x[1], &h));
    c->x[1] = h;
}
static void svc_send_sync_request(Cpu *c, RtThread *t) { ret(c, ipc_send_sync(t, (uint32_t)c->x[0], t->tlr, 0x100)); }
// The message is in a buffer of the caller's instead of its TLS: page-aligned, a whole number of pages (mesosphere's
// SendSyncRequestWithUserBuffer checks, in its order).
static void svc_send_sync_request_with_user_buffer(Cpu *c, RtThread *t) {
    uint64_t msg = c->x[0], size = c->x[1];
    if (msg & 0xfff) ret(c, R_INVALID_ADDRESS);
    else if (!size || (size & 0xfff)) ret(c, R_INVALID_SIZE);
    else if (msg + size <= msg) ret(c, R_INVALID_CURRENT_MEMORY);
    else ret(c, ipc_send_sync(t, (uint32_t)c->x[2], msg, size));
}

// ---- debugging
static void svc_break(Cpu *c, RtThread *t) {
    uint32_t reason = (uint32_t)c->x[0];
    char where[80];
    rt_guest_name(t->last_pc, where, sizeof where);
    if (reason & 0x80000000u) {   // notification only: with no debugger attached the kernel returns at once
        rt_log("kernel: Break notification %#x info %#llx+%#llx from %s", reason, (unsigned long long)c->x[1],
               (unsigned long long)c->x[2], where);
        ret(c, R_OK);
        return;
    }
    rt_say("kernel: the game called svcBreak(reason %#x, info %#llx, size %#llx) from %s: an abort", reason,
           (unsigned long long)c->x[1], (unsigned long long)c->x[2], where);
    if (c->x[2] >= 4 && c->x[2] <= 0x100 && mem_guest_ok(c->x[1], c->x[2], 0)) {
        const uint32_t *w = (const uint32_t *)(uintptr_t)c->x[1];
        rt_say("kernel: break info words %#x %#x", w[0], c->x[2] >= 8 ? w[1] : 0);
    }
    kern_crash_report(c, "svcBreak");
    kern_exit_process(75, "the game aborted (svcBreak)");
}

static void svc_output_debug_string(Cpu *c, RtThread *t) {
    (void)t;
    uint64_t n = c->x[1] > 4096 ? 4096 : c->x[1];
    if (!mem_guest_ok(c->x[0], n, 0)) {
        ret(c, R_INVALID_POINTER);
        return;
    }
    rt_log("guest: %.*s", (int)n, (const char *)(uintptr_t)c->x[0]);
    ret(c, R_OK);
}

// ---- GetInfo. doc: docs/dev/reference/kernel.md#getinfo
static uint64_t g_entropy[4];
static uint64_t g_exception_context;

static void svc_get_info(Cpu *c, RtThread *t) {
    (void)t;
    uint32_t type = (uint32_t)c->x[1], h = (uint32_t)c->x[2];
    uint64_t sub = c->x[3], v = 0;
    uint32_t r = R_OK;
    const KProcessInfo *p = kern_process();
    int process = h == HANDLE_PSEUDO_PROCESS;
    if (mem_info(type, &v)) {
        if (!process) r = R_INVALID_HANDLE;
        else if (sub) r = R_INVALID_COMBINATION;
    } else switch (type) {
    case 0: v = p->core_mask; break;                                       // CoreMask
    case 1:                                                                // PriorityMask
        for (int i = p->prio_hi; i <= p->prio_lo; i++) v |= 1ull << i;
        break;
    case 8: v = 0; break;                                                  // DebuggerAttached
    case 11:                                                               // RandomEntropy
        if (sub > 3) r = R_INVALID_COMBINATION;
        else v = g_entropy[sub];
        break;
    case 18: v = p->program_id; break;                                     // ProgramId
    case 20: v = g_exception_context; break;                               // UserExceptionContextAddress
    case 23: v = 1; break;                                                 // IsApplication
    default: {
        char where[80];
        rt_say("kernel: GetInfo type %u (handle %#x, subtype %#llx) from %s: no answer known for this type", type, h,
               (unsigned long long)sub, rt_guest_name(t->last_pc, where, sizeof where));
        kern_exit_process(73, "an unimplemented GetInfo type was reached");
    }
    }
    if (!r && type <= 1 && !process) r = R_INVALID_HANDLE;
    rt_log("kernel: GetInfo %u sub %#llx -> %#x value %#llx", type, (unsigned long long)sub, r, (unsigned long long)v);
    ret(c, r);
    c->x[1] = v;
}

// ---- the table
typedef struct { uint32_t num; const char *name; SvcFn fn; } SvcRow;
static const SvcRow ROWS[] = {
    {0x01, "SetHeapSize", svc_set_heap_size},
    {0x02, "SetMemoryPermission", svc_set_memory_permission},
    {0x03, "SetMemoryAttribute", svc_set_memory_attribute},
    {0x04, "MapMemory", svc_map_memory},
    {0x05, "UnmapMemory", svc_unmap_memory},
    {0x06, "QueryMemory", svc_query_memory},
    {0x07, "ExitProcess", svc_exit_process},
    {0x08, "CreateThread", svc_create_thread},
    {0x09, "StartThread", svc_start_thread},
    {0x0A, "ExitThread", svc_exit_thread},
    {0x0B, "SleepThread", svc_sleep_thread},
    {0x0C, "GetThreadPriority", svc_get_thread_priority},
    {0x0D, "SetThreadPriority", svc_set_thread_priority},
    {0x0E, "GetThreadCoreMask", svc_get_thread_core_mask},
    {0x0F, "SetThreadCoreMask", svc_set_thread_core_mask},
    {0x10, "GetCurrentProcessorNumber", svc_get_current_processor_number},
    {0x11, "SignalEvent", svc_signal_event},
    {0x12, "ClearEvent", svc_clear_event},
    {0x13, "MapSharedMemory", svc_map_shared_memory},
    {0x14, "UnmapSharedMemory", svc_unmap_shared_memory},
    {0x15, "CreateTransferMemory", svc_create_transfer_memory},
    {0x16, "CloseHandle", svc_close_handle},
    {0x17, "ResetSignal", svc_reset_signal},
    {0x18, "WaitSynchronization", svc_wait_synchronization},
    {0x19, "CancelSynchronization", svc_cancel_synchronization},
    {0x1A, "ArbitrateLock", svc_arbitrate_lock},
    {0x1B, "ArbitrateUnlock", svc_arbitrate_unlock},
    {0x1C, "WaitProcessWideKeyAtomic", svc_wait_process_wide_key_atomic},
    {0x1D, "SignalProcessWideKey", svc_signal_process_wide_key},
    {0x1F, "ConnectToNamedPort", svc_connect_to_named_port},
    {0x21, "SendSyncRequest", svc_send_sync_request},
    {0x22, "SendSyncRequestWithUserBuffer", svc_send_sync_request_with_user_buffer},
    {0x23, "SendAsyncRequestWithUserBuffer", NULL},
    {0x25, "GetThreadId", svc_get_thread_id},
    {0x26, "Break", svc_break},
    {0x27, "OutputDebugString", svc_output_debug_string},
    {0x28, "ReturnFromException", NULL},
    {0x29, "GetInfo", svc_get_info},
    {0x2C, "MapPhysicalMemory", svc_map_physical},
    {0x2D, "UnmapPhysicalMemory", svc_unmap_physical},
    {0x32, "SetThreadActivity", NULL},
    {0x33, "GetThreadContext3", NULL},
    {0x34, "WaitForAddress", svc_wait_for_address},
    {0x35, "SignalToAddress", svc_signal_to_address},
    {0x36, "SynchronizePreemptionState", svc_synchronize_preemption_state},
    {0x40, "CreateSession", NULL},
    {0x41, "AcceptSession", NULL},
    {0x43, "ReplyAndReceive", NULL},
    {0x44, "ReplyAndReceiveWithUserBuffer", NULL},
    {0x45, "CreateEvent", svc_create_event},
    {0x4B, "CreateCodeMemory", NULL},
    {0x50, "CreateSharedMemory", NULL},
    {0x51, "MapTransferMemory", svc_map_transfer_memory},
    {0x52, "UnmapTransferMemory", svc_unmap_transfer_memory},
    {0x70, "CreatePort", NULL},
    {0x72, "ConnectToPort", NULL},
    {0x80, "Svc0x80 (Switch 2, unnamed)", NULL},
};
#define NROWS ((int)(sizeof ROWS / sizeof ROWS[0]))

static const SvcRow *by_num[256];
static uint64_t counts[256];
static uint32_t first_order[256];
static uint32_t nfirst;
static int g_trace = -1;

static void table_init(void) {
    for (int i = 0; i < NROWS; i++) by_num[ROWS[i].num] = &ROWS[i];
    for (int i = 0; i < 4; i++)
        if (!plat_random(&g_entropy[i], sizeof g_entropy[i])) g_entropy[i] = plat_now_ns() * 0x9E3779B97F4A7C15ull;
    g_exception_context = mem_kernel_alloc(0x1000);
    g_trace = cfg_bool("trace-svc");
}

void rt_svc(Cpu *c, uint32_t imm, uint64_t pc) {
    RtThread *t = kern_thread_of(c);
    if (g_trace < 0) table_init();   // the first SVC comes from the main thread, before any other starts
    imm &= 0xff;
    t->last_svc = imm;
    t->last_pc = pc;
    t->nsvc++;
    if (__atomic_fetch_add(&counts[imm], 1, __ATOMIC_RELAXED) == 0) {
        uint32_t k = __atomic_fetch_add(&nfirst, 1, __ATOMIC_RELAXED);
        first_order[k] = imm;
        char where[80];
        rt_log("svc: first %#04x %s from %s", imm, by_num[imm] ? by_num[imm]->name : "(not an SVC Horizon has)",
               rt_guest_name(pc, where, sizeof where));
    }
    core_checkpoint(t);
    const SvcRow *row = by_num[imm];
    if (!row || !row->fn) {
        char where[80];
        rt_say("kernel: SVC %#04x %s reached from %s is not implemented", imm, row ? row->name : "(unknown)",
               rt_guest_name(pc, where, sizeof where));
        kern_crash_report(c, "unimplemented SVC");
        kern_exit_process(74, "an unimplemented SVC was reached");
    }
    if (g_trace)
        rt_log("svc %s(%#llx, %#llx, %#llx, %#llx)", row->name, (unsigned long long)c->x[0], (unsigned long long)c->x[1],
               (unsigned long long)c->x[2], (unsigned long long)c->x[3]);
    row->fn(c, t);
    if (g_trace) rt_log("svc %s -> %#llx, %#llx", row->name, (unsigned long long)c->x[0], (unsigned long long)c->x[1]);
}

uint64_t kern_svc_count(uint32_t svc) { return counts[svc & 0xff]; }

void kern_svc_report(void) {
    uint32_t n = __atomic_load_n(&nfirst, __ATOMIC_RELAXED);
    rt_log("svc report: %u distinct SVCs reached, in first-reached order:", n);
    for (uint32_t i = 0; i < n; i++) {
        uint32_t s = first_order[i];
        rt_log("svc report: %#04x %-30s %llu", s, by_num[s] ? by_num[s]->name : "?", (unsigned long long)counts[s]);
    }
    uint64_t req, yielded;
    kern_ipc_counts(&req, &yielded);
    rt_log("svc report: %llu IPC requests, %llu of them with the thread's core given up meanwhile (ipc-yield)",
           (unsigned long long)req, (unsigned long long)yielded);
}
