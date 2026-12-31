// The look of the menu, the controller applet's strap guide and the performance monitor: colours, lengths, text sizes.
// The drawing files read only these. doc: docs/dev/reference/ui.md#theme
#pragma once
#include "ui_draw.h"

// ---- the settings menu's look: Longshot's menu's (its "Modern dark" theme), measured, drawn with our own code
// (docs/research/longshot-menu-style.md; notes/plano-50). Lengths are design units: a pixel of a 1080-line window at
// the medium menu size.
#define UI_C_INK UI_HEX(0xf2e3c6, 255)            // text
#define UI_C_INK_BRIGHT UI_HEX(0xfff6e5, 255)     // a page's title
#define UI_C_MUTED UI_HEX(0xc4b092, 255)          // help, a link's value, a section's arrow
#define UI_C_ACCENT UI_HEX(0xe3b451, 255)         // a section's title, a slider's fill and knob
#define UI_C_ACCENT_INK UI_HEX(0x1a1209, 255)     // text on the accent, a check mark
#define UI_C_WARN UI_HEX(0xd8a840, 255)
#define UI_C_GOOD UI_HEX(0xa9c47e, 255)           // a check box that is on
#define UI_C_DANGER UI_HEX(0xd67656, 255)
#define UI_C_SUNKEN UI_HEX(0x16100b, 250)         // a row's plate (98 %)
#define UI_C_RAISED UI_HEX(0x33261b, 245)         // a button, the open list (96 %)
#define UI_C_BORDER UI_HEX(0x4b3b2e, 255)
#define UI_C_FOCUS UI_HEX(0xd8a840, 255)          // the focused row's outline
#define UI_C_HOVER UI_HEX(0xd8a840, 30)           // and its fill (12 %)
#define UI_C_CURSOR UI_HEX(0x3b2c20, 255)         // the open list's line under the cursor
#define UI_C_SHADOW UI_HEX(0x080503, 185)         // 72 %
#define UI_C_BACKDROP UI_HEX(0x070504, 255)       // the banner and the hint bar
#define UI_C_CARD UI_HEX(0x0d0a08, 230)           // 90 %
#define UI_C_SAND UI_HEX(0xd8bc8c, 255)           // the other tabs, a choice's arrows, the hints
#define UI_C_SAND_INK UI_HEX(0x000000, 255)
#define UI_C_TAB UI_HEX(0x211710, 255)            // the tab shown
#define UI_C_TAB_HOVER UI_HEX(0x16100b, 255)
// the ribbon over the banner: the five colours of our own logo (tools/brand/make_icon.py), left to right
#define UI_RIBBON {UI_HEX(0xff5a1f, 255), UI_HEX(0xffb43a, 255), UI_C_INK, UI_HEX(0xc9f23d, 255), UI_HEX(0x3f7a3a, 255)}

// the frame (ui_frame.c)
#define UI_EDGE 24.0f              // from the window's edges, the banner and the bar to the cards; between hints
#define UI_RIBBON_H 4.0f
#define UI_BANNER_MIN 70.2f        // the banner: at least this, or the margin and UI_BANNER_OVER
#define UI_BANNER_OVER 48.6f
#define UI_BAR_HEIGHT 48.0f        // the hint bar
#define UI_CARD_MIN 640.0f         // the card: 40 % of the window's width, at least this, at most 60 %
#define UI_CARD_PAD_X 16.0f
#define UI_CARD_PAD_Y 10.0f
#define UI_HELP_GAP 16.0f          // between the card and the help card
#define UI_HELP_MAX 720.0f
#define UI_HELP_PAD_X 24.0f
#define UI_HELP_PAD_Y 20.0f
// the banner
#define UI_LOGO 40.5f
#define UI_LOGO_GAP 19.0f
#define UI_NAME_SIZE 32.4f
#define UI_NAME_TRACK (-0.486f)    // -0.015 em
#define UI_TAB_SIZE 24.0f
#define UI_TAB_H 57.0f
#define UI_TAB_PAD 21.5f
#define UI_TAB_PAD_MIN 8.0f
#define UI_TAB_GAP 5.0f
#define UI_TAB_KEY 44.0f           // the room of the key beside the tabs
#define UI_TAB_KEY_GAP 16.0f
// the page
#define UI_BODY_SIZE 27.0f         // a row's name and value
#define UI_HELP_SIZE 21.0f         // help, notices, section titles, facts
#define UI_HINT_SIZE 19.0f
#define UI_LINE 1.35f              // a paragraph's line height, ems
#define UI_PARA_GAP 10.0f
#define UI_ROWS_IN 16.0f           // the rows inside the card's padding
#define UI_SEC_TOP 32.0f           // over a section but the first
#define UI_SEC_H 40.0f
#define UI_SEC_TRACK 1.5f
#define UI_ROW_MIN 52.0f
#define UI_ROW_GAP 4.0f
#define UI_SEAT_H 72.0f
#define UI_SEAT_SHARE 0.4f         // of a player's row: the number and the name; the controller has the rest
#define UI_UNDER_INDENT 20.0f      // a row under a preset (Quality): this much further in
#define UI_CONTROL_SHARE 0.55f     // a row's control: this share of it at the right, at least UI_CONTROL_MIN
#define UI_CONTROL_MIN 280.0f
#define UI_STEP_W 52.0f            // a choice's arrows
#define UI_STEP_TEXT 42.0f         // where its value may start: 4 past the arrow head
#define UI_SLIDER_IN 24.0f
#define UI_CHECK 28.0f
#define UI_BACK 44.0f
#define UI_FACT_SHARE 0.34f
#define UI_FACT_PAD 11.0f
#define UI_OPTION_H 46.0f          // a line of the open list

#define UI_R_SMALL 7.0f       // a check box
#define UI_R_ROW 10.0f        // a row, a button, the open list
#define UI_R_TAB 11.0f
#define UI_R_CARD 19.0f

// ---- the performance monitor (perf-monitor.md#how-it-looks): Longshot's FPS counter's look, no plate, every text
// outlined (docs/research/perf-monitor-longshot.md has each element's colour, size and place)
#define UI_C_PERF_GREEN UI_HEX(0x48ff6e, 255)     // a rate at the target (95 % of it or more)
#define UI_C_PERF_AMBER UI_HEX(0xffc83c, 255)     // under it, two thirds or more
#define UI_C_PERF_RED UI_HEX(0xff5f50, 255)       // under two thirds; a count that should be 0
#define UI_C_PERF_INK UI_HEX(0xf2f2f2, 255)       // the values
#define UI_C_PERF_SOFT UI_HEX(0xd2d2d2, 255)      // the names, the 1% low, the footer
#define UI_C_PERF_DIM UI_HEX(0x9a9a9a, 255)       // "in parallel", a count of 0
#define UI_C_PERF_HEADING UI_HEX(0xffffff, 0xc8)  // "GPU"
#define UI_C_PERF_RULE UI_HEX(0xffffff, 0x28)
#define UI_C_PERF_FLOOR UI_HEX(0xffffff, 0x3c)    // the graph's floor
#define UI_C_PERF_RING UI_HEX(0x000000, 0xe6)     // the number's and "FPS"'s outline
#define UI_C_PERF_LINE UI_HEX(0x82f096, 255)      // the graph's line
#define UI_C_PERF_LINE_UNDER UI_HEX(0x000000, 0x96)
#define UI_C_PERF_AREA UI_HEX(0x78e18c, 0x50)     // under the line, fading to nothing at the floor
#define UI_C_PERF_CAP UI_HEX(0xffffff, 0xe6)      // the dashes at the target's frame time
#define UI_C_PERF_CAP_UNDER UI_HEX(0x000000, 0x8c)
#define UI_C_PERF_TOP_LABEL UI_HEX(0xc8c8c8, 255) // the scale's top value
#define UI_C_PERF_CAP_LABEL UI_HEX(0xebebeb, 255) // the target's value
#define UI_C_PERF_SPIKE UI_HEX(0xf06455, 255)
#define UI_C_PERF_SPIKE_UNDER UI_HEX(0x000000, 0x78)
