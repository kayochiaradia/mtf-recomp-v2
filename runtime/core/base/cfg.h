// The runtime's options: one declarative table (cfg.c), read from the command line and the environment.
// doc: docs/dev/reference/build.md#options
#pragma once

// Applies "--key value" / "--key=value" for the table's keys (other arguments are left for the caller) and the
// environment. Bad values warn and fall back to the default. root: the project folder the defaults are relative to.
void cfg_init(int argc, char **argv, const char *root);
long long cfg_int(const char *key);
int cfg_bool(const char *key);
const char *cfg_str(const char *key);
// Sets an option after cfg_init (the self-tests point save-dir at their own folder); a bad value warns and keeps
// the old one, as at start-up. from says who set it, for the log.
void cfg_set(const char *key, const char *value, const char *from);
void cfg_log(void);                   // every option, its value and where the value came from
int cfg_is_option(const char *arg);   // 1 when arg names one of the table's keys ("--timeout", "--timeout=5")
// How many command-line words the option at arg takes with next (NULL at the end): 0 not an option, 1 or 2. A
// boolean takes a following "0" or "1"; another option without "=" takes the next word.
int cfg_option_words(const char *arg, const char *next);
void cfg_print_help(void);
