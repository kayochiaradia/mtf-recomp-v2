// What the menu's drawing files share: ui_view.c (the banner, the tabs, the hint bar), ui_view_list.c (the page's
// list and the open list of values), ui_view_rows.c (the rows) and ui_view_help.c (the help card and the questions).
// doc: docs/dev/reference/ui.md#the-view
#pragma once
#include "ui_frame.h"
#include "ui_text.h"
#include "ui_view.h"

typedef struct {
    UiList *l;
    UiMenu *m;
    const UiViewOptions *o;
    UiFrame f;
    float k;        // the language's text factor (ui_frame_text)
    UiRect view;    // where the pointer reaches what is drawn now (a row scrolled half away: its half in view)
    int cut;        // the focused row's value was shortened: the help card shows it whole
} UiView;

// ---- ui_view.c
UiStyle ui_v_style(float size, UiWeight w, uint32_t rgba);   // a text of the menu's font
void ui_v_hit(UiView *v, UiRect r, UiHitKind k, int arg);
int ui_v_over(const UiView *v, UiRect r);                    // the pointer is on r (in v->view)
// The outline of what has the focus (keys, a controller) or is under the pointer (faint).
void ui_v_outline(UiView *v, UiRect r, int focus);
// Our own icons, drawn as lines `size` across: an arrow head turned `turn` quarter turns clockwise from pointing down
// (a fraction turns it part of the way), and a check mark.
void ui_v_arrow(UiList *l, float cx, float cy, float size, float turn, uint32_t rgba);
void ui_v_check(UiList *l, float cx, float cy, float size, uint32_t rgba);

// ---- ui_view_list.c
void ui_v_list(UiView *v);
void ui_v_options(UiView *v);   // the open list of a row's values, over the card

// ---- ui_view_rows.c
float ui_v_row_height(UiView *v, int item);
void ui_v_row(UiView *v, int item, float y, int focus);
UiRect ui_v_control(const UiView *v, UiRect row);   // where a row's control goes

// ---- ui_view_help.c
void ui_v_help(UiView *v);
void ui_v_question(UiView *v);
