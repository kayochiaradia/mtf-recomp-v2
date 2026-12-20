// Session data available to the per-camera implementation after worker publication.
#pragma once
#include "vk_dlss.h"
const NgxApi *vk_dlss_api(void);
void vk_dlss_lock(void);
void vk_dlss_unlock(void);
void vk_dlss_prepare_camera(VkExtent2D render, VkExtent2D output);
void vk_dlss_drop_camera(void);
int vk_dlss_mode(void);
unsigned vk_dlss_preset(void);
int vk_dlss_render_size(VkExtent2D output, VkExtent2D *render);
void vk_dlss_error(const char *operation, NgxResult result);
