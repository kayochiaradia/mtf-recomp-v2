// The settings menu's model: the tabs, the page shown and the pages links opened over it, the items of that page
// (sections, rows, and the keyboard's keys, the amiibo and the facts of the pages the menu draws itself), the focus,
// the scroll, the question dialogs, and what each action does to the settings (cfg_menu.h). No drawing (ui_view.c)
// and no devices (ui_input.c): the self-tests drive it with actions. One thread at a time.
// doc: docs/dev/reference/ui.md#the-menu
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "base/cfg_menu.h"
#include "input/input.h"
#include "ui_motion.h"

typedef enum {
    UI_ACT_NONE,
    UI_ACT_UP, UI_ACT_DOWN, UI_ACT_LEFT, UI_ACT_RIGHT,
    UI_ACT_ACCEPT,       // A, Enter: change, open, answer
    UI_ACT_BACK,         // B, Esc: close a dialog, go back a page, close the menu
    UI_ACT_TAB_PREV, UI_ACT_TAB_NEXT,
    UI_ACT_DEFAULT,      // X: the focused row to the game's default
    UI_ACT_RESTORE_TAB,  // Y: every row of the tab to the game's defaults (asked first)
    UI_ACT_KEY,          // a key pressed while one is captured for the keyboard's keys: arg its PlatKey
    UI_ACT_BUTTON,       // a gamepad's button pressed while one is captured: arg its target (pad_buttons.h)
    UI_ACT_POINT,        // the mouse over item arg: it takes the focus (its help shows)
    UI_ACT_CLICK,        // a click on item arg: arg2 -1 / +1 on a value's arrows, 0 elsewhere
    UI_ACT_TAB,          // a click on tab arg
    UI_ACT_SLIDE,        // a slider of item arg dragged to arg2 thousandths of its track
    UI_ACT_SCROLL,       // the wheel: arg notches (up positive)
    UI_ACT_OPTION,       // a click on value arg of the open list
    UI_ACT_OPTION_POINT, // the mouse over it
    UI_ACT_ANSWER,       // a click on the dialog's answer arg (0 the first)
    UI_ACT_CLOSE,        // F1, Plus and Minus: close the menu from any page (the restart question first)
} UiActKind;

typedef struct {
    UiActKind kind;
    int arg, arg2;
} UiAct;

typedef enum {
    UI_IT_ORDER_HEAD,   // 0 session order, 1 saved choices
    UI_IT_SEAT,         // index: player in the session
    UI_IT_SECTION,   // index: a CfgSection (its title)
    UI_IT_ROW,       // index: a CfgRow
    UI_IT_KEY,       // index: a target of the keyboard's keys (pad_map.h MAP_*)
    UI_IT_BUTTON,    // index: one of the game's buttons on the gamepad's page (pad_buttons.h)
    UI_IT_AMIIBO,    // index: -1 "take it away", else the amiibo folder's dump
    UI_IT_FACT,      // index: a fact of the About page (UiFact)
    UI_IT_HD,        // index: HD rumble's page: one of RenHDrum's options shown, or a UI_HD_* item (ui_hd.h)
    UI_IT_HD_HEAD,   // index: a card's title on HD rumble's page (UI_HD_HEAD_*)
} UiItemKind;

typedef struct {
    uint8_t kind;
    int16_t index;
} UiItem;

typedef enum { UI_FACT_VERSION, UI_FACT_GPU, UI_FACT_DRIVER, UI_FACT_DATA, UI_FACT_SETTINGS, UI_FACT_LICENCES,
               UI_FACTS } UiFact;

// What the About page shows, given by the composition root (main.c) and the graphics back end.
typedef struct {
    char version[96], gpu[160], driver[64], data_dir[512], settings[512];
    char cpu[64];   // the processor's name (the performance monitor's Dev footer)
} UiAbout;

typedef enum { UI_DLG_NONE, UI_DLG_RESTORE, UI_DLG_RESTART, UI_DLG_KEY, UI_DLG_BUTTON } UiDialog;

typedef enum { UI_PAGE_TABLE, UI_PAGE_KEYS, UI_PAGE_BUTTONS, UI_PAGE_AMIIBO, UI_PAGE_ABOUT, UI_PAGE_HD } UiPageKind;

#define UI_MAX_ITEMS 160
#define UI_DEPTH 4
#define UI_MAX_TABS 12
#define UI_MAX_AMIIBO 64
#define UI_MAX_OPTIONS CFG_CHOICES_MAX   // a row's values
#define UI_HEADS 112        // ui_menu_head_id's ids

// Where the last frame drew what the mouse can point at (ui_view.c fills it), in virtual units.
typedef enum { UI_HIT_ITEM, UI_HIT_LEFT, UI_HIT_RIGHT, UI_HIT_SLIDER, UI_HIT_TAB, UI_HIT_ANSWER, UI_HIT_BACK,
               UI_HIT_OPTION } UiHitKind;
typedef struct {
    float x, y, w, h;
    uint8_t kind;
    int16_t arg;
} UiHit;

typedef struct {
    int page;        // CFG_TABLE page
    int focus;       // the focused item (-1: none)
    float scroll;    // virtual units of the list scrolled away
} UiLevel;

typedef struct UiAmiibo UiAmiibo;

// A value of the open list, as its line shows it.
typedef struct {
    char text[192];
} UiOption;

typedef struct UiMenu {
    CfgStore *store;
    int tabs[UI_MAX_TABS], ntabs, tab;
    UiLevel level[UI_DEPTH];
    int depth;                       // level[depth - 1] is shown; level[0] is the tab's own page
    UiItem items[UI_MAX_ITEMS];
    int nitems;
    int16_t item_head[UI_MAX_ITEMS];   // the item with each item's section title, -1 without one
    uint8_t closed[UI_HEADS];        // the sections closed since the program started, by ui_menu_head_id
    int list_open, option, option_top;   // the focused row's values are listed; the line with the focus, the first shown
    UiMotion bar, help, opening[UI_HEADS];   // what moves (ui_view.c)
    UiDialog dialog;
    int answer;                      // the dialog's focused answer (0 the first)
    int capture;                     // UI_DLG_KEY, UI_DLG_BUTTON: the target whose key or button is taken
    int restart_later;               // "Later" was answered in this opening
    int want_close, want_restart;    // the menu asks its owner to close it, to start the game again
    int follow;                      // the list scrolls to keep the focus in view (not after the wheel)
    char note[256];                  // a refusal or a result, shown in the help card until note_until
    uint64_t note_until_ns;
    UiAbout about;
    UiAmiibo *amiibo;                // the amiibo folder's dumps, read when its page opens
    UiHit hits[UI_MAX_ITEMS + 40];
    int nhits;
    float list_view_h, list_full_h;  // the list's visible and whole heights, the last frame's (the scroll's range)
    float item_y[UI_MAX_ITEMS];      // each item's top in the list, the last frame's (keeps the focus in view)
    float item_h[UI_MAX_ITEMS];
    InputSeats seats;
    int moving;                      // source player (1..4), zero when no move is pending
    uint32_t changes;                // counted up at each change of a setting through the menu
    uint8_t hd_others, hd_advanced;  // HD rumble's page: the other controllers' and the advanced rows are shown
} UiMenu;

// Starts the menu on store's tabs (the first tab, nothing focused yet: the first row).
void ui_menu_init(UiMenu *m, CfgStore *store);
void ui_menu_free(UiMenu *m);
// The menu as it opens: the page it showed last, its focus kept; no dialog; the restart question not answered.
void ui_menu_opened(UiMenu *m);
// Rebuilds the items of the page shown (rows come and go as settings change; called before each frame).
void ui_menu_refresh(UiMenu *m, uint64_t now_ns);
// Applies one action. now_ns: for the help card's notes.
void ui_menu_act(UiMenu *m, UiAct a, uint64_t now_ns);

UiPageKind ui_menu_page_kind(const UiMenu *m);
int ui_menu_page(const UiMenu *m);   // the CFG_TABLE page shown
int ui_menu_focusable(const UiMenu *m, int item);
// A section's title: A (or a click) closes the section and opens it, left closes, right opens. Its id is the same
// whatever page rows come and go on.
int ui_menu_is_head(UiItem it);
int ui_menu_head_id(UiItem it);
// Whether X puts the item back to a default, and whether left and right change it (the hint bar).
int ui_menu_has_default(const UiMenu *m, int item);
int ui_menu_has_change(const UiMenu *m, int item);
// The values item offers in a list (a choice, a preset, an HD rumble choice) and which is its own (-1: none of them);
// 0 for any other item.
int ui_menu_options(UiMenu *m, int item, UiOption *out, int cap, int *cur);
// The text a row's value shows (its choice's label, On / Off, a list item's name, a slider's number; the upscaling
// Quality's with its size, ui_upscale.h).
void ui_menu_value_text(UiMenu *m, int row, char *out, size_t cap);
// The text of the chosen value's own help (a choice's), "" when it has none; the Upscaler row's with one status line
// per engine after it (ui_upscale.h).
void ui_menu_value_help(UiMenu *m, int row, char *out, size_t cap);
// The text of a row's default (what the console does).
void ui_menu_default_text(UiMenu *m, int row, char *out, size_t cap);
// The keys of a keyboard target, as names joined by " / " (pad_map_key_name), and whether they are the defaults.
int ui_menu_key_names(UiMenu *m, int target, char *out, size_t cap);
// The gamepad's button that presses target, as its name in the menu's language; 1 when it is the usual one.
int ui_menu_button_name(UiMenu *m, int target, char *out, size_t cap);
// The amiibo folder's dump `i`: its file name and model text; NULL past the end. ui_menu_amiibo_held: the file held.
const char *ui_menu_amiibo(const UiMenu *m, int i, char *model, size_t cap);
const char *ui_menu_amiibo_held(const UiMenu *m);
// The text of fact f of the About page.
void ui_menu_fact(const UiMenu *m, UiFact f, char *out, size_t cap);
// How many changes wait for a restart.
int ui_menu_restart_count(UiMenu *m);
// Sets a row's value as the menu does (a refusal becomes the help card's note); 1 when it changed.
int ui_menu_set(UiMenu *m, int row, const char *value, uint64_t now_ns);
