// The settings table's shape: every option of the runtime (command line, environment) and, for the player's settings,
// their rows in the menu. The data is cfg_table.c, written by tools/settings/gen.py from cfg_table.toml.
// doc: docs/dev/reference/settings.md#the-table
#pragma once

typedef enum { CFG_INT, CFG_BOOL, CFG_STR } CfgType;

// One option: what the command line (--key), the environment (env) and the settings file (key, player settings only)
// set. A default starting with '@' is a path relative to the project folder; in an installation (folders.h) the
// option's installed value, when it has one, is the default instead.
typedef struct {
    const char *key, *env;
    CfgType type;
    const char *def;
    long long min, max;   // CFG_INT and CFG_BOOL: the range the command line and the environment accept
    const char *help;     // --help's line (English)
    int row;              // its row in CfgTable.rows: a player setting; -1: command line and environment only
    // CFG_INT that was a CFG_BOOL: the settings file's true and false read as 1 and 0, and a --key without a number
    // after it as 1, so files and command lines of the earlier version keep their meaning (settings.md#old-types)
    int was_bool;
    // The default in an installation: {data} the folder its files are written under, {program} the executable's;
    // NULL: def holds there too. doc: docs/dev/reference/install-folders.md#the-defaults
    const char *installed;
} CfgOption;

typedef enum {
    CFG_KIND_TOGGLE, CFG_KIND_CHOICE, CFG_KIND_SLIDER, CFG_KIND_BUTTON, CFG_KIND_LINK,
    CFG_KIND_PRESET,   // a row whose value is the rows under it (CfgPreset)
} CfgKind;
typedef enum { CFG_APPLIES_LIVE, CFG_APPLIES_RESTART } CfgApplies;

// A value a row offers. label and help are text keys (assets/strings/<language>.json). needs: CFG_NEEDS(a
// CfgCapability, cfg_hooks.h) when the menu offers the value only while this PC has that capability; 0 (what a choice
// written without it gets) when it is always offered. The settings file and the command line take the value either way:
// the module that reads it falls back where it cannot run. doc: docs/dev/reference/settings.md#values-a-pc-may-lack
typedef struct {
    const char *value, *label, *help;
    int needs;
} CfgChoice;
#define CFG_NEEDS(cap) ((cap) + 1)

typedef enum { CFG_RULE_SETTING, CFG_RULE_CAPABILITY } CfgRuleKind;
// A row is shown while every one of its rules holds. CFG_RULE_SETTING: option's value (the one its row shows) is one
// of values (none of them with negate). CFG_RULE_CAPABILITY: this PC has capability (a CfgCapability, cfg_hooks.h).
typedef struct {
    CfgRuleKind kind;
    int option;
    const char *const *values;
    int nvalues, negate;
    int capability;
} CfgRule;

enum {
    CFG_ROW_STRICT = 1,       // the file and the menu accept only the listed choices (the command line keeps its checks)
    CFG_ROW_NO_RESTORE = 2,   // restoring every row, or its page, leaves it alone (restoring the row itself does not)
    CFG_ROW_LAUNCHER = 4,     // in recomplauncher.json's settings
    CFG_ROW_ADVANCED = 8,     // an advanced setting: a run that changed one says so in its bug report
    CFG_ROW_UNDER = 16,       // under the preset row above it in its section: indented, and set by its levels
};

// A preset row's level: the value it gives each row under the preset, in CfgPreset.members' order.
typedef struct {
    const char *value, *label, *help;   // its name (the value the menu sets); text keys
    const char *const *values;
} CfgLevel;

// A preset row (CFG_KIND_PRESET) holds no value: it shows the level whose values its rows all show, else Custom;
// choosing a level sets its rows; restoring it restores them. doc: docs/dev/reference/settings.md#presets
typedef struct {
    const int *members;                       // the rows under it (CfgTable.rows), flagged CFG_ROW_UNDER
    int nmembers;
    const CfgLevel *levels;                   // one of them is every member's default
    int nlevels;
    const char *custom_label, *custom_help;   // the value Custom's text keys
} CfgPreset;

typedef struct {
    const char *id;           // the setting's key, or a link's or button's own id
    int option;               // the option it shows and sets; -1: a link or button without a value
    int page, section, order; // where: CfgTable.pages, .sections; order within the section, increasing
    CfgKind kind;
    CfgApplies applies;
    const CfgChoice *choices;
    int nchoices;
    int list;                 // a CfgList whose items follow the choices (cfg_hooks.h); -1: none
    long long lo, hi, step;   // CFG_KIND_SLIDER
    const char *unit;         // CFG_KIND_SLIDER: a text key, or NULL
    int opens;                // CFG_KIND_LINK: the page it opens; -1 none
    const CfgRule *rules;
    int nrules;
    const char *label, *help; // text keys
    const char *value_default, *value_changed;   // a link with a value: its value's text keys
    unsigned flags;           // CFG_ROW_*
    const CfgPreset *preset;  // CFG_KIND_PRESET: its levels and rows (option is -1)
} CfgRow;

enum { CFG_PAGE_TAB = 1 };
typedef struct {
    const char *id, *label;   // label: a text key
    const char *notice;       // a text key shown at the page's top (the Advanced tab's warning); NULL none
    unsigned flags;           // CFG_PAGE_TAB: a tab of the menu, in table order; else a page a link opens
} CfgPage;

typedef struct {
    const char *id, *label;   // label: a text key; NULL for a page's untitled top
    int page;
} CfgSection;

// An old name of an option: the command line's --key, the environment's env and the settings file's key it had. Each
// old value (from[k]) is read as the value to[k] of the option that replaced it; the new name wins when both are given.
// doc: docs/dev/reference/settings.md#old-names
typedef struct {
    const char *key, *env;
    CfgType type;                       // how the command line reads it (a bool's bare --key is 1)
    int option;                         // the option it is read as
    const char *const *from, *const *to;
    int nvalues;
    const char *help;                   // --help's line (English)
} CfgAlias;

// The rows are in menu order: by page, then section, then order. Sections are by page, in the page's order.
typedef struct {
    const CfgOption *options;
    int noptions;
    const CfgRow *rows;
    int nrows;
    const CfgPage *pages;
    int npages;
    const CfgSection *sections;
    int nsections;
    const CfgAlias *aliases;
    int naliases;
} CfgTable;

extern const CfgTable CFG_TABLE;   // cfg_table.c (generated)
