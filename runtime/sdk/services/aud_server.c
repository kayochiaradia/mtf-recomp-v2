// The audio renderer's server on a thread of the system process. doc: docs/dev/reference/audio.md#the-server
//
// What the console does: the audio system module serves aud:u; its server code (nn::audio::server, the same code the
// SDK carries for its CPU renderer) opens renderers, generates their command lists and hands them to the ADSP.
// What we do: the SDK's copy of that code runs lifted, on a thread of the system process (threads.md), which the
// handlers of aud.c ask for each command. Its threads, mutexes and IPC are the server code's own (an sf object called
// through its vtable, the DFC calling convention: nn::sf's direct-function-call proxies use it inside one process).
// Before any server code runs, the thread gets the nn::os thread object every SDK thread has (TLR + 0x1f8, which
// nn::os's critical sections read for the thread's handle at + 0x1b0): the work nn::os's thread entry does on the
// console, done here with the SDK's own SetupThreadObjectUnsafe.
#include "aud_server.h"

#include <string.h>

#include "base/log.h"
#include "boot/boot.h"
#include "hostfn.h"
#include "kernel/kernel.h"
#include "loader/override.h"
#include "memory/mem.h"
#include "platform/platform.h"

#define STACK_SIZE 0x40000ull     // the server thread's guest stack (assumption: the module's own size is not known)
#define SCRATCH_SIZE 0x10000ull   // one call's arguments
#define THREAD_OBJ_SIZE 0x400ull  // nn::os::ThreadType is 0x1c0 bytes in SDK 20.5 (SetupThreadObjectUnsafe's memset)
// Kernel priority 21: nn::os priority -7, the one the server code gives its own rendering thread
// (AudioRenderSystemManager::InitializeUnsafe). The module's IPC thread's priority is not known (assumption).
#define SERVER_PRIORITY 21
#define TLR_THREAD_TYPE 0x1f8     // nn::os::GetCurrentThread: TPIDRRO_EL0 + 0x1f8
#define THREAD_HANDLE 0x1b0       // InternalCriticalSectionImplByHorizon::Enter: the ThreadType's handle

static PlatMutex g_lock = PLAT_MUTEX_INIT;    // the queue below
static PlatCond g_work, g_done;
static PlatMutex g_one = PLAT_MUTEX_INIT;     // one call at a time
static AudsrvFn g_fn;
static void *g_ctx;
static int g_finished, g_started, g_test;
static uint64_t g_entry, g_scratch, g_scratch_used, g_manager;

uint64_t audsrv_scratch(uint64_t size) {
    size = (size + 15) & ~15ull;
    if (g_scratch_used + size > SCRATCH_SIZE) rt_fatal("audio server: a call needs more than %#llx bytes of arguments",
                                                       (unsigned long long)SCRATCH_SIZE);
    uint64_t a = g_scratch + g_scratch_used;
    g_scratch_used += size;
    memset((void *)(uintptr_t)a, 0, (size_t)size);
    return a;
}

uint32_t audsrv_method(Cpu *c, uint64_t obj, int slot, float s0, int n, const uint64_t *args) {
    uint64_t vt = *(const uint64_t *)(uintptr_t)obj;
    uint64_t fn = *(const uint64_t *)(uintptr_t)(vt + 8ull * (uint64_t)slot);
    uint64_t a[8] = {obj};
    for (int i = 0; i < n && i < 7; i++) a[i + 1] = args[i];
    memset(&c->v[0], 0, sizeof c->v[0]);
    memcpy(&c->v[0], &s0, sizeof s0);
    return (uint32_t)rt_call(c, fn, 8, a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7]);
}

uint64_t audsrv_manager(Cpu *c) {
    if (g_manager) return g_manager;
    uint64_t fn = boot_symbol("_ZN2nn5audio31CreateAudioRendererManagerByDfcEv");
    if (!fn) return 0;
    uint64_t out = audsrv_scratch(16);   // the SharedPointer the function returns (x8: the result's memory)
    c->x[8] = out;
    rt_call(c, fn, 0);
    g_manager = *(const uint64_t *)(uintptr_t)out;
    rt_log("audio server: the server's IAudioRendererManager is at %#llx", (unsigned long long)g_manager);
    return g_manager;
}

// nn::os SystemEventType: + 0x28 the kind (1 an in-process event, 2 an inter-process one: CreateSystemEvent,
// sdk+0x144d40 / 0x144d58). The server's renderer event is AutoClear (EventClearMode 1, sdk+0x20fc4c).
enum { SYSEV_KIND = 0x28, SYSEV_LOCAL = 1, SYSEV_INTERPROCESS = 2, CLEAR_AUTO = 1 };

static void event_interprocess(Cpu *c, uint64_t ev) {
    uint8_t kind = *(const uint8_t *)(uintptr_t)(ev + SYSEV_KIND);
    if (kind == SYSEV_INTERPROCESS) return;
    if (kind != SYSEV_LOCAL) rt_fatal("audio server: the renderer's system event at %#llx is not initialised (%u)",
                                      (unsigned long long)ev, kind);
    uint64_t destroy = boot_symbol("_ZN2nn2os18DestroySystemEventEPNS0_15SystemEventTypeE");
    uint64_t create = boot_symbol("_ZN2nn2os17CreateSystemEventEPNS0_15SystemEventTypeENS0_14EventClearModeEb");
    if (!destroy || !create) rt_fatal("audio server: the SDK has no nn::os::CreateSystemEvent / DestroySystemEvent");
    rt_call(c, destroy, 1, ev);
    uint32_t r = (uint32_t)rt_call(c, create, 3, ev, (uint64_t)CLEAR_AUTO, 1ull);
    if (r) rt_fatal("audio server: CreateSystemEvent (inter-process) failed: %#x", r);
    rt_log("audio server: the renderer's system event at %#llx is now an inter-process event",
           (unsigned long long)ev);
}

// The renderer's sf object: its AudioRendererImpl at + 0x10 (the method thunks: sdk+0x20f858 adds 0x70 for the
// AudioRenderSystem, which AudioRendererImpl::Initialize puts at + 0x60); the impl's "added to the render manager" byte
// at + 0x49 (sdk+0x20f03c, sdk+0x20f9e8: Remove when set); AudioRenderSystem::QuerySystemEvent's SystemEventType* at
// + 0x2a0 (sdk+0x20c930).
enum { RENDERER_IMPL = 0x10, IMPL_ADDED = 0x49, IMPL_SYSTEM = 0x60, SYSTEM_EVENT = 0x2a0 };

void audsrv_renderer_opened(Cpu *c, uint64_t obj) {
    uint64_t impl = obj + RENDERER_IMPL, sys = impl + IMPL_SYSTEM;
    event_interprocess(c, *(const uint64_t *)(uintptr_t)(sys + SYSTEM_EVENT));
    uint64_t get = boot_symbol("_ZN2nn5audio6server24AudioRenderSystemManager11GetInstanceEv");
    uint64_t add = boot_symbol("_ZN2nn5audio6server24AudioRenderSystemManager3AddERNS1_17AudioRenderSystemE");
    if (!get || !add) rt_fatal("audio server: the SDK has no AudioRenderSystemManager to render with");
    uint64_t mgr = rt_call(c, get, 0);
    uint64_t added = rt_call(c, add, 2, mgr, sys) & 1;
    *(uint8_t *)(uintptr_t)(impl + IMPL_ADDED) = (uint8_t)added;
    rt_log("audio server: renderer %#llx %s the render manager", (unsigned long long)obj,
           added ? "joined" : "was already in");
}

// Gives the thread the nn::os thread object SDK code expects (see the top of the file).
static void attach_os_thread(Cpu *c, uint64_t stack_lo) {
    uint64_t setup = boot_symbol("_ZN2nn2os6detail23SetupThreadObjectUnsafeEPNS0_10ThreadTypeEPFvPvES4_S4_mi");
    if (!setup && g_test) return;
    if (!setup) rt_fatal("audio server: the SDK has no nn::os::detail::SetupThreadObjectUnsafe");
    uint64_t tt = mem_kernel_alloc(THREAD_OBJ_SIZE);
    rt_call(c, setup, 6, tt, 0, 0, stack_lo, STACK_SIZE, (uint64_t)(int64_t)(SERVER_PRIORITY - 28));
    *(uint32_t *)(uintptr_t)(tt + THREAD_HANDLE) = kern_self_handle_value();
    *(uint64_t *)(uintptr_t)(c->tpidrro + TLR_THREAD_TYPE) = tt;
}

// The server thread: waits for a call, runs it, says it is done. Never returns.
static void server_main(Cpu *c) {
    attach_os_thread(c, c->x[0]);
    for (;;) {
        kern_core_leave();   // waiting for work holds no core
        plat_mutex_lock(&g_lock);
        while (!g_fn) plat_cond_wait(&g_work, &g_lock);
        AudsrvFn fn = g_fn;
        void *ctx = g_ctx;
        plat_mutex_unlock(&g_lock);
        kern_core_enter();
        g_scratch_used = 0;
        fn(c, ctx);
        plat_mutex_lock(&g_lock);
        g_fn = NULL;
        g_finished = 1;
        plat_cond_broadcast(&g_done);
        plat_mutex_unlock(&g_lock);
    }
}

static void start_locked(void) {
    if (g_started) return;
    if (!g_entry) rt_fatal("audio server: its thread's entry was not registered before the boot");
    uint64_t stack = mem_kernel_alloc(STACK_SIZE);
    g_scratch = mem_kernel_alloc(SCRATCH_SIZE);
    if (!stack || !g_scratch) rt_fatal("audio server: no guest memory for its thread");
    uint32_t r = kern_sys_thread_start(g_entry, stack, stack + STACK_SIZE, SERVER_PRIORITY, NULL);
    if (r) rt_fatal("audio server: its thread did not start (%#x)", r);
    g_started = 1;
}

void audsrv_run(AudsrvFn fn, void *ctx) {
    plat_mutex_lock(&g_one);
    start_locked();
    plat_mutex_lock(&g_lock);
    g_fn = fn;
    g_ctx = ctx;
    g_finished = 0;
    plat_cond_signal(&g_work);
    while (!g_finished) plat_cond_wait(&g_done, &g_lock);
    plat_mutex_unlock(&g_lock);
    plat_mutex_unlock(&g_one);
}

static void registrar(void) { g_entry = rt_hostfn_register("mtf::audio_server_main", server_main); }

void audsrv_register(void) { ovr_add_registrar(registrar); }

void audsrv_test_setup(void) {
    g_test = 1;
    if (!g_entry) registrar();
}
