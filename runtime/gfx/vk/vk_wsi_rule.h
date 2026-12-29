// What the present thread does when the display gives no image or the driver refuses the window. Pure: no Vulkan call.
// doc: docs/dev/reference/vk-present.md#a-display-that-keeps-the-images
#pragma once
#include <stdint.h>
#include <vulkan/vulkan_core.h>

typedef struct {
    int late;          // the display kept the images: acquires do not wait
    int remade;        // the swapchain was made again since the last image
    unsigned skipped;  // pictures left out since it became late
    uint64_t last;     // when an image last came
    uint64_t since;    // when the acquires without an image began (0: the last one had it)
    uint64_t began;    // when it became late
} VkAcquireRule;

enum { VK_ACQUIRE_LATE = 1, VK_ACQUIRE_BACK = 2, VK_ACQUIRE_REMAKE = 4 };

uint64_t vk_acquire_wait(const VkAcquireRule *a);   // the next acquire's timeout (ns)
// Its result (an image, or none in time), begun at t0 and ended at t1: what changed, VK_ACQUIRE_* bits.
int vk_acquire_done(VkAcquireRule *a, VkResult r, uint64_t t0, uint64_t t1);

typedef struct {
    uint64_t since, last;   // the first refusal with no picture shown after it, and the newest
    int renewed;            // the surface was made again since
} VkRefusal;

typedef enum { VK_REFUSED_AGAIN, VK_REFUSED_SURFACE, VK_REFUSED_END } VkRefused;

// An error of the window's calls: try again at the next picture, with a new surface too, or end the run.
VkRefused vk_refused(VkRefusal *f, VkResult r, uint64_t now);
