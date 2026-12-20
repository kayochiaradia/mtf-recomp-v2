// 64-bit C call boundary checked against the Vulkan descriptors of FSR SDK 2.4.0.
// doc: docs/dev/reference/vk-backend.md#fidelityfx-vulkan
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include "backend/gfx_upscale.h"
#include "vk_load.h"

enum {
    FFX_VERSIONS = 4, FFX_OVERRIDE = 5, FFX_PROVIDER = 6,
    FFX_UPSCALE = 0x10000, FFX_DISPATCH = 0x10001, FFX_SIZE = 0x10003,
    FFX_API_VERSION = 0x1000b, FFX_BACKEND = 0x1000003, FFX_SDK = (4 << 22) | (1 << 12) | 2,
    FFX_HDR = 1, FFX_INVERTED = 8, FFX_INFINITE = 16, FFX_AUTO_EXPOSURE = 32, FFX_NONLINEAR = 256,
    FFX_SRGB = 2, FFX_UAV = 2, FFX_COMPUTE_READ = 4, FFX_TEXTURE2D = 2, FFX_STORAGE = 2, FFX_DEPTH = 4,
    FFX_RGBA32F = 3, FFX_RGBA16F = 4, FFX_RG32F = 6, FFX_RGBA8 = 10, FFX_RG16F = 18, FFX_R8 = 25, FFX_R32F = 28
};
typedef struct FfxHeader { uint64_t type; struct FfxHeader *next; } FfxHeader;
typedef struct { VkDevice device; VkPhysicalDevice physical; PFN_vkGetDeviceProcAddr get_proc; } FfxDevice;
typedef struct { FfxHeader h; FfxDevice device; } FfxBackend;
typedef struct { FfxHeader h; uint64_t effect; FfxDevice *device; uint64_t *count, *ids; const char **names; } FfxVersions;
typedef struct { FfxHeader h; uint64_t id; } FfxOverride;
typedef struct { FfxHeader h; uint64_t id; const char *name; } FfxProvider;
typedef struct { FfxHeader h; uint32_t version; } FfxVersion;
typedef struct { FfxHeader h; uint32_t width, height, mode, *render_width, *render_height; } FfxSize;
typedef struct {
    FfxHeader h;
    uint32_t flags;
    VkExtent2D render, output;
    void (*message)(uint32_t, const wchar_t *);
} FfxCreate;
typedef struct {
    void *image;
    uint32_t type, format, width, height, depth, mips, flags, usage, state;
} FfxResource;
typedef struct {
    FfxHeader h;
    VkCommandBuffer cb;
    FfxResource color, depth, motion, exposure, reactive, transparency, output;
    float jitter[2], motion_scale[2];
    VkExtent2D render_size, output_size;
    bool sharpen;
    float sharpness, delta_ms, pre_exposure;
    bool reset;
    float near_plane, far_plane, vertical_fov, meters;
    uint32_t flags;
} FfxDispatch;

_Static_assert(sizeof(FfxCreate) == 48 && sizeof(FfxResource) == 48 && sizeof(FfxDispatch) == 432,
               "FSR SDK 2.4 x64 ABI");
typedef struct {
    uint32_t (*create)(void **, FfxHeader *, const void *);
    uint32_t (*destroy)(void **, const void *);
    uint32_t (*query)(void **, FfxHeader *);
    uint32_t (*dispatch)(void **, FfxHeader *);
    void *loader, *upscaler;
} FfxLibrary;
// A refusal's reason is returned and its class (not installed, the files, the system) written to *why (gfx_upscale.h).
typedef const char *(*FfxLoader)(FfxLibrary *, const char *directory, GfxUpscaleWhy *why);
const char *vk_ffx_open(FfxLibrary *library, const char *directory, GfxUpscaleWhy *why);
