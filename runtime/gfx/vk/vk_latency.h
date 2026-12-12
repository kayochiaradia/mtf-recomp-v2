// Vulkan-only wiring of the driver latency providers at the device, swapchain and queue boundaries.
// doc: docs/dev/reference/latency.md#marker-placement
#pragma once
#include "vk_int.h"
#include "base/latency.h"

extern const LatencyProvider vk_reflex, vk_anti_lag;
int vk_reflex_surface(VkSurfaceKHR surface, VkPresentModeKHR mode);   // the surface offers low latency in this mode
int vk_reflex_attach(VkSwapchainKHR swap);
void vk_reflex_stop(void);
void vk_latency_reset(void);
// Submit one recorder batch; tagged with the picture's id only while a Reflex session owns the picture.
void vk_latency_submit(VkQueue queue, FrameLink link, VkSubmitInfo2 *sub, VkFence fence);
// A picture is announced once: its id must rise on the swapchain (a repeated flip of the same picture is not).
int vk_latency_fresh(FrameLink link, uint64_t last);
// Present with the picture's id in VkPresentIdKHR and the PRESENT markers around it, in a session only.
VkResult vk_latency_present(FrameLink link, VkPresentInfoKHR *info);
