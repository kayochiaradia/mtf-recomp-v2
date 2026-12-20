// The settings menu drawn: the model (ui_menu.h) onto a draw list with the theme's look (ui_theme.h): the shade over
// the game, the header with the logo, the tabs, the page's list, the focused item's detail pane, the footer's button
// prompts and the question dialogs. It also notes where it drew what the mouse can point at (UiMenu.hits).
// doc: docs/dev/reference/ui.md#the-view
#pragma once
#include "ui_draw.h"
#include "ui_menu.h"

typedef struct {
    int paused;             // the game was told it lost the focus (the header says "Paused")
    const char *family;     // the prompts' icons: a glyph family of the button font ("nintendo", "xbox", ...,
                            // "keyboard" for key caps)
    int position;           // that family's layout (0 by label, 1 by position)
} UiViewOptions;

// Draws the menu into l (begun by the caller at the window's size and the menu size's zoom).
void ui_view_draw(UiList *l, UiMenu *m, const UiViewOptions *o);
float ui_view_preparing(UiList *l, unsigned percent);
// The last draw's room in the detail pane under the focused item's title and help, above its facts, in virtual units:
// below 0, the help ran into the facts or out of the pane (the self-test ui-menu-fit checks it).
float ui_view_detail_room(void);
