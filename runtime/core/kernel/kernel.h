// The kernel the guest sees: threads on six virtual cores, handles, events, the synchronization SVCs, IPC sessions
// to system services, and the SVC table (rt_svc). doc: docs/dev/reference/kernel.md
//
// What layers above use: boot starts the process and its main thread; sdk/ipc registers named ports and serves
// sessions; the tests drive threads and waits directly. The kernel knows nothing about any service.
#pragma once
#include <stdint.h>

#include "cpu.h"
#include "platform/platform.h"

typedef struct RtThread RtThread;
typedef struct KObject KObject;

// ---- the process (from the main module's NPDM). doc: docs/dev/reference/kernel.md#the-process
typedef struct {
    uint64_t program_id;
    int main_priority, main_core;      // META +0xE, +0xF
    uint64_t main_stack_size;          // META +0x1C
    int prio_hi, prio_lo;              // ThreadInfo capability: highest (smallest number) and lowest priority
    uint64_t core_mask;                // ThreadInfo capability: the cores the process may use
    int handle_table_size;             // HandleTableSize capability
} KProcessInfo;
void kern_init(const KProcessInfo *p);
const KProcessInfo *kern_process(void);
uint64_t kern_process_id(void);

// The main thread: entry is a guest address (a host function's, from core/loader/hostfn.c, works too). Its stack is
// mapped by the kernel in the stack region (state Stack), as the loader does on the console. Runs it and waits for
// the process to end (an exit always goes through kern_exit_process); never returns.
void kern_run_main(uint64_t entry) __attribute__((noreturn));
void kern_exit_process(int code, const char *why) __attribute__((noreturn));
void kern_set_exit_hook(void (*fn)(int code));   // runs once, on the exiting thread, before the process ends

// ---- threads seen from host code running on a guest thread
RtThread *kern_self(void);                       // NULL on a host-only thread
uint32_t kern_self_handle_value(void);
// Leaves the guest thread's core while host work that may block runs (a service doing file I/O), and takes it back.
void kern_core_leave(void);
void kern_core_enter(void);
// Starts a thread of the system process at entry (a guest address: a host function's works) with x0 = arg and sp =
// stack_top: console server code the SDK carries runs there, as in the system module that serves it on the console.
// Its handle goes to *handle when not NULL. doc: docs/dev/reference/threads.md#the-system-process
uint32_t kern_sys_thread_start(uint64_t entry, uint64_t arg, uint64_t stack_top, int prio, uint32_t *handle);
int kern_self_is_system(void);                   // 1 on a thread of the system process
// 1 once the thread of a handle has reached the scheduler (holds a core or waits for one), 0 before (created, or
// started with thread-start-wait 0 or past its bound), -1 when the handle is no thread's. For the self-tests.
// doc: docs/dev/reference/threads.md#creating-and-starting
int kern_thread_scheduled(uint32_t handle);

// ---- objects and handles, for system services (sdk/ipc). A KObject is reference counted; a handle holds one
// reference. doc: docs/dev/reference/kernel.md#handles
enum { KO_THREAD = 1, KO_EVENT, KO_READABLE_EVENT, KO_SESSION, KO_PROCESS, KO_SHARED_MEMORY, KO_TRANSFER_MEMORY };
uint32_t kern_handle_add(KObject *o, uint32_t *out);      // R_OK or R_OUT_OF_HANDLES; takes its own reference
// Allocates both handles under the table lock. Both supplied objects retain their original references.
uint32_t kern_handle_pair(KObject *first, KObject *second, uint32_t *a, uint32_t *b);
KObject *kern_handle_get(uint32_t h, int type);           // a new reference, or NULL; the pseudo-handles resolve
// A second handle to h's object, as a handle copied in an IPC message reaches the receiving process (one handle
// table here: the sender keeps h and closes it on its own). type 0: any.
uint32_t kern_handle_dup(uint32_t h, int type, uint32_t *out);
void kern_obj_ref(KObject *o);
void kern_obj_unref(KObject *o);
int kern_obj_type(const KObject *o);

// Events (the kernel object behind svcCreateEvent): a service keeps the event and hands out its readable side.
KObject *kern_event_new(int autoclear_unused);
void kern_event_signal(KObject *ev);
void kern_event_clear(KObject *ev);
KObject *kern_event_readable(KObject *ev);               // a new reference to the readable side

// Shared memory a service owns (the kernel object behind svcMapSharedMemory): size bytes, zeroed; the guest may map
// it with at most user_perm (1 read, 3 read-write). Writes reach the backing and every guest mapping.
// doc: docs/dev/reference/kernel.md#shared-memory
KObject *kern_shmem_new(uint64_t size, uint32_t user_perm);
void kern_shmem_write(KObject *shm, uint64_t off, const void *src, uint64_t n);
// A run of kern_shmem_write calls: begin 1 before the first, 0 after the last (the guest's read-only mappings are
// made writable once for the run, not once per write).
void kern_shmem_batch(KObject *shm, int begin);

// ---- IPC: named ports and sessions to services the host implements. doc: docs/dev/reference/kernel.md#ipc
typedef struct {
    const char *name;
    // Serves one request: the message (HIPC) sits in guest memory at msg (size bytes); the reply replaces it. The
    // result is the SVC's (R_OK when the request was delivered, whatever the service answered inside the message).
    uint32_t (*request)(void *obj, uint64_t msg, uint64_t size);
    void (*close)(void *obj);
} KSessionOps;
KObject *kern_session_new(const KSessionOps *ops, void *obj);   // one reference, owned by the caller
void *kern_session_obj(KObject *session, const KSessionOps **ops);
typedef uint32_t (*KPortConnect)(KObject **session);           // a new session to the port's service
void kern_port_register(const char *name, KPortConnect connect);
// The ipc-yield setting is the kernel's own copy: taken from the settings here and changed by the kernel's applier
// when the setting changes (the menu, the settings file); each request reads it once. Called at the start.
// doc: docs/dev/reference/settings.md#appliers-and-capabilities
void kern_ipc_settings(void);
void kern_ipc_unpacking(int active);   // IPC releases the client's core until the game module is ready
// IPC requests sent so far, and those whose thread gave its virtual core up while the service answered (ipc-yield).
void kern_ipc_counts(uint64_t *requests, uint64_t *yielded);
int kern_ipc_yield_on(void);   // the kernel's copy of ipc-yield

// ---- for the watchdog and crash reports
// The platform's crash hook (plat_fault_hooks): a guest fault no memory rule explains ends the process with a report.
void kern_fault_crash(const PlatFault *f) __attribute__((noreturn));
void kern_dump_threads(void);
// The CPU account's name for a host thread (base/cpu_account.h): 1 with the label when os_id is a guest thread's.
// doc: docs/dev/reference/memory-budget.md#cpu-time
int kern_thread_label(uint32_t os_id, char *out, size_t n);
void kern_backtrace(const char *tag);   // the calling guest thread's frame chain, each line headed by tag
uint64_t kern_svc_count(uint32_t svc);
void kern_svc_report(void);    // every SVC reached, with its count, to the log
