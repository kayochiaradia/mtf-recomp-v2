// 64-bit call boundary for the optional XeSS-SR Vulkan API shipped with XeSS SDK 3.0.2.
// doc: docs/dev/reference/vk-backend.md#intel-xess
#pragma once
#include "vk_xess.h"

enum { XE_AA = 106, XE_QUALITY = 103, XE_BALANCED = 102, XE_PERFORMANCE = 101, XE_ULTRA_PERFORMANCE = 100,
       XE_AUTO_EXPOSURE = 256, XE_INVERTED = 2 };
typedef struct { uint16_t major, minor, patch, reserved; } XeVersion;
typedef struct {
    VkImageView view;
    VkImage image;
    VkImageSubresourceRange range;
    VkFormat format;
    VkExtent2D extent;
} XeImage;
typedef struct {
    XeImage color, motion, depth, exposure, mask, output;
    float jitter[2], scale;
    uint32_t reset;
    VkExtent2D render;
    VkOffset2D offsets[6];
} XeDispatch;
typedef struct {
    VkExtent2D output;
    uint32_t quality, flags, creation, visible;
    VkDeviceMemory buffers;
    uint64_t buffer_offset;
    VkDeviceMemory images;
    uint64_t image_offset;
    VkPipelineCache cache;
} XeInit;
_Static_assert(sizeof(XeInit) == 64 && sizeof(XeDispatch) == 360 && sizeof(XeImage) == 48, "XeSS-SR x64 ABI");

typedef struct {
    int (*instance)(uint32_t *, const char *const **, uint32_t *);
    int (*device)(VkInstance, VkPhysicalDevice, uint32_t *, const char *const **);
    int (*features)(VkInstance, VkPhysicalDevice, void **);
    int (*version)(XeVersion *);
    int (*create)(VkInstance, VkPhysicalDevice, VkDevice, void **);
    int (*size)(void *, const VkExtent2D *, uint32_t, VkExtent2D *, VkExtent2D *, VkExtent2D *);
    int (*init)(void *, const XeInit *);
    int (*execute)(void *, VkCommandBuffer, const XeDispatch *);
    int (*destroy)(void *);
} XeApi;

const XeApi *vk_xess_api(void);
int vk_xess_render_size(VkExtent2D output, VkExtent2D *render);
int vk_xess_error(const char *operation, int code);
unsigned vk_xess_quality(void);
void vk_xess_join_camera(void);
void vk_xess_test_api(const XeApi *api);
