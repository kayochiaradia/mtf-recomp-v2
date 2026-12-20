// Optional XeSS Super Resolution. Instance and device requirements precede the asynchronous support probe.
// doc: docs/dev/reference/vk-backend.md#intel-xess
#pragma once
#include "backend/gfx_upscale.h"
#include "vk_view.h"

int vk_xess_prepare(void);
int vk_xess_instance(const char **extensions, uint32_t *n, uint32_t limit);
int vk_xess_device(const char **extensions, uint32_t *n, uint32_t limit, void **features);
int vk_xess_refuse(GfxUpscaleWhy why, const char *reason);
void vk_xess_start(void);
void vk_xess_join(void);
void vk_xess_stop(void);
int vk_xess_ready(void);
const char *vk_xess_status(void);
void vk_xess_upscale_status(GfxUpscaleStatus *out);
int vk_xess_mode_size(const char *quality, VkExtent2D output, VkExtent2D *render);
void vk_xess_collect(uint64_t completed);
extern const ViewProvider vk_view_xess;
