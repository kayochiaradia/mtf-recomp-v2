// FSR 3.1.6's Vulkan storage bindings require 32-bit floating-point components. Supply matching allocations
// through the device interface in its context. The application, NGX and other FSR versions use the ordinary loader.
// doc: docs/dev/reference/vk-backend.md#fidelityfx-vulkan
#include <stdlib.h>
#include <string.h>
#include "platform/platform.h"
#include "vk_fsr_internal.h"

typedef struct Image {
    struct Image *next;
    VkImage image;
    VkFormat format;
} Image;
static Image *owned;
static PlatMutex lock = PLAT_MUTEX_INIT;
static unsigned made;

// doc: docs/dev/reference/vk-backend.md#fidelityfx-vulkan
VkFormat vk_ffx_storage_wide(VkFormat f) {
    switch (f) {
    case VK_FORMAT_R8_UNORM:
    case VK_FORMAT_R16_SFLOAT: return VK_FORMAT_R32_SFLOAT;
    case VK_FORMAT_R16G16_SFLOAT: return VK_FORMAT_R32G32_SFLOAT;
    case VK_FORMAT_R8G8B8A8_UNORM:
    case VK_FORMAT_R16G16B16A16_SFLOAT: return VK_FORMAT_R32G32B32A32_SFLOAT;
    default: return f;
    }
}

static VkResult VKAPI_CALL storage_create(VkDevice dev, const VkImageCreateInfo *info,
                                           const VkAllocationCallbacks *allocator, VkImage *out) {
    VkImageCreateInfo desc = *info;
    if (desc.usage & VK_IMAGE_USAGE_STORAGE_BIT) desc.format = vk_ffx_storage_wide(desc.format);
    if (desc.format == info->format) return vkCreateImage(dev, info, allocator, out);
    Image *entry = malloc(sizeof *entry);
    if (!entry) return VK_ERROR_OUT_OF_HOST_MEMORY;
    VkResult result = vkCreateImage(dev, &desc, allocator, out);
    if (result == VK_SUCCESS) {
        plat_mutex_lock(&lock);
        *entry = (Image){owned, *out, desc.format};
        owned = entry;
        if (!made++) rt_log("fsr: using FP32 storage for 3.1.6 Vulkan compute images");
        plat_mutex_unlock(&lock);
    } else free(entry);
    return result;
}

static VkResult VKAPI_CALL storage_view(VkDevice dev, const VkImageViewCreateInfo *info,
                                         const VkAllocationCallbacks *allocator, VkImageView *out) {
    VkImageViewCreateInfo desc = *info;
    plat_mutex_lock(&lock);
    for (const Image *p = owned; p; p = p->next)
        if (p->image == info->image) { desc.format = p->format; break; }
    plat_mutex_unlock(&lock);
    return vkCreateImageView(dev, &desc, allocator, out);
}

static void VKAPI_CALL storage_destroy(VkDevice dev, VkImage image, const VkAllocationCallbacks *allocator) {
    plat_mutex_lock(&lock);
    for (Image **p = &owned; *p; p = &(*p)->next)
        if ((*p)->image == image) {
            Image *entry = *p;
            *p = entry->next;
            free(entry);
            break;
        }
    plat_mutex_unlock(&lock);
    vkDestroyImage(dev, image, allocator);
}

PFN_vkVoidFunction VKAPI_CALL vk_ffx_storage_proc(VkDevice dev, const char *name) {
    if (!strcmp(name, "vkCreateImage")) return (PFN_vkVoidFunction)storage_create;
    if (!strcmp(name, "vkCreateImageView")) return (PFN_vkVoidFunction)storage_view;
    if (!strcmp(name, "vkDestroyImage")) return (PFN_vkVoidFunction)storage_destroy;
    return vkGetDeviceProcAddr(dev, name);
}

int vk_ffx_storage_supported(void) {
    VkFormat formats[] = {VK_FORMAT_R32_SFLOAT, VK_FORMAT_R32G32_SFLOAT, VK_FORMAT_R32G32B32A32_SFLOAT};
    VkFormatFeatureFlags needed = VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
                                  VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
    for (size_t i = 0; i < sizeof formats / sizeof *formats; i++) {
        VkFormatProperties p;
        vkGetPhysicalDeviceFormatProperties(g_vk.pd, formats[i], &p);
        if ((p.optimalTilingFeatures & needed) != needed) return 0;
    }
    return 1;
}
