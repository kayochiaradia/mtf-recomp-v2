// NGX feature 18, the neural rendering model: its creation and evaluation parameters. The number and the DLSSNR names
// are not in NVIDIA's public headers. doc: docs/dev/reference/neural-rendering.md#the-ngx-side
#include <stdio.h>

#include "vk_neural.h"

enum { FEATURE = 18, MULTIPLE = 8 };

static uint32_t side(uint32_t display, int percent) {
    uint32_t v = (uint32_t)(((uint64_t)display * (unsigned)percent + 99) / 100);
    return (v + MULTIPLE - 1) / MULTIPLE * MULTIPLE;
}

VkExtent2D vk_neural_size(VkExtent2D d, int percent) {
    return (VkExtent2D){side(d.width, percent), side(d.height, percent)};
}

// The parameter block is one of the driver's capability blocks: it carries what NGX knows of the feature's file.
NgxResult vk_neural_ngx_make(const NgxApi *api, VkCommandBuffer cb, const NeuralMake *make, NgxParams **params,
                             NgxHandle **feature) {
    NgxResult result = api->capabilities(params);
    if (result != NGX_SUCCESS || !*params) return result;
    NgxParams *p = *params;
    ngx_uint(p, "DLSSNR.Enabled", 1);
    ngx_uint(p, "DLSSNR.Width", make->size.width);
    ngx_uint(p, "DLSSNR.Height", make->size.height);
    ngx_uint(p, "CreationNodeMask", 1);
    ngx_uint(p, "VisibilityNodeMask", 1);
    ngx_uint(p, "DLSSNR.Hint.Render.Preset", 0);
    ngx_uint(p, "DLSSNR.Style", (unsigned)make->style);
    ngx_uint(p, "DLSSNR.UseAutoMask", (unsigned)make->mask);
    ngx_uint(p, "DLSSNR.UICorrection", 0);   // the HUD is drawn after it
    ngx_float(p, "DLSSNR.Intensity", (float)make->intensity / 100);
    ngx_float(p, "DLSSNR.LocalStructureStrength", (float)make->structure / 100);
    ngx_float(p, "DLSSNR.LocalToneStrength", (float)make->tone / 100);
    ngx_float(p, "DLSSNR.SkinStructureStrength", (float)make->skin / 100);
    return api->create(cb, FEATURE, p, feature);
}

NgxResult vk_neural_ngx_run(const NgxApi *api, VkCommandBuffer cb, NgxParams *p, const NgxHandle *feature,
                            NgxImage images[NEURAL_IMAGES], int reset) {
    // NGX keeps the key's text only for the call.
    static const char *const names[NEURAL_IMAGES] = {"Color", "Depth", "MVec", "Output"};
    static const char *const axes[] = {"BaseX", "BaseY", "Width", "Height"};
    char key[48];
    for (unsigned i = 0; i < NEURAL_IMAGES; i++) {
        snprintf(key, sizeof key, "DLSSNR.%s", names[i]);
        ngx_pointer(p, key, &images[i]);
        const unsigned rect[] = {0, 0, images[i].width, images[i].height};
        for (unsigned a = 0; a < 4; a++) {
            snprintf(key, sizeof key, "DLSSNR.%sSubrect%s", names[i], axes[a]);
            ngx_uint(p, key, rect[a]);
        }
    }
    ngx_uint(p, "DLSSNR.DepthInverted", 0);   // our pass turns a reversed depth round
    ngx_uint(p, "DLSSNR.Reset", reset != 0);
    ngx_float(p, "DLSSNR.MVecScaleX", 1);
    ngx_float(p, "DLSSNR.MVecScaleY", 1);
    return api->evaluate(cb, feature, p, NULL);
}
