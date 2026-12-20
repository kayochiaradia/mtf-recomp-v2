// Kernel wait measurements. doc: docs/dev/reference/threads.md#wait-counters
#pragma once
#include <stdint.h>

enum { WK_NONE, WK_SYNC, WK_MUTEX, WK_CONDVAR, WK_ARBITER, WK_SLEEP, WK_COUNT };
enum { HANDOVER_BUCKETS = 11 };
extern const unsigned kern_handover_upper_us[HANDOVER_BUCKETS - 1];   // exclusive, final bucket is open

typedef struct {
    uint64_t sleeps[WK_COUNT], asleep_ns[WK_COUNT];
    uint64_t handovers, handover_ns, handover_max_ns, histogram[HANDOVER_BUCKETS];
    uint64_t unlock_grants, request_to_grant_ns, grant_to_lock_ns, lock_to_core_ns;
    uint64_t lock_contended, lock_wait_ns;
    uint64_t spin_handovers, spin_timeouts, spin_ns;
    uint64_t resuming_polls, resuming_grants;
} KernWaitStats;

// Cumulative completed waits. The interval reader also takes and clears the maximum since its previous read.
// Pass NULL for interval_max_ns to observe the totals without closing the interval.
// Returns 0 with outputs untouched when collection is disabled.
int kern_wait_stats_read(KernWaitStats *totals, uint64_t *interval_max_ns);

enum { KERN_GRANT_SAMPLES = 512 };
typedef struct {
    uint64_t grant_ns, locked_ns, key;
    uint32_t tid;
} KernGrantSample;
unsigned kern_grant_samples_take(KernGrantSample out[KERN_GRANT_SAMPLES], unsigned *dropped);
