// A refused allocation waits for memory before the run ends. doc: docs/dev/reference/memory.md#waiting-for-memory
//
// Adapted from totk-pc-recomp runtime/oom.c @ 386de5197938bc5a3ffb706262a988f7f689a857 (MIT, Copyright (c) 2026
// Valiantsin Dzerakh): Windows refuses commit past the present limit while it makes a system-managed page file larger,
// and the same request succeeds a little later. Kept: the retry every 10 ms for at most 30 s and the commit figures in
// the log. Changed: only a refusal for want of memory waits, one line per wait, no request to the graphics back end
// (its own attempts give its spare memory back, vk_mem.c), the bound is a setting.
#include "mem_wait.h"

#include "log.h"
#include "platform/platform.h"

#define STEP_NS 10000000ull

static uint64_t g_bound_ns = 30000000000ull;   // atomic
static uint64_t g_waits;                       // atomic

void mem_wait_set(int seconds) {
    __atomic_store_n(&g_bound_ns, seconds > 0 ? (uint64_t)seconds * 1000000000ull : 0, __ATOMIC_RELAXED);
}

uint64_t mem_wait_count(void) { return __atomic_load_n(&g_waits, __ATOMIC_RELAXED); }

int mem_wait(const char *what, uint64_t bytes, int (*attempt)(void *arg), void *arg) {
    int r = attempt(arg);
    if (r == MEM_TRY_OK) return 1;
    uint64_t bound = __atomic_load_n(&g_bound_ns, __ATOMIC_RELAXED);
    if (r != MEM_TRY_SHORT || !bound) return 0;
    PlatProcMem m;
    plat_process_memory_ex(&m);   // as it was at the refusal
    uint64_t t0 = plat_now_ns(), spent = 0;
    __atomic_add_fetch(&g_waits, 1, __ATOMIC_RELAXED);
    while (r == MEM_TRY_SHORT && spent < bound) {
        plat_sleep_ns(STEP_NS);
        r = attempt(arg);
        spent = plat_now_ns() - t0;
    }
    rt_log("memory: %s of %llu KiB was refused for want of memory and %s after %.0f ms (when refused: this game %llu MiB "
           "committed, the PC %llu of %llu MiB, %llu MiB of RAM free)", what, (unsigned long long)(bytes >> 10),
           r == MEM_TRY_OK ? "was given" : "still failed", spent / 1e6, (unsigned long long)(m.commit >> 20),
           (unsigned long long)(m.commit_used >> 20), (unsigned long long)(m.commit_limit >> 20),
           (unsigned long long)(m.ram_free >> 20));
    return r == MEM_TRY_OK;
}
