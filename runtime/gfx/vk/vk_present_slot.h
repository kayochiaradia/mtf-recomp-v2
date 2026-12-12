// Host deadlines for provider pictures. Only the present thread owns the session clock.
#pragma once
#include <stdint.h>

typedef struct {
    uint64_t session, call_ns, deadline_ns, misses;
    int64_t slack_ns;   // nominal slot minus actual readiness, before correcting a miss
    unsigned early;
} VkPresentSlot;

// Session zero passes through the console deadline (including replay zero) in its original clock domain.
// Otherwise all times are host monotonic ns. ready includes the work needed to issue this flip.
uint64_t vk_present_slot(VkPresentSlot *grid, uint64_t session, uint64_t console_ns, int interval,
                         uint64_t call, uint64_t ready, uint64_t p95);
void vk_present_slot_issued(VkPresentSlot *grid, uint64_t issued);
