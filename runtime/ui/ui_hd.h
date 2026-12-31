// The HD rumble page: RenHDrum's own options for the controller it plays, the other controllers' and the advanced ones
// behind a switch each, the test vibration, the reset, its status and credit line, laid out as RenHDrum 0.7.2's
// guide asks (docs/integration/ui-guidelines.md). The options and their values are input's (input/pad_hd_page.h): the
// page holds no rumble setting of its own. doc: docs/dev/reference/ui.md#the-hd-rumble-page
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "ui_menu.h"

// A UI_IT_HD item's index: a shown option's index (0..), or one of these.
enum {
    UI_HD_STATUS = -1,      // the status line (not focusable)
    UI_HD_TEST = -2,        // the test vibration
    UI_HD_OTHERS = -3,      // show or hide the other controllers' settings
    UI_HD_ADVANCED = -4,    // show or hide the advanced settings
    UI_HD_RESET = -5,       // back to RenHDrum's recommended values
    UI_HD_CREDIT = -6,      // "Powered by RenHDrum" and its version (not focusable)
};
// A UI_IT_HD_HEAD item's index: the controller in use's card, or another family's (UI_HD_HEAD_FAMILY + its index in
// ui_hd.c's FAMILIES).
enum { UI_HD_HEAD_IN_USE = 0, UI_HD_HEAD_FAMILY = 1 };

void ui_hd_items(UiMenu *m);                                   // the page's items, as RenHDrum's options stand now
int ui_hd_focusable(int index);
// One step of the item (dir -1 / +1; 0: what A does: a toggle flips, a choice steps, an action runs).
void ui_hd_change(UiMenu *m, int index, int dir, uint64_t now_ns);
void ui_hd_default(UiMenu *m, int index, uint64_t now_ns);    // X: the option back to its recommended value
// What the list shows for an item: its label and its value ("" for an action); 1 when the value has arrows.
int ui_hd_texts(const UiMenu *m, int index, char *label, size_t lcap, char *value, size_t vcap);
// The detail pane: the item's title, help and a second paragraph (the value's own help, or why it is not in use).
void ui_hd_help(const UiMenu *m, int index, char *title, size_t tcap, char *help, size_t hcap, char *more,
                size_t mcap);
void ui_hd_head(const UiMenu *m, int index, char *out, size_t cap);   // a head item's title
int ui_hd_changed(int index);   // the option is not at RenHDrum's recommended value
// The control an item's row has: a check box (on), a slider (at, 0 to 1), a choice, or none (an action).
typedef enum { UI_HD_ACTION, UI_HD_CHECK, UI_HD_SLIDER, UI_HD_CHOICE } UiHdControl;
UiHdControl ui_hd_control(const UiMenu *m, int index, int *on, float *at);
void ui_hd_slide(int index, float at);   // a slider's value from its place on the track
int ui_hd_options(int index, UiOption *out, int cap, int *cur);   // ui_menu_options for an item of this page
void ui_hd_choose(int index, int k);     // takes value k of them
