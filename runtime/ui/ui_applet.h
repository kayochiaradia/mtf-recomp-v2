// The controller applet's screen (runtime/sdk/services/applet_controller.c decides; this only draws its view): the
// whole window, as the console's applet covers the game: the players 1 to max with the controller on each, the game's
// colours and texts per player, what is still missing, and the Done and Cancel prompts; or the strap guide.
// doc: docs/dev/reference/ui.md#the-controller-applet
#pragma once
#include "services/applet_controller.h"
#include "ui_draw.h"

typedef struct {
    const char *family;      // the prompts' icons: a glyph family of the button font, "keyboard" for key caps
    int position;            // that family's layout (0 by label, 1 by position)
    const char *key_a, *key_b;   // the keyboard's keys for A and B (the keyboard family), NULL for none
} UiAppletPrompts;

// Draws the view into l (begun by the caller at the window's size).
void ui_applet_draw(UiList *l, const ControllerAppletView *v, const UiAppletPrompts *p);
// Where player i's card is (virtual units) on a screen s showing `max` players; its top CARD_BAR units are the
// player's colour.
UiRect ui_applet_card(UiRect s, int max, int i);
