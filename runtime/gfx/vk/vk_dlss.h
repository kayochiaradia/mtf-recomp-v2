// One optional NGX session per Vulkan back end. The replay thread owns the ready session.
#pragma once
#include "vk_ngx.h"

typedef struct {
    const char **instance, **device;
    unsigned instances, devices;
} DlssExtensions;
const DlssExtensions *vk_dlss_prepare(int eligible, NgxLoader loader, const char *path);
void vk_dlss_refuse(const char *reason);
void vk_dlss_start(void);
void vk_dlss_join(void);
const char *vk_dlss_status(void);
int vk_dlss_ready(void);
int vk_dlss_mode_size(const char *mode, VkExtent2D output, VkExtent2D *render);
void vk_dlss_stop(void);
void vk_dlss_collect(uint64_t completed);
extern const ViewProvider vk_view_dlss;
