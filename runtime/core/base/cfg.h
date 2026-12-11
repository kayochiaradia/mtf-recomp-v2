// The run's settings: the options of the one declarative table (cfg_table.toml), read from the command line, the
// environment and, for the player's settings, the settings file. What every module reads.
// doc: docs/dev/reference/settings.md
#pragma once
#include <stddef.h>

#include "folders.h"

typedef struct CfgStore CfgStore;

// Applies "--key value" / "--key=value" for the table's keys (other arguments are left for the caller) and the
// environment. Bad values warn and fall back to the default. f: where the run is (folders.h): the defaults of a
// checkout under its root, or an installation's own (CfgOption.installed).
void cfg_init(int argc, char **argv, const Folders *f);
// Reads the player's settings file (settings.toml in config-dir: cfg_settings_path) under the environment and the
// command line, and saves the player's changes there from then on. Called once the log is open.
void cfg_settings_load(void);
// The settings file of a store: <config-dir>/settings.toml; with config-dir at its default and RECOMPLAUNCHER_DATA set
// (the RecompLauncher's data folder), <RECOMPLAUNCHER_DATA>/config/settings.toml.
void cfg_settings_path(const CfgStore *s, char *out, size_t cap);
CfgStore *cfg_main(void);   // the run's store, for the menu (cfg_menu.h)
// Makes s the run's store and returns the one it was, not freed: the self-tests run a second start's settings in
// this process (a new start reads the file the first one saved). A thread reading meanwhile reads one store or the
// other: the caller keeps both alive.
CfgStore *cfg_main_swap(CfgStore *s);

long long cfg_int(const char *key);
int cfg_bool(const char *key);
const char *cfg_choice(const char *key);   // checked against its player choices, including for command-line overrides
const char *cfg_str(const char *key);   // valid for the whole run
// Sets an option for this run after cfg_init (the self-tests point save-dir at their own folder; a module corrects a
// value it cannot use): not saved; its appliers hear of a change. A bad value warns and keeps the old one. from: who
// set it, for the log.
void cfg_set(const char *key, const char *value, const char *from);
void cfg_log(void);                   // every option, its value and where the value came from
int cfg_is_option(const char *arg);   // 1 when arg names one of the table's keys ("--timeout", "--timeout=5")
// How many command-line words the option at arg takes with next (NULL at the end): 0 not an option, 1 or 2. A
// boolean takes a following "0" or "1", a number that was a boolean a following number (settings.md#old-types);
// another option without "=" takes the next word.
int cfg_option_words(const char *arg, const char *next);
void cfg_print_help(void);
