// The performance monitor drawn on the menu's draw list (the view of ui_perf_model.h): a dim plate in a corner of the
// window with the frame rate (fps), the frame times (frametime), a four-second graph (graph) and the breakdown (full);
// while the menu is open, one line in the free band above the menu's header or below its footer, so it covers
// nothing of the menu. Sizes follow the list's zoom (the menu-size setting). doc: docs/dev/reference/perf-monitor.md#how-it-looks
#pragma once
#include "ui_draw.h"
#include "ui_perf_model.h"

void ui_perf_draw(UiList *l, const UiPerfStats *s, UiPerfMode mode, UiPerfCorner corner, int over_menu);
// Where the plate of a shown mode sits, in the list's virtual units: UI_PERF_MARGIN from the window's two edges of the
// corner (top right by default, as MK8DX and Longshot place theirs), its right edge on the margin in a right corner.
UiRect ui_perf_rect(UiList *l, UiPerfMode mode, UiPerfCorner corner);
