// The run's settings: one store (cfg_store.c) over the table (cfg_table.c), and the reads every module makes.
// doc: docs/dev/reference/settings.md#precedence
// Precedence, highest first: command line, environment, the player's settings file, default (ARCHITECTURE.md section
// 7). A bad value warns and keeps the default: it never changes meaning silently.
#include "cfg.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cfg_hooks.h"
#include "cfg_store.h"
#include "log.h"

static CfgStore *g;   // the run's store (atomic: cfg_main_swap)
static int g_installed;   // the run's defaults are an installation's (folders.h)

static CfgStore *store(void) { return __atomic_load_n(&g, __ATOMIC_ACQUIRE); }

static int key_of(const char *arg) {
    if (strncmp(arg, "--", 2)) return -1;
    const char *eq = strchr(arg, '=');
    size_t n = eq ? (size_t)(eq - arg - 2) : strlen(arg + 2);
    for (int i = 0; i < CFG_TABLE.noptions; i++)
        if (strlen(CFG_TABLE.options[i].key) == n && !strncmp(CFG_TABLE.options[i].key, arg + 2, n)) return i;
    return -1;
}

// An old name's index in the table's aliases (settings.md#old-names); -1 when arg is none.
static int alias_of(const char *arg) {
    if (strncmp(arg, "--", 2)) return -1;
    const char *eq = strchr(arg, '=');
    return cfg_alias_find(&CFG_TABLE, arg + 2, eq ? (size_t)(eq - arg - 2) : strlen(arg + 2));
}

int cfg_option_words(const char *arg, const char *next) {
    int i = key_of(arg), k = i < 0 ? alias_of(arg) : -1;
    if (i < 0 && k < 0) return 0;
    if (strchr(arg, '=')) return 1;
    CfgType type = i >= 0 ? CFG_TABLE.options[i].type : CFG_TABLE.aliases[k].type;
    return 1 + cfg_word_is_value(type, i >= 0 && CFG_TABLE.options[i].was_bool, next);
}

int cfg_is_option(const char *arg) { return key_of(arg) >= 0 || alias_of(arg) >= 0; }

void cfg_init(int argc, char **argv, const Folders *f) {
    cfg_store_free(store());   // once per process in a run (main.c); the strings read from it end with it
    g_installed = f->situation == FOLDERS_INSTALLED || f->situation == FOLDERS_LAUNCHER;
    CfgSources src = {argc, argv, f->root, NULL, NULL, g_installed ? f->data : NULL, f->program};
    __atomic_store_n(&g, cfg_store_new(&CFG_TABLE, &src), __ATOMIC_RELEASE);
}

CfgStore *cfg_main(void) { return store(); }

CfgStore *cfg_main_swap(CfgStore *s) { return __atomic_exchange_n(&g, s, __ATOMIC_ACQ_REL); }

// doc: docs/dev/reference/settings.md#where-the-file-is
void cfg_settings_path(const CfgStore *s, char *out, size_t cap) {
    int i = cfg_store_find(s, "config-dir");
    char from[96];
    const char *data = cfg_store_env(s, "RECOMPLAUNCHER_DATA");
    if (data && !strcmp(cfg_store_from(s, i, from, sizeof from), "default"))
        snprintf(out, cap, "%s/config/settings.toml", data);
    else snprintf(out, cap, "%s/settings.toml", cfg_store_get(s, i));
}

void cfg_settings_load(void) {
    char path[1200];
    cfg_settings_path(store(), path, sizeof path);
    cfg_store_load(store(), path);
}

static int must(const CfgStore *s, const char *key) {
    int i = s ? cfg_store_find(s, key) : -1;
    if (i < 0) {
        rt_say(s ? "cfg: no option named %s (a bug: add its row to cfg_table.toml)" : "cfg: %s read before cfg_init (a bug)",
               key);
        abort();
    }
    return i;
}

long long cfg_int(const char *key) {
    CfgStore *s = store();
    return cfg_store_num(s, must(s, key));
}

int cfg_bool(const char *key) { return cfg_int(key) != 0; }

const char *cfg_str(const char *key) {
    CfgStore *s = store();
    return cfg_store_get(s, must(s, key));
}

// A startup choice also accepts command-line and environment overrides, whose general parser permits any string.
const char *cfg_choice(const char *key) {
    CfgStore *s = store();
    int i = must(s, key);
    const char *value = cfg_store_get(s, i);
    char why[192];
    if (cfg_store_valid(s, i, value, why, sizeof why)) return value;
    const char *fallback = cfg_store_default(s, i);
    rt_say("cfg: %s=%s: %s; using %s", key, value, why, fallback);
    return fallback;
}

void cfg_set(const char *key, const char *value, const char *from) {
    CfgStore *s = store();
    int i = must(s, key);
    char now[96];
    cfg_store_override(s, i, value, from);
    rt_log("cfg: %s = %s (%s)", key, cfg_store_get(s, i), cfg_store_from(s, i, now, sizeof now));
}

void cfg_log(void) {
    CfgStore *s = store();
    const char *path = cfg_store_path(s);
    if (*path) rt_log("cfg: the player's settings file is %s", path);
    for (int i = 0; i < CFG_TABLE.noptions; i++) {
        char from[96];
        rt_log("cfg: %s = %s (%s)", CFG_TABLE.options[i].key, cfg_store_get(s, i), cfg_store_from(s, i, from, sizeof from));
    }
}

void cfg_print_help(void) {
    for (int i = 0; i < CFG_TABLE.noptions; i++) {
        const CfgOption *o = &CFG_TABLE.options[i];
        const char *def = g_installed && o->installed ? o->installed : o->def;
        printf("  --%-10s %-14s default %-20s %s%s\n", o->key, o->env, def, o->help,
               o->row >= 0 ? " [a player setting: also settings.toml]" : "");
    }
    for (int k = 0; k < CFG_TABLE.naliases; k++) {
        const CfgAlias *a = &CFG_TABLE.aliases[k];
        printf("  --%-10s %-14s old name of --%s: %s\n", a->key, a->env, CFG_TABLE.options[a->option].key, a->help);
    }
}

int cfg_watch(const char *key, CfgApplier fn, void *ctx) { return cfg_store_watch(store(), key, fn, ctx); }
int cfg_check_provide(const char *key, CfgCheckFn fn, void *ctx) { return cfg_store_check(store(), key, fn, ctx); }
void cfg_capability_provide(CfgCapability cap, CfgCapabilityFn fn, void *ctx) { cfg_store_capability(store(), cap, fn, ctx); }
void cfg_list_provide(CfgList list, CfgListFn fn, void *ctx) { cfg_store_list(store(), list, fn, ctx); }
