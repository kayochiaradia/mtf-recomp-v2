// The settings' values: one store over a table, its layers (default, settings file, environment, command line, the
// player's changes) and the settings file it saves the player's settings to. cfg.c holds the run's store; the
// self-tests make their own. doc: docs/dev/reference/settings.md#how-it-works
#pragma once
#include <stddef.h>

#include "cfg_hooks.h"   // also declares CfgStore
#include "cfg_table.h"

// Where a store's values come from besides the table's defaults. env: NULL for the process's environment.
typedef struct {
    int argc;
    char **argv;
    const char *root;   // the project folder '@' defaults are relative to
    const char *(*env)(void *ctx, const char *name);
    void *env_ctx;
    // An installation's folders (folders.h): with data set, an option's installed value is its default, {data} and
    // {program} made these folders. NULL data: the table's defaults (a checkout).
    const char *data, *program;
} CfgSources;

// The defaults, then the environment over them, then the command line over that. Bad values warn and are not taken.
CfgStore *cfg_store_new(const CfgTable *t, const CfgSources *src);
void cfg_store_free(CfgStore *s);
const CfgTable *cfg_store_table(const CfgStore *s);
const char *cfg_store_env(const CfgStore *s, const char *name);   // through the store's environment; NULL when unset

// Reads the settings file at path into the layer under the environment and the command line, and remembers path for
// saving. A missing file is no error. Returns 0 when the file is there but cannot be read, and then never writes it.
// A value its module's check refuses is not used (warned with its line); the appliers of the values that change the
// run's are called.
int cfg_store_load(CfgStore *s, const char *path);
const char *cfg_store_path(const CfgStore *s);   // "" without a settings file

int cfg_store_find(const CfgStore *s, const char *key);   // the option's index; -1
// Whether next (NULL at the end) is the value of a --key given without '=': a bool takes a following "0" or "1", an
// int option that was a bool (CfgOption.was_bool) a following whole number; either one alone reads 1. Any other option
// takes the next word. doc: docs/dev/reference/settings.md#old-types
int cfg_word_is_value(CfgType type, int was_bool, const char *next);
// The old name (CfgAlias) of key's first n characters: its index in t->aliases; -1 when none. doc: settings.md#old-names
int cfg_alias_find(const CfgTable *t, const char *key, size_t n);
// The run's value of option i: never NULL, kept valid while the store lives (a change makes a new string).
const char *cfg_store_get(const CfgStore *s, int i);
long long cfg_store_num(const CfgStore *s, int i);   // that value as a number (CFG_INT, CFG_BOOL)
// The option's default in this run: the table's (its installed value in an installation), made a path.
const char *cfg_store_default(const CfgStore *s, int i);
const char *cfg_store_from(const CfgStore *s, int i, char *out, size_t cap);   // where it came from, for the log
// A value for this run only (the self-tests' folders, a module correcting a value): not saved; the option's appliers
// are called when the value changes, so a module's own copy follows. A bad value warns and keeps the old one.
void cfg_store_override(CfgStore *s, int i, const char *value, const char *from);

// What a player row shows (cfg_menu.h): the value a restart is waiting for, else the run's. 1 when one waits.
int cfg_store_shown(const CfgStore *s, int i, char *out, size_t cap);
// 1 when value is one option i may take from the settings file or the menu; else 0 with why. The table's rules
// (type, range, the listed choices) and then the owner module's checks (cfg_store_check).
int cfg_store_valid(const CfgStore *s, int i, const char *value, char *why, size_t cap);
// The player sets option i (a player setting) to value, already valid: saved (in the file, unless it is the default),
// and for a row that applies live, the run's value too, with its appliers called. Returns 1 when anything changed.
int cfg_store_choose(CfgStore *s, int i, const char *value);
int cfg_store_unsaved(CfgStore *s);   // 1 when the last change could not be written: it holds for this run only

int cfg_store_watch(CfgStore *s, const char *key, CfgApplier fn, void *ctx);
int cfg_store_watchers(CfgStore *s, int i);   // how many appliers option i has
int cfg_store_check(CfgStore *s, const char *key, CfgCheckFn fn, void *ctx);
void cfg_store_capability(CfgStore *s, CfgCapability cap, CfgCapabilityFn fn, void *ctx);
void cfg_store_list(CfgStore *s, CfgList list, CfgListFn fn, void *ctx);
// -1: no hook provided; else what the hook answers now.
int cfg_store_has(CfgStore *s, CfgCapability cap);
// Item i of a list (the hook's answer); 0 past the end or without a hook.
int cfg_store_list_item(CfgStore *s, CfgList list, int i, char *value, size_t vcap, char *name, size_t ncap);
