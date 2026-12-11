// The upscaling engines as the settings menu sees them (gfx_upscale.h): each engine's own probe result and version,
// whether it draws, its own render-size query, and the capabilities dlss and fsr by which the Graphics tab's Upscaler
// row offers its values. Nothing here tests a vendor: each engine's probe decides. Any thread; nothing waits for a
// probe.
// doc: docs/dev/reference/vk-backend.md#the-upscaler-row
#include <string.h>

#include "base/cfg_hooks.h"
#include "platform/platform.h"
#include "vk_backend.h"
#include "vk_dlss.h"
#include "vk_fsr.h"
#include "vk_int.h"
#include "vk_view_pass.h"

static void status(GfxUpscaler e, GfxUpscaleStatus *out) {
    if (e == GFX_UPSCALER_DLSS) vk_dlss_upscale_status(out);
    else vk_fsr_upscale_status(out);
    out->drawing = out->state == GFX_UPSCALE_READY && vk_view_drawn(e == GFX_UPSCALER_DLSS ? "dlss" : "fsr");
}

// A size the menu asks for again each frame it draws the row: the engine's answer kept for its session (until its stop
// calls vk_upscale_forget), so its query and a refusal's line in the log happen once per quality and output.
typedef struct {
    char quality[24];
    uint32_t out_w, out_h, w, h;
    int ok;
} Asked;
static Asked g_asked[GFX_UPSCALER_COUNT][8];
static PlatMutex g_lock = PLAT_MUTEX_INIT;

static int render_size(GfxUpscaler e, const char *quality, uint32_t out_w, uint32_t out_h, uint32_t *w, uint32_t *h) {
    if ((unsigned)e >= GFX_UPSCALER_COUNT || strlen(quality) >= sizeof g_asked[0][0].quality) return 0;
    GfxUpscaleStatus st;
    status(e, &st);
    if (st.state != GFX_UPSCALE_READY) return 0;
    plat_mutex_lock(&g_lock);
    Asked *slot = NULL, *free_slot = &g_asked[e][0];
    for (int i = 0; i < 8 && !slot; i++) {
        Asked *a = &g_asked[e][i];
        if (a->out_w == out_w && a->out_h == out_h && !strcmp(a->quality, quality)) slot = a;
        else if (!a->quality[0]) free_slot = a;
    }
    int ok;
    if (slot) {
        ok = slot->ok, *w = slot->w, *h = slot->h;
    } else {
        VkExtent2D out = {out_w, out_h}, r = {0};
        ok = e == GFX_UPSCALER_DLSS ? vk_dlss_mode_size(quality, out, &r) : vk_fsr_mode_size(quality, out, &r);
        *free_slot = (Asked){.out_w = out_w, .out_h = out_h, .w = r.width, .h = r.height, .ok = ok};
        strcpy(free_slot->quality, quality);
        *w = r.width, *h = r.height;
    }
    plat_mutex_unlock(&g_lock);
    return ok;
}

void vk_upscale_forget(int engine) {
    if ((unsigned)engine >= GFX_UPSCALER_COUNT) return;
    plat_mutex_lock(&g_lock);
    memset(g_asked[engine], 0, sizeof g_asked[engine]);
    plat_mutex_unlock(&g_lock);
}

static const GfxUpscale g_upscale = {"vulkan", status, render_size};
const GfxUpscale *vk_upscale(void) { return &g_upscale; }

static int cap_dlss(void *ctx) { return (void)ctx, vk_dlss_ready(); }
static int cap_fsr(void *ctx) { return (void)ctx, vk_fsr_ready(); }

void vk_upscale_settings(void) {
    cfg_capability_provide(CFG_CAP_DLSS, cap_dlss, NULL);
    cfg_capability_provide(CFG_CAP_FSR, cap_fsr, NULL);
}
