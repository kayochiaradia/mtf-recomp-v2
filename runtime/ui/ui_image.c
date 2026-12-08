// The menu's pictures (see ui_image.h). doc: docs/dev/reference/ui.md#logo-and-icon
//
// The logo's pixels come from build/brand/logo_rgba.h, which tools/build/build.py has tools/brand/make_icon.py write
// before compiling (a build without Pillow has none: the header then shows no logo). The sheet holds it at 128, 96
// and 48 pixels; the size nearest above the drawn one is used, so the GPU's filter never shrinks it by much.
#include "ui_image.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#if __has_include("logo_rgba.h")
#include "logo_rgba.h"
#else
#define UI_LOGO_SIZES 0
static const int UI_LOGO_SIZE[1] = {0};
static const unsigned char *const UI_LOGO_RGBA[1] = {NULL};
#endif

enum { SHEET = 256 };

// Where each size sits in the sheet: 128 at the top-left, 96 beside it, 48 below the 96.
static const int AT[3][2] = {{0, 0}, {128, 0}, {128, 96}};

static struct {
    uint8_t *pixels;
    uint64_t band[SHEET / OV_BAND];
    OvTexture tex;
} g;

const OvTexture *ui_image_sheet(void) {
    if (g.pixels) return &g.tex;
    g.pixels = calloc(SHEET * SHEET, 4);
    if (!g.pixels) return NULL;
    for (int n = 0; n < UI_LOGO_SIZES && n < 3; n++) {
        int s = UI_LOGO_SIZE[n];
        for (int y = 0; y < s; y++)
            memcpy(g.pixels + ((size_t)(AT[n][1] + y) * SHEET + (size_t)AT[n][0]) * 4,
                   UI_LOGO_RGBA[n] + (size_t)y * (size_t)s * 4, (size_t)s * 4);
    }
    for (int b = 0; b < SHEET / OV_BAND; b++) g.band[b] = 1;
    g.tex = (OvTexture){SHEET, SHEET, 4, g.pixels, 1, 1, g.band};
    return &g.tex;
}

int ui_logo_present(void) { return UI_LOGO_SIZES > 0; }

void ui_logo(UiList *l, UiRect r) {
    if (!UI_LOGO_SIZES || !ui_image_sheet()) return;
    float px = ui_px(l, r.w);
    int n = 0;   // the smallest size at least as large as drawn (the largest when none is)
    for (int k = 0; k < UI_LOGO_SIZES && k < 3; k++)
        if ((float)UI_LOGO_SIZE[k] >= px && UI_LOGO_SIZE[k] <= UI_LOGO_SIZE[n]) n = k;
    float u0 = (float)AT[n][0] / SHEET, v0 = (float)AT[n][1] / SHEET, k = (float)UI_LOGO_SIZE[n] / SHEET;
    float x0 = roundf(ui_to_px_x(l, r.x)), y0 = roundf(ui_to_px_y(l, r.y));
    ui_quad_px(l, x0, y0, x0 + roundf(px), y0 + roundf(ui_px(l, r.h)), u0, v0, u0 + k, v0 + k,
               UI_RGBA(255, 255, 255, 255), OV_TEX_IMAGE);
}

const uint8_t *ui_logo_pixels(int *size) {
    *size = UI_LOGO_SIZES ? UI_LOGO_SIZE[0] : 0;
    return UI_LOGO_SIZES ? UI_LOGO_RGBA[0] : NULL;
}
