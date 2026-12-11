// One FidelityFX device session. The worker publishes the probe result to the replay thread.
#pragma once
#include "vk_ffx.h"
#include "vk_view.h"

void vk_fsr_device_error(VkResult result);
void vk_fsr_start(void);
void vk_fsr_probe(FfxLoader loader, int storage_supported);
void vk_fsr_join(void);
void vk_fsr_stop(void);
int vk_fsr_ready(void);
const char *vk_fsr_status(void);
void vk_fsr_collect(uint64_t completed);
extern const ViewProvider vk_view_fsr;
