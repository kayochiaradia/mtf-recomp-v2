// What the settings menu (and anything that shows the player's settings: the launcher, the bug report) reads and
// changes: the table's pages, sections and rows in menu order, each row's state, setting a row, restoring defaults,
// the changes waiting for a restart. No drawing, no GPU: the self-tests drive it as the menu will.
// doc: docs/dev/reference/settings.md#the-menus-interface
#pragma once
#include <stddef.h>

#include "cfg_store.h"

// The tabs (pages marked CFG_PAGE_TAB), in order; returns how many (at most cap written).
int cfg_menu_tabs(const CfgStore *s, int *pages, int cap);
int cfg_menu_page_sections(const CfgStore *s, int page, int *sections, int cap);
int cfg_menu_section_rows(const CfgStore *s, int section, int *rows, int cap);
int cfg_menu_row(const CfgStore *s, const char *id);    // a row by its id; -1
int cfg_menu_page(const CfgStore *s, const char *id);   // a page by its id; -1

typedef enum {
    CFG_SHOWN,
    CFG_HIDDEN_SETTING,      // another setting's value hides it (rule `rule`, about option `about`)
    CFG_HIDDEN_CAPABILITY,   // this PC lacks capability `about` (or nothing answered for it)
} CfgShown;

typedef struct {
    char value[256];         // the value shown: a restart row's waiting change, else the run's ("" without a value)
    const char *value_text;  // its text key: the choice's label, a link's default/changed text; NULL: show value as is
    CfgShown shown;
    int rule, about;         // when hidden: the rule that failed, and its option or capability
    int pending_restart;     // a change waits for a restart
    int at_default;          // the value is the table's default: what the console does
    char from[96];           // where the run's value came from: default, settings.toml:N, MTF_..., command line, menu
} CfgRowState;

// A preset row (CFG_KIND_PRESET): value is the level its rows all show, else CFG_PRESET_CUSTOM; pending_restart while
// one of them waits for a restart; at_default while all are at theirs; from is empty.
void cfg_menu_row_state(CfgStore *s, int row, CfgRowState *out);

// A preset's value when its rows match none of its levels. Offered by cfg_menu_choices only while it is the value;
// setting it does nothing (CFG_SET_SAME). doc: docs/dev/reference/settings.md#presets
#define CFG_PRESET_CUSTOM "custom"

// A row's values: its own choices, then its list's items (the PC's GPUs, controllers); a preset's levels, then Custom
// while it is the value. label: a text key (its own choices, a preset's levels) or NULL with name the item's own name
// (a list's).
typedef struct {
    char value[256], name[128];
    const char *label, *help;
} CfgChoiceItem;
enum { CFG_CHOICES_MAX = 64 };   // room for the values of any row: a longer list is cut there
// Omit unavailable choices, including a preference saved on a different GPU. The row and its dependent
// controls show the default until the capability becomes available. The file keeps the preference.
int cfg_menu_choices(CfgStore *s, int row, CfgChoiceItem *out, int cap);
// 1 when the menu offers value on row now: 0 for a choice whose capability this PC lacks (or has not answered yet).
// doc: docs/dev/reference/settings.md#values-a-pc-may-lack
int cfg_menu_offered(CfgStore *s, int row, const char *value);

typedef enum {
    CFG_SET_DONE,          // changed: saved, and applied now or after a restart as the row says
    CFG_SET_SAME,          // it already was that value: nothing done
    CFG_SET_NO_VALUE,      // a link or a button without a setting
    CFG_SET_BAD_VALUE,     // not one of the row's values (why says which)
    CFG_SET_NO_ROW,
} CfgSetResult;
// A preset row's level sets each row under it, once every one of them accepts its value (else none is set). A value
// the menu does not offer now (cfg_menu_offered) is refused, "[not-offered] ..." in why.
CfgSetResult cfg_menu_set(CfgStore *s, int row, const char *value, char *why, size_t cap);

typedef enum { CFG_RESTORE_ROW, CFG_RESTORE_PAGE, CFG_RESTORE_ALL } CfgRestore;
// Puts rows back to their defaults: one row (index; a preset row: the rows under it), the rows of one page (index,
// those flagged CFG_ROW_NO_RESTORE left alone), or every row (the same). Returns how many rows changed.
int cfg_menu_restore(CfgStore *s, CfgRestore what, int index);

// The rows whose change waits for a restart, in menu order; returns how many.
int cfg_menu_restart_list(CfgStore *s, int *rows, int cap);
// The advanced rows (CFG_ROW_ADVANCED) whose value for this run is not the default, whoever set it; returns how many.
// The bug report's "advanced settings changed" line.
int cfg_menu_advanced_changed(CfgStore *s, int *rows, int cap);
// The rows that say they apply at once (CFG_APPLIES_LIVE) while no module registered an applier for their setting:
// a row is live only when its module applies the change. The self-tests refuse to start with any. Returns how many.
int cfg_menu_live_unwatched(CfgStore *s, int *rows, int cap);
