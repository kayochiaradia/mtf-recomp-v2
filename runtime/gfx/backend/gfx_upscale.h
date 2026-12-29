// What a graphics back end says of the upscaling engines for the settings menu (runtime/ui/ui_upscale.c): whether each
// can run on this PC, why not, the version it runs, whether it draws, and the size it would draw the 3D scene at. A
// back end implements GfxUpscale (the Strategy pattern, as GfxPerf): Vulkan answers from each engine's own probe
// (gfx/vk/vk_upscale.c); the null one checks nothing. Read from the menu's thread: never waits for a probe. Nothing
// here knows Vulkan or the menu. doc: docs/dev/reference/vk-backend.md#the-upscaler-row
#pragma once
#include <stdint.h>

typedef enum { GFX_UPSCALER_DLSS, GFX_UPSCALER_FSR, GFX_UPSCALER_XESS, GFX_UPSCALER_COUNT } GfxUpscaler;

typedef enum {
    GFX_UPSCALE_UNCHECKED,   // nothing checks it in this run (no Vulkan back end)
    GFX_UPSCALE_CHECKING,    // its probe has not answered yet
    GFX_UPSCALE_READY,       // it can run here
    GFX_UPSCALE_REFUSED,     // it cannot: why
} GfxUpscaleState;

// Why an engine cannot run, as the player can act on it; the engine's own words go to the log.
typedef enum {
    GFX_UPSCALE_WHY_NONE,
    GFX_UPSCALE_WHY_NOT_INSTALLED,   // its files are not where the game looks (vendor-libs/, beside the executable)
    GFX_UPSCALE_WHY_FILES,           // its files are there but cannot be used, or a path given for them is wrong
    GFX_UPSCALE_WHY_GPU,             // this graphics card cannot run it
    GFX_UPSCALE_WHY_DRIVER,          // the graphics driver is too old or lacks a part it needs
    GFX_UPSCALE_WHY_SYSTEM,          // its maker publishes no runtime for this operating system
    GFX_UPSCALE_WHY_OTHER,           // anything else: the engine refused (the log has its words)
} GfxUpscaleWhy;

typedef struct {
    GfxUpscaleState state;
    GfxUpscaleWhy why;     // GFX_UPSCALE_REFUSED's
    int drawing;           // the most recent frame carried a successful evaluation
    int neural;            // DLSS 5 drew over that evaluation
    int preferred;         // the active GPU maker's candidate for Automatic, still subject to the probe
    uint32_t render_w, render_h, output_w, output_h;   // active 3D rectangles, zero outside temporal frames
    char version[64];      // the version that runs ("FSR 4.0.2"); "" when the engine tells none
    char model;            // DLSS: the model this run asks for ('k'); 0: the driver's default
} GfxUpscaleStatus;

typedef struct GfxUpscale {
    const char *name;
    void (*status)(GfxUpscaler e, GfxUpscaleStatus *out);
    // The size engine e draws the 3D scene at for an output of out_w x out_h at quality (upscale-quality's values:
    // native, quality, balanced, performance, ultra-performance): 1 with *w and *h once the engine's own size query
    // answers; 0 before (or where it cannot run), when the menu shows the documented ratios' size instead.
    int (*render_size)(GfxUpscaler e, const char *quality, uint32_t out_w, uint32_t out_h, uint32_t *w, uint32_t *h);
} GfxUpscale;

extern const GfxUpscale gfx_null_upscale;   // every engine UNCHECKED, no size
// The back end's answers: the null ones until the composition root sets the back end's.
const GfxUpscale *gfx_upscale(void);
void gfx_upscale_set(const GfxUpscale *u);
