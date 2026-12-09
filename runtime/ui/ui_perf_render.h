// The performance monitor drawn by the CPU (ui_raster.c) on fixed numbers: the golden picture of the `ui-perf-golden`
// self-test and the docs' pictures (`--ui-render=DIR` writes perf-*.png; tools/ui/render_pages.py recompresses them).
// The numbers come from a fixed UiPerfSource through the real model, over a plain court drawn with the list's shapes:
// nothing of the game, nothing of this PC. doc: docs/dev/reference/perf-monitor.md#how-to-test-it
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "ui_draw.h"
#include "ui_perf_model.h"

#define UI_PERF_GOLDEN_W 960
#define UI_PERF_GOLDEN_H 540

// The fixed source's numbers for a mode, through the model (four updates over four seconds; the last at `now` 60 s).
void ui_perf_fixed_stats(UiPerfStats *s, UiPerfMode mode);
// A bright tennis court of plain shapes (sky, court, lines, net): the backdrop a monitor must stay readable over.
void ui_perf_court(UiList *l);
// The golden scene: the four modes, one in each corner, over the court, into rgb (w x h, 3 bytes a pixel). 0 with why
// when the fonts cannot be read.
int ui_perf_render_golden(uint8_t *rgb, uint32_t w, uint32_t h, char *why, size_t cap);
// perf-golden.png and perf-<mode>.png (1920 x 1080, the monitor at the top right) into dir; returns how many.
int ui_perf_render_pages(const char *dir, char *why, size_t cap);
