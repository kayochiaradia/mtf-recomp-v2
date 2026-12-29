// The upscaling engines as the settings menu sees them (gfx_upscale.h): each engine's own probe result and version,
// whether it draws, its own render-size query, and the capabilities dlss, fsr, xess and upscale-auto by which the Graphics tab's Upscaler
// row offers its values. An engine needs both an eligible adapter and a successful probe. Any thread; nothing waits for a
// probe.
// doc: docs/dev/reference/vk-backend.md#the-upscaler-row
#include <string.h>

#include "base/cfg_hooks.h"
#include "platform/platform.h"
#include "vk_backend.h"
#include "vk_dlss.h"
#include "vk_fsr.h"
#include "vk_xess.h"
#include "vk_int.h"
#include "vk_neural.h"
#include "vk_view_pass.h"

static const struct {
    const char *name;
    uint32_t vendor;    // the maker whose engine `auto` picks and the menu marks preferred
    int cross_vendor;   // offered wherever its own probe succeeds: FSR and XeSS check the device themselves
    CfgCapability capability;
    int (*ready)(void);
    void (*status)(GfxUpscaleStatus *);
    int (*size)(const char *, VkExtent2D, VkExtent2D *);
} engines[GFX_UPSCALER_COUNT] = {
    [GFX_UPSCALER_DLSS] = {"dlss", 0x10de, 0, CFG_CAP_DLSS, vk_dlss_ready, vk_dlss_upscale_status, vk_dlss_mode_size},
    [GFX_UPSCALER_FSR] = {"fsr", 0x1002, 1, CFG_CAP_FSR, vk_fsr_ready, vk_fsr_upscale_status, vk_fsr_mode_size},
    [GFX_UPSCALER_XESS] = {"xess", 0x8086, 1, CFG_CAP_XESS, vk_xess_ready, vk_xess_upscale_status, vk_xess_mode_size},
};

// Pick the manufacturer before any asynchronous probe answers. A refusal keeps the game's own rendering.
// doc: docs/dev/reference/vk-backend.md#the-upscaler-row
const char *vk_upscale_auto(uint32_t vendor) {
    for (int i = 0; i < GFX_UPSCALER_COUNT; i++)
        if (engines[i].vendor == vendor) return engines[i].name;
    return "game";
}

// Which engines the menu probes and offers on this maker's GPU. FSR and XeSS decide by their own probe (the SDK's
// required extensions and features, its size query): capability, not maker. DLSS stays NVIDIA's: NGX is part of
// NVIDIA's driver. The diagnostic replay can still ask for any engine.
// doc: docs/dev/reference/vk-backend.md#the-upscaler-row
int vk_upscale_allowed(uint32_t vendor, const char *name) {
    for (int i = 0; i < GFX_UPSCALER_COUNT; i++)
        if (!strcmp(engines[i].name, name)) return engines[i].cross_vendor || engines[i].vendor == vendor;
    return 1;   // game, auto or a diagnostic
}

static void status(GfxUpscaler e, GfxUpscaleStatus *out) {
    if ((unsigned)e >= GFX_UPSCALER_COUNT) { *out = (GfxUpscaleStatus){0}; return; }
    engines[e].status(out);
    out->preferred = engines[e].vendor == g_vk.props.vendorID;
    VkExtent2D render = {0}, output = {0};
    out->drawing = out->state == GFX_UPSCALE_READY && vk_view_last_size(engines[e].name, &render, &output);
    out->neural = out->drawing && vk_neural_drawn();
    out->render_w = render.width, out->render_h = render.height;
    out->output_w = output.width, out->output_h = output.height;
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
        ok = engines[e].size(quality, out, &r);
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

static int available(void *ctx) {
    uintptr_t i = (uintptr_t)ctx;
    return vk_upscale_allowed(g_vk.props.vendorID, engines[i].name) && engines[i].ready();
}

static int auto_available(void *ctx) {
    (void)ctx;
    for (int i = 0; i < GFX_UPSCALER_COUNT; i++)
        if (engines[i].vendor == g_vk.props.vendorID) return engines[i].ready();
    return 0;
}

void vk_upscale_settings(void) {
    cfg_capability_provide(CFG_CAP_UPSCALE_AUTO, auto_available, NULL);
    for (uintptr_t i = 0; i < GFX_UPSCALER_COUNT; i++)
        cfg_capability_provide(engines[i].capability, available, (void *)i);
}
