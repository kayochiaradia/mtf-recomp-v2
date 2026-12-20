// One optional NGX session per Vulkan back end. The replay thread owns the ready session.
#pragma once
#include "vk_ngx.h"

typedef struct {
    const char **instance, **device;
    unsigned instances, devices;
} DlssExtensions;
const DlssExtensions *vk_dlss_prepare(int eligible, NgxLoader loader, const char *path);
void vk_dlss_refuse(const char *reason);                         // class GFX_UPSCALE_WHY_OTHER
void vk_dlss_refuse_as(GfxUpscaleWhy why, const char *reason);   // reason to the log, why to the menu
void vk_dlss_start(void);
void vk_dlss_output_hint(VkExtent2D output);   // first valid menu extent of the selected engine
void vk_dlss_join(void);
const char *vk_dlss_status(void);
int vk_dlss_ready(void);
// The render size for an upscale-quality value (native, quality, ...); any thread. 0 before READY or when NGX has none.
int vk_dlss_mode_size(const char *quality, VkExtent2D output, VkExtent2D *render);
// The probe's answer for the settings menu (gfx_upscale.h): state, a refusal's class, the model asked for; any thread.
void vk_dlss_upscale_status(GfxUpscaleStatus *out);
void vk_dlss_stop(void);
void vk_dlss_collect(uint64_t completed);
extern const ViewProvider vk_view_dlss;
