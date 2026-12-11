// Session data available to the per-camera implementation after worker publication.
#pragma once
#include "vk_dlss.h"
const NgxApi *vk_dlss_api(void);
int vk_dlss_mode(void);
unsigned vk_dlss_preset(void);
int vk_dlss_render_size(VkExtent2D output, VkExtent2D *render);
void vk_dlss_error(const char *operation, NgxResult result);
