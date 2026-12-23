// Shared by the device probe and the per-camera upscaling context.
#pragma once
#include "vk_fsr.h"

typedef struct {
    void *handle;
    FfxCreate create;
    FfxBackend backend;
    FfxVersion version;
    FfxOverride override;
} FsrContext;

enum { FSR_ERROR_SIZE = 160 };
int vk_fsr_create(FsrContext *ctx, unsigned flags, VkExtent2D render, VkExtent2D output, char error[FSR_ERROR_SIZE]);
int vk_fsr_refuse(const char *why);                          // class GFX_UPSCALE_WHY_OTHER
int vk_fsr_refuse_as(GfxUpscaleWhy why, const char *text);   // text to the log, why to the menu
void vk_fsr_join_camera(void);
void vk_fsr_destroy(FsrContext *ctx);
int vk_fsr_dispatch(FsrContext *ctx, FfxDispatch *dispatch);
int vk_fsr_render_size(VkExtent2D output, VkExtent2D *render);
float vk_fsr_sharpness(void);
VkFormat vk_fsr_output_format(void);
int vk_ffx_storage_supported(void);
// The format FSR 3.1.6 gets for a storage image of format f: 32-bit float components for the 8- and 16-bit ones it
// binds as storage, f itself otherwise (vk_ffx_storage.c; self-tested, gfx-vk-fsr-storage-format).
VkFormat vk_ffx_storage_wide(VkFormat f);
PFN_vkVoidFunction VKAPI_CALL vk_ffx_storage_proc(VkDevice dev, const char *name);
