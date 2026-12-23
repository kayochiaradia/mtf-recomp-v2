// The pages the menu fills itself rather than from the table's rows: the keyboard's keys (one item per button, from
// the keyboard-map setting), a gamepad's buttons (the gamepad-map setting), the amiibo folder (hold one to the reader, take it away: nfc.h) and About.
// doc: docs/dev/reference/ui.md#the-pages
#pragma once
#include <stdint.h>

#include "ui_menu.h"

void ui_pages_opened(UiMenu *m);   // a page was opened: the amiibo folder is read again
void ui_pages_free(UiMenu *m);
void ui_pages_keys(UiMenu *m);     // the items of each page
void ui_pages_buttons(UiMenu *m);
void ui_pages_amiibo(UiMenu *m);
void ui_pages_about(UiMenu *m);
// Target t's key: key a PlatKey (its only key from now on), or -1: back to its default keys. Saved through the
// keyboard-map row (it applies after a restart, as that row says).
void ui_pages_key_set(UiMenu *m, int target, int key, uint64_t now_ns);
// The gamepad's button `source` presses target from now on (both 0..15), the two trading places; at once, and saved
// in gamepad-map.
void ui_pages_button_set(UiMenu *m, int target, int source, uint64_t now_ns);
// Holds the amiibo folder's dump i to the reader, or takes the held one away (i -1).
void ui_pages_amiibo_hold(UiMenu *m, int i, uint64_t now_ns);
