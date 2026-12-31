// The Graphics tab's upscaling rows as the menu shows them: one status line per engine under the Upscaler row's help,
// the size each Quality value draws the 3D scene at, and Native's name for the engine chosen (DLAA, FSR Native AA, XeSS Native AA).
// The engines' answers are the back end's (gfx/backend/gfx_upscale.h): the menu never waits for a probe and says
// "checking" until one answers. doc: docs/dev/reference/ui.md#the-upscaling-rows
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "ui_menu.h"

// The text of `value` of row with what the upscaling rows add to label (the value's own text): Quality's size, as
// "Quality · 1707 × 960". 0 (out untouched) for any other row, or when no engine is chosen.
int ui_upscale_value_text(UiMenu *m, int row, const char *value, const char *label, char *out, size_t cap);
// The detail pane's paragraph under the row's help: Upscaler's value help and then one line per engine; Quality's
// value help for the engine chosen. 0 (out untouched) for any other row.
int ui_upscale_value_help(UiMenu *m, int row, char *out, size_t cap);
// The size engine ("dlss", "fsr", "xess") draws the 3D scene at for quality and an output of out_w x out_h: the engine's own
// answer once it gives one (1), the documented ratios before that (0).
int ui_upscale_render_size(const char *engine, const char *quality, uint32_t out_w, uint32_t out_h, uint32_t *w,
                           uint32_t *h);
// The output the sizes are for: the game's last picture (gfx_perf's counters), before any the Resolution row's size.
void ui_upscale_output(UiMenu *m, uint32_t *w, uint32_t *h);

// The selected provider's full-resolution AA name, for the mode and its default in the details pane.
const char *ui_upscale_native_name(UiMenu *m);
// The last successful frame's method and actual input / output sizes for the performance monitor.
int ui_upscale_frame(char *out, size_t cap);
// The engine this run draws scenes with ("DLAA", "FSR") while the last picture had no 3D scene for it; NULL: none is.
const char *ui_upscale_waiting(void);
