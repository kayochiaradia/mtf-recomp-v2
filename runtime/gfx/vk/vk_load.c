// Loads the Vulkan entry points from the system's loader at run time, so the executable starts (and runs the null
// back end and the self-tests) on a PC without Vulkan. doc: docs/dev/reference/vk-backend.md#loading-vulkan
#include <stdio.h>

#include "vk_load.h"
#include "platform/platform.h"

#define G(f) PFN_##f f;
#define I(f) PFN_##f f;
#define D(f) PFN_##f f;
#define EI(f) PFN_##f f;
#define ED(f) PFN_##f f;
#include "vk_fns.inc"
#undef G
#undef I
#undef D
#undef EI
#undef ED
PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr;

static void *g_lib;

int vk_load_global(char *why, unsigned cap) {
    if (vkGetInstanceProcAddr) return 1;
#if defined(_WIN32)
    static const char *const names[] = {"vulkan-1.dll", NULL};
#else
    static const char *const names[] = {"libvulkan.so.1", "libvulkan.so", NULL};
#endif
    for (int i = 0; names[i] && !g_lib; i++) g_lib = plat_lib_open_system(names[i]);
    if (!g_lib) {
        snprintf(why, cap, "no Vulkan loader on this PC (%s): install the GPU's driver", names[0]);
        return 0;
    }
    vkGetInstanceProcAddr = (PFN_vkGetInstanceProcAddr)plat_lib_sym(g_lib, "vkGetInstanceProcAddr");
    if (!vkGetInstanceProcAddr) {
        snprintf(why, cap, "%s has no vkGetInstanceProcAddr", names[0]);
        return 0;
    }
#define G(f)                                                                                                           \
    if (!(f = (PFN_##f)vkGetInstanceProcAddr(NULL, #f))) {                                                             \
        snprintf(why, cap, "the Vulkan loader has no %s (Vulkan 1.1 or newer is needed)", #f);                         \
        return 0;                                                                                                      \
    }
#define I(f)
#define D(f)
#define EI(f)
#define ED(f)
#include "vk_fns.inc"
#undef G
#undef I
#undef D
#undef EI
#undef ED
    return 1;
}

int vk_load_instance(VkInstance inst, char *why, unsigned cap) {
#define G(f)
#define I(f)                                                                                                           \
    if (!(f = (PFN_##f)vkGetInstanceProcAddr(inst, #f))) {                                                             \
        snprintf(why, cap, "the Vulkan instance has no %s", #f);                                                       \
        return 0;                                                                                                      \
    }
#define D(f)
#define EI(f) f = (PFN_##f)vkGetInstanceProcAddr(inst, #f);
#define ED(f)
#include "vk_fns.inc"
#undef G
#undef I
#undef D
#undef EI
#undef ED
    return 1;
}

int vk_load_device(VkDevice dev, char *why, unsigned cap) {
#define G(f)
#define I(f)
#define D(f)                                                                                                           \
    if (!(f = (PFN_##f)vkGetDeviceProcAddr(dev, #f))) {                                                                \
        snprintf(why, cap, "the Vulkan device has no %s (Vulkan 1.3 is needed)", #f);                                  \
        return 0;                                                                                                      \
    }
#define EI(f)
#define ED(f) f = (PFN_##f)vkGetDeviceProcAddr(dev, #f);
#include "vk_fns.inc"
#undef G
#undef I
#undef D
#undef EI
#undef ED
    return 1;
}

const char *vk_result_name(VkResult r) {
    switch (r) {
    case VK_SUCCESS: return "VK_SUCCESS";
    case VK_NOT_READY: return "VK_NOT_READY";
    case VK_TIMEOUT: return "VK_TIMEOUT";
    case VK_SUBOPTIMAL_KHR: return "VK_SUBOPTIMAL_KHR";
    case VK_ERROR_OUT_OF_HOST_MEMORY: return "VK_ERROR_OUT_OF_HOST_MEMORY";
    case VK_ERROR_OUT_OF_DEVICE_MEMORY: return "VK_ERROR_OUT_OF_DEVICE_MEMORY";
    case VK_ERROR_INITIALIZATION_FAILED: return "VK_ERROR_INITIALIZATION_FAILED";
    case VK_ERROR_DEVICE_LOST: return "VK_ERROR_DEVICE_LOST";
    case VK_ERROR_MEMORY_MAP_FAILED: return "VK_ERROR_MEMORY_MAP_FAILED";
    case VK_ERROR_LAYER_NOT_PRESENT: return "VK_ERROR_LAYER_NOT_PRESENT";
    case VK_ERROR_EXTENSION_NOT_PRESENT: return "VK_ERROR_EXTENSION_NOT_PRESENT";
    case VK_ERROR_FEATURE_NOT_PRESENT: return "VK_ERROR_FEATURE_NOT_PRESENT";
    case VK_ERROR_INCOMPATIBLE_DRIVER: return "VK_ERROR_INCOMPATIBLE_DRIVER";
    case VK_ERROR_TOO_MANY_OBJECTS: return "VK_ERROR_TOO_MANY_OBJECTS";
    case VK_ERROR_FORMAT_NOT_SUPPORTED: return "VK_ERROR_FORMAT_NOT_SUPPORTED";
    case VK_ERROR_SURFACE_LOST_KHR: return "VK_ERROR_SURFACE_LOST_KHR";
    case VK_ERROR_OUT_OF_DATE_KHR: return "VK_ERROR_OUT_OF_DATE_KHR";
    case VK_ERROR_INVALID_EXTERNAL_HANDLE: return "VK_ERROR_INVALID_EXTERNAL_HANDLE";
    default: return "VkResult (other)";
    }
}
