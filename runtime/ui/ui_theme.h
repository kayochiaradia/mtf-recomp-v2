// The menu's look: colours, sizes and spacing taken from the mock (build/ui-mock/menu.html, plano 7 section 7), in
// virtual units of the 1920 x 1080 screen. The view (ui_view.c) reads only these. doc: docs/dev/reference/ui.md#theme
#pragma once
#include "ui_draw.h"

// ---- colours (--text, --dim, --faint, --line, --flame1, --flame2, --ball, --amber of the mock)
#define UI_C_TEXT UI_HEX(0xf4f6f8, 255)
#define UI_C_DIM UI_HEX(0x9aa3b2, 255)
#define UI_C_FAINT UI_HEX(0x858fa0, 255)
#define UI_C_LINE UI_RGBA(255, 255, 255, 23)           // rgba(255,255,255,.09)
#define UI_C_ROW_LINE UI_RGBA(255, 255, 255, 11)       // rgba(255,255,255,.045)
#define UI_C_FLAME1 UI_HEX(0xff5a1f, 255)
#define UI_C_FLAME2 UI_HEX(0xffb43a, 255)
#define UI_C_BALL UI_HEX(0xc9f23d, 255)
#define UI_C_AMBER UI_HEX(0xffc45a, 255)
#define UI_C_ROW_TEXT UI_HEX(0xd9dee6, 255)
#define UI_C_PARA UI_HEX(0xc6ccd6, 255)
#define UI_C_KEY_BG UI_HEX(0xe6eaef, 255)
#define UI_C_KEY_TEXT UI_HEX(0x0f1114, 255)
#define UI_C_BUMP_BG UI_HEX(0xdfe4ea, 255)
#define UI_C_BUMP_TEXT UI_HEX(0x0e1013, 255)
#define UI_C_TAG_TEXT UI_HEX(0x241700, 255)
// the shade over the game: rgba(9,10,13,.96) at the left, .90 at 55 %, .80 at the right; the vignette: clear inside
// 55 % of an ellipse (120 % x 90 % of the screen at 50 % / 40 %), rgba(0,0,0,.55) at its edge
#define UI_C_SHADE0 UI_RGBA(9, 10, 13, 245)
#define UI_C_SHADE1 UI_RGBA(9, 10, 13, 230)
#define UI_C_SHADE2 UI_RGBA(9, 10, 13, 204)
#define UI_C_VIGNETTE UI_RGBA(0, 0, 0, 140)
#define UI_C_FOCUS0 UI_RGBA(255, 255, 255, 33)         // the focused row: .13 at the left to .05 at the right
#define UI_C_FOCUS1 UI_RGBA(255, 255, 255, 13)
#define UI_C_BALL_GLOW UI_RGBA(201, 242, 61, 204)
#define UI_C_FLAME_GLOW UI_RGBA(255, 120, 40, 179)
#define UI_C_PIP_OFF UI_RGBA(255, 255, 255, 46)
#define UI_C_TRACK UI_RGBA(255, 255, 255, 41)
#define UI_C_SCROLL UI_RGBA(255, 255, 255, 18)
#define UI_C_SCROLL_THUMB UI_RGBA(255, 255, 255, 102)
#define UI_C_DIALOG UI_RGBA(14, 16, 20, 250)

// ---- layout
#define UI_PAD_X 72.0f              // the page's side padding
#define UI_HEAD_TOP 40.0f           // header: padding 40 0 18
#define UI_HEAD_BOTTOM 18.0f
#define UI_LOGO 46.0f
#define UI_LOGO_GAP 16.0f
#define UI_SMALL_SIZE 11.0f         // "MTF RECOMP · V2"
#define UI_SMALL_TRACK 3.2f
#define UI_H1_SIZE 34.0f
#define UI_H1_TRACK 5.0f
#define UI_CRUMB_SIZE 12.0f
#define UI_CRUMB_TRACK 2.0f
#define UI_TAB_SIZE 14.0f
#define UI_TAB_TRACK 2.4f
#define UI_TAB_PAD_X 22.0f          // tab padding 12 22 16
#define UI_TAB_PAD_TOP 12.0f
#define UI_TAB_PAD_BOTTOM 16.0f
#define UI_TAB_GAP 6.0f
#define UI_TAB_LINE_INSET 14.0f
#define UI_BUMP_SIZE 11.0f
#define UI_BODY_TOP 26.0f
#define UI_BODY_GAP 56.0f
#define UI_LIST_SHARE 1.55f         // grid 1.55fr / 1fr
#define UI_SEC_SIZE 13.0f
#define UI_SEC_TRACK 3.0f
#define UI_SEC_TOP 22.0f            // margin 22 0 6
#define UI_SEC_BOTTOM 6.0f
#define UI_SEC_GAP 14.0f
#define UI_ROW_H 52.0f
#define UI_ROW_PAD 18.0f
#define UI_UNDER_INDENT 28.0f   // a row under a preset (Quality): its label this much further in
#define UI_ROW_SIZE 16.0f
#define UI_VALUE_W 340.0f
#define UI_ARROW_SIZE 15.0f
#define UI_ARROW_W 16.0f
#define UI_FOCUS_BAR 5.0f
#define UI_TAG_SIZE 10.0f
#define UI_TAG_TRACK 1.4f
#define UI_MOD_DOT 6.0f
#define UI_PIP_W 22.0f
#define UI_PIP_H 3.0f
#define UI_PIP_GAP 4.0f
#define UI_BAR_H 4.0f
#define UI_NUM_W 58.0f
#define UI_SCROLL_W 4.0f
#define UI_SHOT_H 236.0f
#define UI_DETAIL_GAP 18.0f
#define UI_H2_SIZE 24.0f
#define UI_H2_TRACK 2.5f
#define UI_P_SIZE 15.0f
#define UI_P_LINE 24.0f             // 15 px x 1.6
#define UI_FACT_LABEL_W 150.0f
#define UI_FACT_PAD 11.0f
#define UI_FACT_SIZE 14.0f
#define UI_FACT_LABEL_SIZE 11.0f
#define UI_FACT_LABEL_TRACK 2.0f
#define UI_FOOT_TOP 18.0f           // footer: padding 18 0 30, margin-top 20
#define UI_FOOT_BOTTOM 30.0f
#define UI_FOOT_MARGIN 20.0f
#define UI_FOOT_SIZE 12.0f
#define UI_FOOT_TRACK 1.8f
#define UI_FOOT_GAP 30.0f
#define UI_KEY 24.0f
#define UI_KEY_GAP 9.0f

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
