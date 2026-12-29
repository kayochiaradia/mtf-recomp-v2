// How long a present waits for the display, and how long a refused window is tried again.
// doc: docs/dev/reference/vk-present.md#a-display-that-keeps-the-images
//
// The acquire rule is adapted from mkw-recomp's gfx_acquire.c (MIT, Copyright (c) 2026 Adrià, 417543e1);
// THIRD_PARTY_NOTICES.md. There a laptop's display gave one image back every 500 ms and the game ran at 0.08x: the
// replay waits for the present and the game for the replay.
#include "vk_wsi_rule.h"

#define WAIT_NS 100000000ull      // six frames at 60
#define REMAKE_NS 3000000000ull   // no image at all for so long: the swapchain went bad
#define PATIENCE_NS 5000000000ull // a monitor can take two seconds to change its mode
#define SURFACE_NS 1000000000ull  // refusals for so long: the surface itself may be the fault
#define APART_NS 2000000000ull    // refusals this far apart are two events

uint64_t vk_acquire_wait(const VkAcquireRule *a) { return a->late ? 0 : WAIT_NS; }

int vk_acquire_done(VkAcquireRule *a, VkResult r, uint64_t t0, uint64_t t1) {
    int said = 0;
    if (!a->late && t1 - t0 >= WAIT_NS) a->late = 1, a->skipped = 0, a->began = t0, said |= VK_ACQUIRE_LATE;
    if (r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR) {
        // two images close together: a display that gives one every 500 ms is still late
        if (a->late && t1 - t0 < WAIT_NS && t1 - a->last < WAIT_NS) a->late = 0, said |= VK_ACQUIRE_BACK;
        a->last = t1, a->since = 0, a->remade = 0;
        return said;
    }
    a->skipped++;
    if (!a->since) a->since = t0;
    if (!a->remade && t1 - a->since >= REMAKE_NS) a->remade = 1, said |= VK_ACQUIRE_REMAKE;
    return said;
}

VkRefused vk_refused(VkRefusal *f, VkResult r, uint64_t now) {
    if (!f->since || now - f->last > APART_NS) *f = (VkRefusal){.since = now};
    f->last = now;
    if (r == VK_ERROR_DEVICE_LOST || now - f->since > PATIENCE_NS) return VK_REFUSED_END;
    if (r == VK_ERROR_SURFACE_LOST_KHR) return VK_REFUSED_SURFACE;
    if (f->renewed || now - f->since < SURFACE_NS) return VK_REFUSED_AGAIN;
    f->renewed = 1;
    return VK_REFUSED_SURFACE;
}
