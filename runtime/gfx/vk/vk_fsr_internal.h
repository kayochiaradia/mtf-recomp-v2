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

int vk_fsr_create(FsrContext *ctx, unsigned flags, VkExtent2D render, VkExtent2D output);
void vk_fsr_destroy(FsrContext *ctx);
int vk_fsr_dispatch(FsrContext *ctx, FfxDispatch *dispatch);
int vk_fsr_render_size(VkExtent2D output, VkExtent2D *render);
float vk_fsr_sharpness(void);
