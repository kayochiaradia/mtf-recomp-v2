// The Vulkan API as the back end sees it: the Khronos headers without prototypes, and one function pointer per entry
// point of vk_fns.inc with the entry point's own name, filled by vk_load.c from the system's loader.
// doc: docs/dev/reference/vk-backend.md#loading-vulkan
#pragma once
#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan.h>

#define G(f) extern PFN_##f f;
#define I(f) extern PFN_##f f;
#define D(f) extern PFN_##f f;
#define EI(f) extern PFN_##f f;
#define ED(f) extern PFN_##f f;
#include "vk_fns.inc"
#undef G
#undef I
#undef D
#undef EI
#undef ED
extern PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr;

// Opens the loader (vulkan-1.dll / libvulkan.so.1) and the global entry points. 0 with why filled when there is none.
int vk_load_global(char *why, unsigned cap);
// The instance's and the device's entry points; 0 with why naming the first missing required one.
int vk_load_instance(VkInstance inst, char *why, unsigned cap);
int vk_load_device(VkDevice dev, char *why, unsigned cap);
const char *vk_result_name(VkResult r);
