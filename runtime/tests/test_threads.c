// Self-tests of threads: create / start / exit, priority and core-mask checks, TLS, the thread handle signalled when
// it ends, StartThread returning with the thread on the scheduler. doc: docs/dev/reference/threads.md#how-to-test-it
#include <stdlib.h>

#include "base/cfg.h"
#include "base/log.h"
#include "base/result.h"
#include "hostfn.h"
#include "kernel/kern_int.h"
#include "memory/mem.h"
#include "platform/platform.h"
#include "selftest.h"

typedef struct {
    uint64_t tls;
    uint32_t core, ran;
    uint64_t tls_word;
    uint32_t close_handle, close_result, host_id, fpcr;
} Seen;

static void worker(Cpu *c) {
    Seen *s = (Seen *)(uintptr_t)c->x[0];
    s->tls = c->tpidrro;
    s->fpcr = (uint32_t)c->fpcr;
    *(uint64_t *)(uintptr_t)(c->tpidrro + 0x100) = 0xabcdef;   // the thread's own TLS page is writable guest memory
    s->tls_word = *(uint64_t *)(uintptr_t)(c->tpidrro + 0x100);
    s->core = (uint32_t)st_svc(c, 0x10, 0);   // GetCurrentProcessorNumber
    s->ran = 1;
    if (s->close_handle) {
        s->close_result = (uint32_t)st_svc(c, 0x16, 1, (uint64_t)s->close_handle);
        __atomic_store_n(&s->host_id, plat_thread_id(), __ATOMIC_RELEASE);
    }
    st_svc(c, 0x0A, 0);
}

// A thread can close its only handle and exit. Observe the end of the host thread, which comes after the
// guest's exit signal and its jump out of generated code.
static int closed_thread_ended(Seen *s) {
    uint64_t end = plat_now_ns() + 2000000000ull;
    while (plat_now_ns() < end) {
        uint32_t id = __atomic_load_n(&s->host_id, __ATOMIC_ACQUIRE);
        if (id) {
            PlatThreadInfo threads[256];
            int n = plat_threads_list(threads, 256);
            for (int i = 0; i < n; i++)
                if (threads[i].id == id && !threads[i].alive) return 1;
        }
        plat_sleep_ns(1000000);
    }
    return 0;
}

static void t_create(Cpu *c) {
    uint64_t entry = 0;
    RtModule m = rt_hostfn_module();
    for (uint64_t i = 0; i < m.count; i++)
        if (m.fns[i] == worker) entry = m.addrs[i];
    uint64_t stack = st_alloc(0x10000) + 0x10000, arg = st_alloc(0x1000);
    // the NPDM allows priorities 28..59 and cores 0..5
    CHECK_EQ(st_svc(c, 0x08, 6, (uint64_t)0, entry, arg, stack, (uint64_t)27, (uint64_t)0), R_INVALID_PRIORITY);
    CHECK_EQ(st_svc(c, 0x08, 6, (uint64_t)0, entry, arg, stack, (uint64_t)60, (uint64_t)0), R_INVALID_PRIORITY);
    CHECK_EQ(st_svc(c, 0x08, 6, (uint64_t)0, entry, arg, stack, (uint64_t)44, (uint64_t)6), R_INVALID_CORE_ID);
    // a thread on core 5, its TLS, its end
    Seen *s = (Seen *)(uintptr_t)arg;
    uint64_t fpcr = c->fpcr;
    c->fpcr = 1u << 24;   // FZ: a new thread starts with its creator's
    CHECK_EQ(st_svc(c, 0x08, 6, (uint64_t)0, entry, arg, stack, (uint64_t)40, (uint64_t)5), 0);
    c->fpcr = fpcr;
    uint32_t h = (uint32_t)c->x[1];
    CHECK_EQ(st_svc(c, 0x0C, 2, (uint64_t)0, (uint64_t)h), 0);   // GetThreadPriority
    CHECK_EQ(c->x[1], 40);
    CHECK_EQ(st_svc(c, 0x0D, 2, (uint64_t)h, (uint64_t)41), 0);  // SetThreadPriority before it starts
    CHECK_EQ(st_svc(c, 0x0E, 3, (uint64_t)0, (uint64_t)0, (uint64_t)h), 0);   // GetThreadCoreMask
    CHECK_EQ(c->x[1], 5);
    CHECK_EQ(c->x[2], 1u << 5);
    CHECK_EQ(st_svc(c, 0x0F, 3, (uint64_t)h, (uint64_t)5, (uint64_t)0x40), R_INVALID_CORE_ID);   // core 6
    CHECK_EQ(st_svc(c, 0x0F, 3, (uint64_t)h, (uint64_t)4, (uint64_t)0x20), R_INVALID_COMBINATION);
    CHECK_EQ(st_svc(c, 0x0F, 3, (uint64_t)h, (uint64_t)5, (uint64_t)0x30), 0);
    CHECK_EQ(st_svc(c, 0x09, 1, (uint64_t)h), 0);
    CHECK_EQ(st_svc(c, 0x09, 1, (uint64_t)h), R_INVALID_STATE);   // started already
    uint64_t hs = st_alloc(0x1000);
    *(uint32_t *)(uintptr_t)hs = h;
    CHECK_EQ(st_svc(c, 0x18, 4, (uint64_t)0, hs, (uint64_t)1, (uint64_t)1000000000), 0);
    CHECK_EQ(s->ran, 1);
    CHECK(s->core == 4 || s->core == 5);
    CHECK_EQ(s->fpcr, 1u << 24);
    CHECK(s->tls != c->tpidrro);
    CHECK_EQ(s->tls & 0x1ff, 0);
    CHECK_EQ(s->tls_word, 0xabcdef);
    MemRange k = mem_region("kernel");
    CHECK(s->tls - k.base < k.size);   // TLS pages come from the kernel's region
    CHECK_EQ(st_svc(c, 0x16, 1, (uint64_t)h), 0);
    uint64_t detached_arg = st_alloc(0x1000);
    Seen *detached = (Seen *)(uintptr_t)detached_arg;
    CHECK_EQ(st_svc(c, 0x08, 6, (uint64_t)0, entry, detached_arg, stack, (uint64_t)40, (uint64_t)5), 0);
    detached->close_handle = (uint32_t)c->x[1];
    CHECK_EQ(st_svc(c, 0x09, 1, (uint64_t)detached->close_handle), 0);
    CHECK(closed_thread_ended(detached));
    CHECK_EQ(detached->close_result, 0);
    // the main thread: the NPDM's priority and core
    CHECK_EQ(st_svc(c, 0x0C, 2, (uint64_t)0, (uint64_t)0xFFFF8000), 0);
    CHECK_EQ(c->x[1], 44);
    CHECK_EQ(st_svc(c, 0x10, 0), 0);
    // a mask that leaves the current core out moves the thread at its next SVC; ideal -2 restores the NPDM's core
    CHECK_EQ(st_svc(c, 0x0F, 3, (uint64_t)0xFFFF8000, (uint64_t)2, (uint64_t)0x4), 0);
    CHECK_EQ(st_svc(c, 0x10, 0), 2);
    CHECK_EQ(st_svc(c, 0x0F, 3, (uint64_t)0xFFFF8000, (uint64_t)-2, (uint64_t)0), 0);
    CHECK_EQ(st_svc(c, 0x10, 0), 0);
}

// StartThread returns with the new thread on the scheduler (holding a core or queued for one), however late its host
// thread starts: thread-start-delay holds every new host thread back 60 ms. thread-start-wait 0 returns before it, the
// earlier behaviour; a wait shorter than the delay returns at its bound and the thread still runs.
static uint32_t start_late(Cpu *c, uint64_t entry, uint64_t stack, const char *wait_ms, uint64_t *took_ms) {
    cfg_set("thread-start-wait", wait_ms, "self-test");
    uint64_t arg = st_alloc(0x1000);
    if (st_svc(c, 0x08, 6, (uint64_t)0, entry, arg, stack, (uint64_t)40, (uint64_t)5)) return 0;
    uint32_t h = (uint32_t)c->x[1];
    uint64_t t0 = plat_now_ns();
    if (st_svc(c, 0x09, 1, (uint64_t)h)) return 0;
    *took_ms = (plat_now_ns() - t0) / 1000000ull;
    return h;
}

static int ran_and_closed(Cpu *c, uint32_t h) {
    uint64_t hs = st_alloc(0x1000);
    *(uint32_t *)(uintptr_t)hs = h;
    int ok = st_svc(c, 0x18, 4, (uint64_t)0, hs, (uint64_t)1, (uint64_t)2000000000) == 0;
    return st_svc(c, 0x16, 1, (uint64_t)h) == 0 && ok;
}

static void t_start_waits(Cpu *c) {
    uint64_t entry = 0;
    RtModule m = rt_hostfn_module();
    for (uint64_t i = 0; i < m.count; i++)
        if (m.fns[i] == worker) entry = m.addrs[i];
    uint64_t stack = st_alloc(0x10000) + 0x10000, took = 0;
    cfg_set("thread-start-delay", "60", "self-test");
    uint32_t h = start_late(c, entry, stack, "1000", &took);
    CHECK(h != 0);
    CHECK_EQ(kern_thread_scheduled(h), 1);   // on the scheduler when StartThread returned
    CHECK(took >= 60);
    CHECK(ran_and_closed(c, h));
    h = start_late(c, entry, stack, "0", &took);   // the switch: back to returning at once
    CHECK(h != 0);
    CHECK_EQ(kern_thread_scheduled(h), 0);
    CHECK(took < 60);
    CHECK(ran_and_closed(c, h));
    h = start_late(c, entry, stack, "10", &took);   // the bound passes: StartThread returns, logged, the thread runs
    CHECK(h != 0);
    CHECK_EQ(kern_thread_scheduled(h), 0);
    CHECK(took >= 10 && took < 60);
    CHECK(ran_and_closed(c, h));
    CHECK_EQ(kern_thread_scheduled(0x1234), -1);
    cfg_set("thread-start-delay", "0", "self-test");
    cfg_set("thread-start-wait", "1000", "self-test");
}

// SleepThread: never early, on the timer and on the condition wait. While it sleeps a worse thread queued for its core
// runs there, and a CancelSynchronization of it does not end the sleep: it stays for the next wait. 0, -1 and -2 yield.
typedef struct { uint32_t handle, result; int ran; } Canceller;

static void canceller(Cpu *c) {
    Canceller *a = (Canceller *)(uintptr_t)c->x[0];
    a->result = (uint32_t)st_svc(c, 0x19, 1, (uint64_t)a->handle);
    a->ran = 1;
    st_svc(c, 0x0A, 0);
}

static int cmp_u64(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return (x > y) - (x < y);
}

static uint64_t sleep_late(Cpu *c, uint64_t ns) {
    uint64_t t0 = plat_now_ns();
    st_svc(c, 0x0B, 1, ns);
    uint64_t took = plat_now_ns() - t0;
    CHECK(took >= ns);
    return took >= ns ? took - ns : 0;
}

static void t_sleep_thread(Cpu *c) {
    RtThread *self = kern_self();
    int was = thread_sleep_on_timer(1);
    uint64_t median[2];
    for (int on = 0; on < 2; on++) {
        thread_sleep_on_timer(on);
        uint64_t late[15], sleeps = self->n_sleep;
        for (int i = 0; i < 15; i++) late[i] = sleep_late(c, 2100000 + (uint64_t)i * 37000);
        CHECK_EQ(self->n_sleep - sleeps, 15);
        qsort(late, 15, sizeof *late, cmp_u64);
        median[on] = late[7];
        sleep_late(c, 1);
        sleep_late(c, 100000);

        uint64_t arg = st_alloc(0x1000);
        Canceller *a = (Canceller *)(uintptr_t)arg;
        a->handle = kern_self_handle_value();
        int core = (int)st_svc(c, 0x10, 0);
        uint32_t h = st_thread(c, canceller, arg, 59, core);
        CHECK_EQ(a->ran, 0);   // this thread holds the core
        sleep_late(c, 30000000);
        CHECK_EQ(a->ran, 1);
        CHECK_EQ(a->result, 0);
        CHECK_EQ(st_svc(c, 0x10, 0), core);   // back on its core
        CHECK_EQ(st_svc(c, 0x18, 4, (uint64_t)0, arg, (uint64_t)0, (uint64_t)1000000), R_CANCELLED);
        CHECK(ran_and_closed(c, h));

        uint64_t yields = self->n_yield;
        sleeps = self->n_sleep;
        for (int64_t kind = 0; kind >= -2; kind--) st_svc(c, 0x0B, 1, (uint64_t)kind);
        CHECK_EQ(self->n_yield - yields, 3);
        CHECK_EQ(self->n_sleep, sleeps);
    }
    thread_sleep_on_timer(was);
    // typically 0.4 ms; the condition wait's depends on the system's timer resolution (0.5 to 15 ms) and is only logged
    CHECK(median[1] < 2000000);
    rt_log("selftest: sleep-thread: median lateness %.3f ms on the timer, %.3f ms on the condition wait",
           median[1] / 1e6, median[0] / 1e6);
}

static void setup(void) {
    st_guest_fn("<selftest thread worker>", worker);
    st_guest_fn("<selftest sleep canceller>", canceller);
}

const SelfTest st_threads[] = {
    {"threads", setup, t_create},
    {"thread-start", NULL, t_start_waits},   // the worker is registered by the setup above
    {"sleep-thread", NULL, t_sleep_thread},
    {NULL, NULL, NULL},
};
