// The menu drawn by the CPU (ui_raster.c) instead of over the game: the golden-image self-test's fixed scene, and
// `mtf-recomp --ui-render DIR`, which writes each page of the menu as a PNG for the docs (tools/ui/render_pages.py
// recompresses them into docs/images). Neither holds anything of the game: the backdrop is a plain gradient.
// doc: docs/dev/reference/ui.md#the-cpu-rasteriser
#pragma once
#include <stddef.h>
#include <stdint.h>

#define UI_GOLDEN_W 960
#define UI_GOLDEN_H 540

// The golden scene (every kind of shape, the logo, text in each script the menu shows, button and key icons) drawn
// into rgb (w x h, 3 bytes a pixel, rows w * 3 apart). 0 with why when the fonts cannot be read.
int ui_render_golden(uint8_t *rgb, uint32_t w, uint32_t h, char *why, size_t cap);
typedef enum { UI_SAMPLE_PLAYERS, UI_SAMPLE_STRAP, UI_SAMPLE_RECONNECT, UI_SAMPLE_COUNT } UiAppletSample;

// The controller applet's screen with a fixed request (two of up to four players in, the game's colours and texts)
// or the strap guide or a disconnected single player, drawn into rgb as above at the virtual screen's scale. 0 with why when the fonts
// cannot be read.
int ui_render_applet(uint8_t *rgb, uint32_t w, uint32_t h, UiAppletSample sample, char *why, size_t cap);
// The golden scene and the applet screens and menu pages written into dir as PNGs (ui-golden.png, menu-<page>.png, the dialogs), with
// the performance monitor's (perf-over-menu.png here, the rest by ui_perf_render.h); returns how many, or -1 with why.
int ui_render_pages(const char *dir, char *why, size_t cap);
