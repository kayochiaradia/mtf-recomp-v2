// The system tick (CNTVCT_EL0 and svcGetSystemTick): 31.25 MHz on the Switch 2, counted from the process start.
// doc: docs/dev/reference/kernel.md#time
#include "cpu.h"
#include "platform/platform.h"

static uint64_t g_t0;

uint64_t rt_ticks(void) {
    uint64_t now = plat_now_ns();
    uint64_t t0 = __atomic_load_n(&g_t0, __ATOMIC_RELAXED);
    if (!t0) {
        uint64_t zero = 0;
        __atomic_compare_exchange_n(&g_t0, &zero, now, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED);
        t0 = __atomic_load_n(&g_t0, __ATOMIC_RELAXED);
    }
    return (now - t0) / RT_TICK_NS;   // 32 ns a tick: exact, RT_TICK_HZ * RT_TICK_NS = 10^9
}
