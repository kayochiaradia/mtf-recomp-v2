// What keeps recorded jobs from being let go before the GPU ran them.
// doc: docs/dev/reference/vk-backend.md#held-jobs
#pragma once
#include "vk_int.h"

extern uint32_t g_hold_cmd;   // the NVN command being replayed (replay thread)

typedef enum {
    WHY_NONE,
    WHY_GPU_WROTE,    // a read of bytes the GPU writes there
    WHY_LARGE,        // a read beside such bytes, too large to copy
    WHY_NO_MIRROR,    // a read of a pool that has no mirror
    WHY_SOURCE,       // the source of a copy command
    WHY_WIDE,         // a write that reaches past one page, or none of known size
    WHY_NEW,          // a small write in a page that has not been steady for long enough
    WHY_LATE,         // the first result in a page not written for a while
    WHY_FULL,         // a small write with no slot or no range left
    WHY_FILL,         // the first copy of a large pool into its mirror
    WHY_N
} VkHoldWhy;

typedef struct { const uint8_t *pool; uint64_t pool_size, off, n; uint32_t flags; } VkHoldAt;

// Replay thread, g_pool_lock may be held.
void vk_hold_note(VkHoldWhy why, const VkHoldAt *at);
void vk_hold_job(void);       // the job is recorded
void vk_hold_start(void);
void vk_hold_log(void);                   // the threads are joined
