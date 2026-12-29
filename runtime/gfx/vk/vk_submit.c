// A queue submission the driver refuses for want of memory is made again instead of ending the game.
// doc: docs/dev/reference/vk-backend.md#a-submission-refused-for-memory
//
// Adapted from mkw-recomp's vk_submit_retry.c (MIT, Copyright (c) 2026 Adrià, c4e7219f); THIRD_PARTY_NOTICES.md. Seen
// there on AMD cards of 6 to 8 GB and an integrated GPU. Vulkan leaves the command buffers, semaphores and fence of
// such a submission as they were, and the work already on the GPU gives memory back as it ends.
#include "base/log.h"
#include "vk_int.h"

#define STEP_NS 20000000ull
#define TRIES 250   // 5 s

VkResult vk_submit(VkQueue queue, const VkSubmitInfo2 *sub, VkFence fence) {
    for (int tries = 0;; tries++) {
        VkResult r = vkQueueSubmit2(queue, 1, sub, fence);
        int short_of = r == VK_ERROR_OUT_OF_DEVICE_MEMORY || r == VK_ERROR_OUT_OF_HOST_MEMORY;
        if (!short_of || tries == TRIES) {
            if (tries) rt_log("vk: the driver had no memory for a submission for %d ms, then %s", tries * 20,
                              r == VK_SUCCESS ? "took it" : vk_result_name(r));
            return r;
        }
        plat_sleep_ns(STEP_NS);
    }
}
