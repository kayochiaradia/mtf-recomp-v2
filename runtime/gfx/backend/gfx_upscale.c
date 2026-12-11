// The back end's upscaling engines as the settings menu sees them, and the null answers (see gfx_upscale.h).
// doc: docs/dev/reference/vk-backend.md#the-upscaler-row
#include "gfx_upscale.h"

static void null_status(GfxUpscaler e, GfxUpscaleStatus *out) {
    (void)e;
    *out = (GfxUpscaleStatus){.state = GFX_UPSCALE_UNCHECKED};
}
static int null_size(GfxUpscaler e, const char *q, uint32_t ow, uint32_t oh, uint32_t *w, uint32_t *h) {
    (void)e, (void)q, (void)ow, (void)oh, (void)w, (void)h;
    return 0;
}
const GfxUpscale gfx_null_upscale = {"none", null_status, null_size};

static const GfxUpscale *g_upscale = &gfx_null_upscale;
const GfxUpscale *gfx_upscale(void) { return __atomic_load_n(&g_upscale, __ATOMIC_ACQUIRE); }
void gfx_upscale_set(const GfxUpscale *u) { __atomic_store_n(&g_upscale, u ? u : &gfx_null_upscale, __ATOMIC_RELEASE); }
