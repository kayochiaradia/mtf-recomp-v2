// Where the settings menu's parts go: the banner, the card with the page's rows, the help card and the hint bar, from
// the window's size and the menu size. Arithmetic only, no drawing (the self-test ui-frame checks it in the windows
// of FIT_WIN at the three sizes). Lengths are the list's virtual units, which are the menu's design units.
// doc: docs/dev/reference/ui.md#the-frame
#pragma once
#include "ui_draw.h"

typedef enum { UI_SIZE_SMALL, UI_SIZE_MEDIUM, UI_SIZE_LARGE } UiSize;   // the menu size option

typedef struct {
    UiRect screen;    // the whole window
    float margin;     // the safe margin
    UiRect banner;    // the ribbon and the banner, across the window
    UiRect bar;       // the hint bar, under the window's edge while hidden
    UiRect card;      // the page's card
    UiRect rows;      // the rows' part of it, inside its padding
    UiRect help;      // the room of the help card: as wide as it is, as tall as it may grow; its bottom is the card's
} UiFrame;

// bar: how much of the hint bar is shown, 0 to 1 (it slides; the card and the help card give way).
void ui_frame(const UiList *l, float bar, UiFrame *f);
// The parts the performance monitor shares: the size a list was begun at, the margin and the banner's height.
UiSize ui_frame_size(const UiList *l);
float ui_frame_margin(const UiList *l);
float ui_frame_banner(const UiList *l);
// The factor of the page's and the tabs' texts in the menu's language: 0.9 in those whose words run long, else 1.
float ui_frame_text(void);
