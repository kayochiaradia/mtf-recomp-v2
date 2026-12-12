// The present thread's display grid. Pure clock arithmetic, shared by WSI and the simulated-clock test.
#include "vk_present_slot.h"
#include "nvn/nvn_pace.h"

// Reuse follow's 2 ms allowance (measured guest jitter -1.5..+1.1 ms plus wake time) and its 0.25 ms
// maximum advance (1.5% of a tick). Require a minimum p95 window's worth of spare time before advancing.
enum { HOLD = 16 };

// doc: docs/dev/reference/latency.md#which-wait-paces-a-frame
uint64_t vk_present_slot(VkPresentSlot *g, uint64_t session, uint64_t console_ns, int interval,
                         uint64_t call, uint64_t ready, uint64_t p95) {
    if (!session || !console_ns || interval <= 0) {
        *g = (VkPresentSlot){0};
        return console_ns;
    }
    uint64_t stride = (uint64_t)interval * NVN_PERIOD_NS;
    uint64_t target = call + p95 + NVN_FOLLOW_MARGIN_NS;
    // At cold start the completed picture supplies the first cost sample. Afterwards the margin may absorb
    // a late completion; chasing every blit inside that allowance would defeat the percentile.
    if (!p95) target = ready + NVN_FOLLOW_MARGIN_NS;
    // The console restarts a period overdue. A pause, scene cut or new swapchain must not inherit phase debt.
    if (session != g->session || call < g->call_ns || call - g->call_ns >= stride + NVN_PERIOD_NS) {
        if (target < ready) target = ready + NVN_FOLLOW_MARGIN_NS;
        *g = (VkPresentSlot){.session = session, .deadline_ns = target, .call_ns = call,
                             .slack_ns = (int64_t)(target - ready)};
        return target;
    }
    uint64_t slot = g->deadline_ns + stride;
    g->slack_ns = (int64_t)slot - (int64_t)ready;
    if (ready > slot) {
        // Leave the old picture up through the missed tick. Keep the first feasible grid point and advance
        // from there next time, even if another queued picture has already completed.
        if (target < ready + NVN_FOLLOW_MARGIN_NS) target = ready + NVN_FOLLOW_MARGIN_NS;
        // The ready estimate sets the later phase. If its first point would shorten the repeated
        // picture to less than a full extra tick, take the following point on that same grid.
        slot = target - slot < NVN_PERIOD_NS ? target + NVN_PERIOD_NS : target;
        g->misses++;
        g->early = 0;
    } else if (target > slot) {
        slot = target;
        g->early = 0;
    } else if (slot - target > NVN_FOLLOW_STEP_NS && slot - ready > NVN_FOLLOW_MARGIN_NS + NVN_FOLLOW_STEP_NS) {
        if (g->early < HOLD) g->early++;
        if (g->early == HOLD) slot -= NVN_FOLLOW_STEP_NS;
    } else {
        g->early = 0;
    }
    g->call_ns = call;
    return g->deadline_ns = slot;
}

// A delayed wake or a contended queue can consume a slot after the blit was ready. Carry a material slip
// forward so the next ready picture cannot follow it in a burst. Ordinary timer jitter stays inside the margin.
void vk_present_slot_issued(VkPresentSlot *g, uint64_t issued) {
    if (g->session && issued > g->deadline_ns + NVN_FOLLOW_MARGIN_NS) {
        if (g->slack_ns >= 0) g->misses++;
        g->slack_ns = (int64_t)g->deadline_ns - (int64_t)issued;
        g->deadline_ns = issued;
        g->early = 0;
    }
}
