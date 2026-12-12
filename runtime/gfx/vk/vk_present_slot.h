// Host deadlines for provider pictures. Only the present thread owns the session clock.
#pragma once
#include <stdint.h>

typedef struct {
    uint64_t session, call_ns, nominal_ns, deadline_ns, last_slot_ns, misses;
    int64_t slack_ns;   // nominal slot minus actual readiness, before correcting a miss
    unsigned early;
} VkPresentSlot;

// Session zero passes through the console deadline (including replay zero) in its original clock domain.
// Otherwise all times are host monotonic ns. Zero means the picture has no in-budget slot after the last issue.
uint64_t vk_present_slot(VkPresentSlot *grid, uint64_t session, uint64_t console_ns, int interval,
                         uint64_t call, uint64_t ready, uint64_t estimate);
uint64_t vk_present_slot_take(VkPresentSlot *grid, int interval, uint64_t call, uint64_t ready, uint64_t estimate);
void vk_present_slot_issued(VkPresentSlot *grid, uint64_t issued);

// An unordered snapshot of submitted frame images. Session zero is an ordering barrier.
typedef struct { uint64_t seq, session; } VkSlotCandidate;
uint64_t vk_present_slot_latest(const VkSlotCandidate *images, unsigned count, uint64_t seq,
                                uint64_t session, uint64_t completed, uint64_t *dropped);

typedef struct {
    uint64_t samples[64], p80, p95;
    uint32_t count;
} VkPresentCosts;
void vk_present_cost_sample(VkPresentCosts *history, uint64_t cost);
