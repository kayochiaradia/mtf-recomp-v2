// Kernel wait measurements. doc: docs/dev/reference/threads.md#wait-counters
#pragma once
#include <stdint.h>

enum { WK_NONE, WK_SYNC, WK_MUTEX, WK_CONDVAR, WK_ARBITER, WK_SLEEP, WK_COUNT };
enum { HANDOVER_BUCKETS = 11 };
extern const unsigned kern_handover_upper_us[HANDOVER_BUCKETS - 1];   // exclusive, final bucket is open

typedef struct {
    uint64_t sleeps[WK_COUNT], asleep_ns[WK_COUNT];
    uint64_t handovers, handover_ns, handover_max_ns, histogram[HANDOVER_BUCKETS];
    uint64_t lock_contended, lock_wait_ns;
    uint64_t spin_handovers, spin_timeouts, spin_ns;
} KernWaitStats;

// Cumulative completed waits. The interval reader also takes and clears the maximum since its previous read.
// Pass NULL for interval_max_ns to observe the totals without closing the interval.
// Returns 0 with outputs untouched when collection is disabled.
int kern_wait_stats_read(KernWaitStats *totals, uint64_t *interval_max_ns);
