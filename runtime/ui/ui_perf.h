// The performance monitor drawn on the menu's draw list (the view of ui_perf_model.h), laid out as Longshot's FPS
// counter: no plate, every text outlined, a column at a corner of the window (top right by default) holding the head
// (the number, "FPS", the frame time and its 1% low), the graph of the last 4 s and the body (the Breakdown's legend,
// the Dev lines, the footer). Sizes follow the window's height and the menu size, as Longshot's Auto size does.
// docs/research/perf-monitor-longshot.md has each element's place, size, colour and format.
// doc: docs/dev/reference/perf-monitor.md#how-it-looks
#pragma once
#include "ui_draw.h"
#include "ui_perf_model.h"

// Draws the monitor at `mode` in `corner`; nothing until a rate was measured (s->shown). over_menu: the menu is open:
// the head alone (the frame time at most) at the top right, where Longshot's counter sits while its menu is open: 10
// points under its menu's banner, whose height Longshot gives as 52 of the menu's units, or the margin and 36 units,
// whichever is more (the menu's unit: a 720th of the window's height times 0.78, 0.9 or 1.2 by the menu size).
void ui_perf_draw(UiList *l, const UiPerfStats *s, UiPerfMode mode, UiPerfCorner corner, int over_menu);
// The column's box in the list's virtual units (empty when nothing is drawn): its edges the margin from the window's
// edges of the corner. The texts' outlines and glyph tops may pass it by ui_perf_room, as Longshot's do theirs.
UiRect ui_perf_rect(UiList *l, const UiPerfStats *s, UiPerfMode mode, UiPerfCorner corner, int over_menu);
float ui_perf_room(const UiList *l);
// The self-tests' view of the texts the next draws make (ui_perf_texts_record(out, cap, &n)): each text's box in the
// list's units (its em box: from its top, `size` tall) and its first characters; NULL stops recording.
typedef struct {
    float x, y, w, h;
    char text[32];
} UiPerfText;
void ui_perf_texts_record(UiPerfText *out, int cap, int *n);
// Forgets which lines went to rows of their own (kept between draws so the column does not jump as values change):
// a picture drawn after this does not depend on what was drawn before (the docs' pictures, the self-tests).
void ui_perf_layout_forget(void);
// The scale: virtual units a point (Longshot's Auto size: a 720th of the window's height times 0.78, 0.9 or 1.2 by
// the menu size), and the margin from the window's edges (2.5 % of its height, 5 % at the large menu size).
float ui_perf_point(const UiList *l);
float ui_perf_margin(const UiList *l);
