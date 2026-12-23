// The helper thread that imports the game's CPU-accessible pools in the background (--vk-pools-lazy 2), and what
// vk_pool_lazy.c gives it and the self-tests. doc: docs/dev/reference/vk-memory.md#lazy-import
#pragma once
#include <stdint.h>

// ---- the queue and the thread (vk_pool_import.c). Its lock is taken alone: never with vk_pool.c's held.
// A pool waiting for the helper, by its import's start and its creation number (vk_pool.c's table moves its entries;
// these two find it again). Called after the pool is in the table; the thread is started at the first call.
void vk_pool_bg_add(const uint8_t *lo, uint64_t id);
// The run ends or the back end restarts: the helper finishes the import it is in, takes no other and is joined; the
// queue is emptied. Called without vk_pool.c's lock.
void vk_pool_bg_stop(void);
// Self-tests: 1 once the queue is empty and the helper is not importing; 0 after timeout_ns.
int vk_pool_bg_idle(uint64_t timeout_ns);
// 1 while a ticket waits or the helper is importing one (--vk-mirror-ahead holds its fills meanwhile,
// vk-memory.md#mirror-ahead). Called without vk_pool.c's lock; does not wait.
int vk_pool_bg_pending(void);

// ---- vk_pool_lazy.c
// The helper's work for one ticket: the pool imported if it still waits for the helper (not finalized, not imported
// at a first use meanwhile). Takes vk_pool.c's lock and lets it go around the driver's import.
void vk_pool_bg_import(const uint8_t *lo, uint64_t id);

// What the imports did since the back end's first pool, for the end of the run's lines and the self-tests; after the
// end, the last start's (until the next start's first pool).
typedef struct {
    uint64_t lazy, lazy_bytes;       // pools the CPU cannot access, not imported when made (vk-pools-lazy 1 and 2)
    uint64_t staged, staged_bytes;   // visible pools that may fill a mirror without a host import (mode 3)
    uint64_t promoted, promoted_bytes;   // of those, first addressed directly (e.g. for a GPU write)
    uint64_t prepared, prep_ns;      // CPU-cached GPU-uncached pools read by the helper before import
    uint64_t queued, queued_bytes;   // pools the CPU can access given to the helper when made (2)
    uint64_t helper, helper_bytes;   // imported by the helper
    uint64_t first, first_bytes;     // imported when a command first addressed them (either kind)
    uint64_t first_queued;           // of those, pools that were waiting for the helper
    uint64_t dropped;                // finalized while they waited for the helper: never imported
    uint64_t waits, wait_max_ns;     // a thread waited for an import in progress (a first use, a finalize)
    uint64_t waiting;                // pools still waiting for the helper, live
} VkPoolImports;
void vk_pool_imports(VkPoolImports *out);

// Self-tests (deterministic, no sleep): the helper stops after it claimed the pool with that serial, until a thread
// waits for that import (vk_pool_span, vk_pool_gone) or the hold is lifted (serial 0, or the back end's end).
void vk_pool_test_hold(uint64_t serial);
int vk_pool_test_held(uint64_t timeout_ns);   // 1 once the helper is stopped there; 0 after timeout_ns
