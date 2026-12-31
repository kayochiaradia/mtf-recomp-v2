// The settings menu drawn: the model (ui_menu.h) onto a draw list with the theme's look (ui_theme.h) in the places
// ui_frame.h gives: the banner with the logo and the tabs, the card with the page's rows, the help card, the hint
// bar, and the questions. The game shows whole around them. It also notes where it drew what the mouse can point at
// (UiMenu.hits). doc: docs/dev/reference/ui.md#the-view
#pragma once
#include "ui_draw.h"
#include "ui_frame.h"
#include "ui_menu.h"

typedef struct {
    const char *family;     // the prompts' icons: a glyph family of the button font ("nintendo", "xbox", ...,
                            // "keyboard" for key caps)
    int position;           // that family's layout (0 by label, 1 by position)
    int pointer;            // the mouse was used last: no hint bar, a faint outline under the pointer
    float mx, my;           // where it points, virtual units
    uint64_t now_ns;        // the clock of what moves; 0: everything already where it goes (pictures, self-tests)
} UiViewOptions;

// Draws the menu into l (begun by the caller at the window's size and the menu size's zoom).
void ui_view_draw(UiList *l, UiMenu *m, const UiViewOptions *o);
// The banner's plate, ribbon, logo and (name 1) the program's name, across the window; returns where they end (the
// controller applet's dark screens have it too).
float ui_view_banner(UiList *l, const UiFrame *f, int name);
float ui_view_preparing(UiList *l, float percent);
// The last draw's room left in the help card above its texts, in virtual units: below 0 they are taller than the card
// may grow (the self-test ui-menu-fit checks it).
float ui_view_help_room(void);
