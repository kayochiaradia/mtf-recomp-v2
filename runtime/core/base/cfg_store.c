// The settings' values over a table: the layers of each option, the settings file read and written, the appliers.
// doc: docs/dev/reference/settings.md#how-it-works
//
// Each option keeps its layers: the default, the settings file's value (the player's, also what the menu sets), the
// environment's, the command line's. The run's value is the highest present: command line, environment, file, default
// (ARCHITECTURE.md section 7). The run's value is an immutable string published with an atomic store, so the modules'
// reads (cfg_int, cfg_str: some on every rumble) take no lock; a change makes a new string and the old one is freed
// with the store (the run's store lives as long as the process; a player changes a setting a few times a run).
//
// Locking: s->lock guards the layers, the kept lines, the hooks and the file's writes. It is taken after no other
// runtime lock; under it only the log's leaf lock is taken. Hooks (appliers, checks, capabilities, lists) are called
// with it released.
#include "cfg_store.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cfg_file.h"
#include "dispatch.h"
#include "log.h"
#include "platform/platform.h"

#define MAX_WATCH 96
#define MAX_CHECK 16
#define MAX_FILE (1u << 20)   // a settings file is a few hundred bytes; past this it is not one

typedef struct {
    const char *value;   // the run's value (atomic pointer to an immutable string)
    long long num;       // the run's value as a number (atomic)
    char from[96];
    char *def, *env, *cmd, *saved;   // the layers; NULL when absent (def never is)
    char saved_from[96];
    int chosen;          // the player set it in this run (a restart row's change then waits for the restart)
    const char *env_from;   // the environment variable of env when an old name's (CfgAlias), else NULL: the option's
} Slot;

typedef struct {
    char *table, *raw;   // the line as written, under [table] ("" at the top)
    int header;          // the [table] line itself
} Kept;

struct CfgStore {
    const CfgTable *t;
    PlatMutex lock;
    Slot *slot;
    char path[1024];
    int fxaa_arg_last;   // when both AA methods are enabled on the command line, its last switch wins
    int unsaved;         // the last save failed (the menu says so)
    int no_write;        // the file is there but could not be read: it is not replaced this run
    Kept *kept;
    int nkept, capkept;
    struct { int option; CfgApplier fn; void *ctx; } watch[MAX_WATCH];
    int nwatch;
    struct { int option; CfgCheckFn fn; void *ctx; } check[MAX_CHECK];
    int ncheck;
    struct { CfgCapabilityFn fn; void *ctx; } cap[CFG_CAP_COUNT];
    struct { CfgListFn fn; void *ctx; } list[CFG_LIST_COUNT];
    const char *(*env)(void *ctx, const char *name);
    void *env_ctx;
    char **old;          // values replaced in the run: freed with the store
    int nold, capold;
};

static char *dup(const char *s) {
    size_t n = strlen(s) + 1;
    char *p = malloc(n);
    if (!p) rt_fatal("cfg: out of memory");
    return memcpy(p, s, n);
}

static void replace(char **slot, const char *v) {
    free(*slot);
    *slot = v ? dup(v) : NULL;
}

static int same(const char *a, const char *b) { return a == b || (a && b && !strcmp(a, b)); }

static void publish(CfgStore *s, Slot *sl, const char *v, const char *from) {
    char *nv = dup(v);
    const char *prev = __atomic_load_n(&sl->value, __ATOMIC_ACQUIRE);
    if (prev) {
        if (s->nold == s->capold) {
            int cap = s->capold ? s->capold * 2 : 16;
            char **p = realloc(s->old, (size_t)cap * sizeof *p);
            if (!p) rt_fatal("cfg: out of memory");
            s->old = p, s->capold = cap;
        }
        s->old[s->nold++] = (char *)prev;
    }
    __atomic_store_n(&sl->num, strtoll(nv, NULL, 0), __ATOMIC_RELAXED);
    __atomic_store_n(&sl->value, nv, __ATOMIC_RELEASE);
    snprintf(sl->from, sizeof sl->from, "%s", from);
}

// The value the layers give, and where from.
static const char *layered(const Slot *sl, const char **from) {
    if (sl->cmd) return *from = "command line", sl->cmd;
    if (sl->env) return *from = "env", sl->env;
    if (sl->saved) return *from = sl->saved_from, sl->saved;
    return *from = "default", sl->def;
}

// The command line's and the environment's check, as before the settings file existed: a number in range (any base
// strtoll reads), or a string that is not empty.
static int arg_valid(const CfgOption *o, const char *v) {
    if (o->type == CFG_STR) return v[0] != 0;
    char *end;
    long long n = strtoll(v, &end, 0);
    return *v && !*end && n >= o->min && n <= o->max;
}

// doc: docs/dev/reference/settings.md#old-types
int cfg_word_is_value(CfgType type, int was_bool, const char *next) {
    if (!next) return 0;
    if (type == CFG_BOOL) return !strcmp(next, "0") || !strcmp(next, "1");
    if (was_bool) {
        char *end;
        (void)strtoll(next, &end, 0);
        return *next && !*end;
    }
    return 1;
}

static const char *env_of(const CfgStore *s, const char *name) {
    return s->env ? s->env(s->env_ctx, name) : getenv(name);
}

const char *cfg_store_env(const CfgStore *s, const char *name) {
    const char *e = env_of(s, name);
    return e && *e ? e : NULL;
}

static int key_index(const CfgTable *t, const char *key, size_t n) {
    for (int i = 0; i < t->noptions; i++)
        if (strlen(t->options[i].key) == n && !strncmp(t->options[i].key, key, n)) return i;
    return -1;
}

// ---- old names (CfgAlias). doc: docs/dev/reference/settings.md#old-names

int cfg_alias_find(const CfgTable *t, const char *key, size_t n) {
    for (int k = 0; k < t->naliases; k++)
        if (strlen(t->aliases[k].key) == n && !strncmp(t->aliases[k].key, key, n)) return k;
    return -1;
}

// The value of the alias's option an old value is read as; NULL when it is none of the alias's values. A bool's old
// value is any number the command line reads as 0 or 1.
static const char *alias_value(const CfgAlias *a, const char *old) {
    char norm[4];
    if (a->type == CFG_BOOL) {
        char *end;
        long long n = strtoll(old, &end, 0);
        if (!*old || *end || (n != 0 && n != 1)) return NULL;
        snprintf(norm, sizeof norm, "%lld", n);
        old = norm;
    }
    for (int k = 0; k < a->nvalues; k++)
        if (!strcmp(a->from[k], old)) return a->to[k];
    return NULL;
}

// An old name given on the command line (cmd) or in the environment (where: its variable): its value set in that
// layer of the option it is read as, unless the option's own name set that layer.
static void take_alias(CfgStore *s, const CfgAlias *a, const char *v, const char *where, int cmd) {
    const CfgOption *o = &s->t->options[a->option];
    Slot *sl = &s->slot[a->option];
    const char *to = alias_value(a, v);
    char **layer = cmd ? &sl->cmd : &sl->env;
    if (!to) {
        rt_say("cfg: %s=\"%s\" from %s (the old name of %s) is not one of its values; not used", a->key, v, where,
               o->key);
    } else if (*layer) {
        rt_say("cfg: %s from %s is the old name of %s, which is given there too: %s = %s is used", a->key, where, o->key,
               o->key, *layer);
    } else {
        replace(layer, to);
        if (!cmd) sl->env_from = a->env;
        rt_say("cfg: %s=%s from %s is the old name of %s: read as %s = %s (give %s%s instead)", a->key, v, where,
               o->key, o->key, to, cmd ? "--" : "", cmd ? o->key : o->env);
    }
}

// An installed default with its {data} and {program} made the folders.
static void installed_value(const char *v, const CfgSources *src, char *out, size_t cap) {
    size_t n = 0;
    out[0] = 0;
    while (*v && n + 1 < cap) {
        const char *with = !strncmp(v, "{data}", 6) ? src->data : !strncmp(v, "{program}", 9) ? src->program : NULL;
        if (with) {
            n += (size_t)snprintf(out + n, cap - n, "%s", with);
            if (n >= cap) n = cap - 1;
            v += v[1] == 'd' ? 6 : 9;
        } else {
            out[n++] = *v++;
            out[n] = 0;
        }
    }
}

static int smaa_on(const char *value) {
    return !strcmp(value, "low") || !strcmp(value, "medium") || !strcmp(value, "high");
}

// Legacy files could select both filters. Respect command line > environment > file > default.
// Tied command-line arguments follow their order. A legacy file with both enabled uses the explicit SMAA preset.
static void resolve_aa(CfgStore *s) {
    int f = cfg_store_find(s, "fxaa"), m = cfg_store_find(s, "smaa");
    if (f < 0 || m < 0) return;
    Slot *fxaa = &s->slot[f], *smaa = &s->slot[m];
    const char *from;
    if (!strtoll(layered(fxaa, &from), NULL, 0) || !smaa_on(layered(smaa, &from))) return;
    int fp = fxaa->cmd ? 3 : fxaa->env ? 2 : fxaa->saved ? 1 : 0;
    int mp = smaa->cmd ? 3 : smaa->env ? 2 : smaa->saved ? 1 : 0;
    int use_fxaa = fp > mp || (fp == 3 && mp == 3 && s->fxaa_arg_last);
    Slot *loser = use_fxaa ? smaa : fxaa;
    const char *off = use_fxaa ? "off" : "0";
    publish(s, loser, off, use_fxaa ? "fxaa" : "smaa");
    if (fp <= 1 && mp <= 1) {
        replace(&loser->saved, strcmp(off, loser->def) ? off : NULL);
        snprintf(loser->saved_from, sizeof loser->saved_from, "anti-aliasing");
    }
}

CfgStore *cfg_store_new(const CfgTable *t, const CfgSources *src) {
    CfgStore *s = calloc(1, sizeof *s);
    if (!s || !(s->slot = calloc((size_t)t->noptions, sizeof *s->slot))) rt_fatal("cfg: out of memory");
    s->t = t;
    s->env = src->env, s->env_ctx = src->env_ctx;
    for (int i = 0; i < t->noptions; i++) {
        const CfgOption *o = &t->options[i];
        Slot *sl = &s->slot[i];
        char d[1200];
        if (src->data && o->installed) installed_value(o->installed, src, d, sizeof d);
        else if (o->def[0] == '@') snprintf(d, sizeof d, "%s/%s", src->root ? src->root : ".", o->def + 1);
        else snprintf(d, sizeof d, "%s", o->def);
        sl->def = dup(d);
        const char *e = cfg_store_env(s, o->env);
        if (e) {
            if (arg_valid(o, e)) sl->env = dup(e);
            else rt_say("cfg: %s=\"%s\" from %s is not valid (%s); keeping %s", o->key, e, o->env,
                        o->type == CFG_STR ? "empty" : "out of range or not a number", sl->def);
        }
    }
    for (int k = 0; k < t->naliases; k++) {
        const char *e = cfg_store_env(s, t->aliases[k].env);
        if (e) take_alias(s, &t->aliases[k], e, t->aliases[k].env, 0);
    }
    const char **old = calloc((size_t)t->naliases + 1, sizeof *old);   // each old name's command-line value, the last
    if (!old) rt_fatal("cfg: out of memory");
    for (int a = 1; a < src->argc; a++) {
        const char *arg = src->argv[a];
        if (strncmp(arg, "--", 2)) continue;
        const char *eq = strchr(arg, '=');
        size_t n = eq ? (size_t)(eq - arg - 2) : strlen(arg + 2);
        int i = key_index(t, arg + 2, n), k = i < 0 ? cfg_alias_find(t, arg + 2, n) : -1;
        if (k >= 0) {   // an old name: read after the new names, which win
            const char *next = a + 1 < src->argc ? src->argv[a + 1] : NULL;
            int bit = next && (!strcmp(next, "0") || !strcmp(next, "1"));
            if (eq) old[k] = eq + 1;
            else if (t->aliases[k].type == CFG_BOOL) old[k] = bit ? src->argv[++a] : "1";
            else if (next) old[k] = src->argv[++a];
            continue;
        }
        if (i < 0) continue;
        const CfgOption *o = &t->options[i];
        const char *v = NULL, *next = a + 1 < src->argc ? src->argv[a + 1] : NULL;
        if (eq) v = eq + 1;
        else if (cfg_word_is_value(o->type, o->was_bool, next)) v = src->argv[++a];
        else if (o->type == CFG_BOOL || o->was_bool) v = "1";
        if (!v) continue;
        Slot *sl = &s->slot[i];
        const char *from, *keep = layered(sl, &from);
        if (arg_valid(o, v)) {
            replace(&sl->cmd, v);
            if (!strcmp(o->key, "fxaa")) s->fxaa_arg_last = 1;
            else if (!strcmp(o->key, "smaa")) s->fxaa_arg_last = 0;
        }
        else rt_say("cfg: %s=\"%s\" from command line is not valid (%s); keeping %s", o->key, v,
                    o->type == CFG_STR ? "empty" : "out of range or not a number", keep);
    }
    for (int k = 0; k < t->naliases; k++)
        if (old[k]) take_alias(s, &t->aliases[k], old[k], "command line", 1);
    free(old);
    for (int i = 0; i < t->noptions; i++) {
        const Slot *sl = &s->slot[i];
        const char *from, *v = layered(sl, &from);
        publish(s, &s->slot[i], v, !strcmp(from, "env") ? (sl->env_from ? sl->env_from : t->options[i].env) : from);
    }
    resolve_aa(s);
    return s;
}

void cfg_store_free(CfgStore *s) {
    if (!s) return;
    for (int i = 0; i < s->t->noptions; i++) {
        Slot *sl = &s->slot[i];
        free((char *)sl->value), free(sl->def), free(sl->env), free(sl->cmd), free(sl->saved);
    }
    for (int i = 0; i < s->nold; i++) free(s->old[i]);
    for (int i = 0; i < s->nkept; i++) free(s->kept[i].table), free(s->kept[i].raw);
    free(s->old), free(s->kept), free(s->slot), free(s);
}

const CfgTable *cfg_store_table(const CfgStore *s) { return s->t; }
const char *cfg_store_path(const CfgStore *s) { return s->path; }

int cfg_store_find(const CfgStore *s, const char *key) { return key_index(s->t, key, strlen(key)); }

const char *cfg_store_get(const CfgStore *s, int i) { return __atomic_load_n(&s->slot[i].value, __ATOMIC_ACQUIRE); }
long long cfg_store_num(const CfgStore *s, int i) { return __atomic_load_n(&s->slot[i].num, __ATOMIC_RELAXED); }
const char *cfg_store_default(const CfgStore *s, int i) { return s->slot[i].def; }

const char *cfg_store_from(const CfgStore *s, int i, char *out, size_t cap) {
    plat_mutex_lock((PlatMutex *)&s->lock);
    snprintf(out, cap, "%s", s->slot[i].from);
    plat_mutex_unlock((PlatMutex *)&s->lock);
    return out;
}

// The appliers of option i, copied under the lock to be called after it.
typedef struct { CfgApplier fn; void *ctx; } Call;
static int watchers(const CfgStore *s, int i, Call *call) {
    int n = 0;
    for (int w = 0; w < s->nwatch; w++)
        if (s->watch[w].option == i) call[n].fn = s->watch[w].fn, call[n++].ctx = s->watch[w].ctx;
    return n;
}

void cfg_store_override(CfgStore *s, int i, const char *value, const char *from) {
    const CfgOption *o = &s->t->options[i];
    Call call[MAX_WATCH];
    int ncall = 0;
    plat_mutex_lock(&s->lock);
    if (!arg_valid(o, value)) {
        rt_say("cfg: %s=\"%s\" from %s is not valid (%s); keeping %s", o->key, value, from,
               o->type == CFG_STR ? "empty" : "out of range or not a number", s->slot[i].value);
    } else {
        // The module's own copy follows the run's value: its appliers hear of a change, whoever makes it.
        if (strcmp(value, s->slot[i].value)) ncall = watchers(s, i, call);
        publish(s, &s->slot[i], value, from);
    }
    const char *now = s->slot[i].value;   // kept until the store is freed
    plat_mutex_unlock(&s->lock);
    for (int c = 0; c < ncall; c++) call[c].fn(call[c].ctx, o->key, now);
}

// ---- values from the settings file and the menu

// The table's rules. doc: docs/dev/reference/settings.md#values-the-file-and-the-menu-accept
static int table_valid(const CfgStore *s, int i, const char *v, char *why, size_t cap) {
    const CfgOption *o = &s->t->options[i];
    const CfgRow *r = o->row >= 0 ? &s->t->rows[o->row] : NULL;
    if (o->type == CFG_BOOL) {
        if (strcmp(v, "0") && strcmp(v, "1")) return snprintf(why, cap, "not true or false"), 0;
        return 1;
    }
    if (o->type == CFG_INT) {
        char *end;
        long long n = strtoll(v, &end, 10);
        if (!*v || *end) return snprintf(why, cap, "not a whole number"), 0;
        if (n < o->min || n > o->max) return snprintf(why, cap, "outside %lld to %lld", o->min, o->max), 0;
        if (r && r->kind == CFG_KIND_SLIDER && (n < r->lo || n > r->hi || (r->step > 0 && (n - r->lo) % r->step)))
            return snprintf(why, cap, "not one of %lld to %lld in steps of %lld", r->lo, r->hi, r->step), 0;
    } else if (!*v) {
        return snprintf(why, cap, "empty"), 0;
    }
    if (r && (r->flags & CFG_ROW_STRICT)) {
        for (int c = 0; c < r->nchoices; c++)
            if (!strcmp(r->choices[c].value, v)) return 1;
        CfgText t = {0};
        cfg_text_add(&t, "not one of ");
        for (int c = 0; c < r->nchoices; c++) {
            if (c) cfg_text_add(&t, ", ");
            cfg_text_add(&t, r->choices[c].value);
        }
        snprintf(why, cap, "%s", t.p ? t.p : "the listed values");
        cfg_text_free(&t);
        return 0;
    }
    return 1;
}

// The owner module's checks of option i, called with the lock released (a check reads other settings: cfg_next).
static int module_valid(const CfgStore *s, int i, const char *v, char *why, size_t cap) {
    struct { CfgCheckFn fn; void *ctx; } c[MAX_CHECK];
    int n = 0;
    plat_mutex_lock((PlatMutex *)&s->lock);
    for (int k = 0; k < s->ncheck; k++)
        if (s->check[k].option == i) c[n].fn = s->check[k].fn, c[n++].ctx = s->check[k].ctx;
    plat_mutex_unlock((PlatMutex *)&s->lock);
    for (int k = 0; k < n; k++)
        if (!c[k].fn(c[k].ctx, s, s->t->options[i].key, v, why, cap)) return 0;
    return 1;
}

int cfg_store_valid(const CfgStore *s, int i, const char *v, char *why, size_t cap) {
    return table_valid(s, i, v, why, cap) && module_valid(s, i, v, why, cap);
}

typedef struct {
    CfgStore *s;
    const char *name;            // the file's name, for the warnings
    int line_of[1024];           // the line each option was read from (0: none); duplicates are reported
} Load;

static void keep_line(CfgStore *s, const char *table, const char *raw, int header) {
    if (s->nkept == s->capkept) {
        int cap = s->capkept ? s->capkept * 2 : 16;
        Kept *p = realloc(s->kept, (size_t)cap * sizeof *p);
        if (!p) rt_fatal("cfg: out of memory");
        s->kept = p, s->capkept = cap;
    }
    s->kept[s->nkept++] = (Kept){dup(table), dup(raw), header};
}

// A line of the file that names an option by its old name: read as the option's value, unless the option's own line
// came before (its own line after it replaces it). The line becomes the new key when the settings are next saved.
static void old_entry(Load *L, const CfgAlias *a, const CfgTomlEntry *e) {
    CfgStore *s = L->s;
    const CfgOption *o = &s->t->options[a->option];
    Slot *sl = &s->slot[a->option];
    int typed = a->type == CFG_BOOL ? e->type == CFG_TOML_BOOL : a->type == CFG_INT ? e->type == CFG_TOML_INT
                                                                                    : e->type == CFG_TOML_STRING;
    const char *to = typed ? alias_value(a, e->text) : NULL;
    int own = a->option < (int)(sizeof L->line_of / sizeof *L->line_of) ? L->line_of[a->option] : 0;
    if (!to) {
        rt_say("cfg: %s:%d: %s (the old name of %s): \"%s\" is not one of its values; not used, and the line is dropped "
               "when the settings are next saved", L->name, e->line, a->key, o->key, e->text);
    } else if (own) {
        rt_say("cfg: %s:%d: %s is the old name of %s, which line %d sets: that line is used, and this one is dropped "
               "when the settings are next saved", L->name, e->line, a->key, o->key, own);
    } else {
        int def = !strcmp(to, sl->def);
        rt_say("cfg: %s:%d: %s: %s is the old name of %s: read as %s = \"%s\"; the line %s when the settings are next "
               "saved", L->name, e->line, e->raw, a->key, o->key, o->key, to,
               def ? "(the default) is dropped" : "is written with the new name");
        replace(&sl->saved, def ? NULL : to);
        snprintf(sl->saved_from, sizeof sl->saved_from, "%s:%d (%s)", L->name, e->line, a->key);
    }
}

static void on_entry(void *ctx, const CfgTomlEntry *e) {
    Load *L = ctx;
    CfgStore *s = L->s;
    int i = *e->table ? -1 : cfg_store_find(s, e->key);
    int k = i < 0 && !*e->table ? cfg_alias_find(s->t, e->key, strlen(e->key)) : -1;
    if (k >= 0) {
        old_entry(L, &s->t->aliases[k], e);
        return;
    }
    if (i < 0) {
        rt_say("cfg: %s:%d: %s%s%s is not a setting of this version: not used, kept in the file", L->name, e->line,
               e->table, *e->table ? "." : "", e->key);
        keep_line(s, e->table, e->raw, 0);
        return;
    }
    const CfgOption *o = &s->t->options[i];
    if (o->row < 0) {
        rt_say("cfg: %s:%d: %s is not a player setting (the command line or %s sets it): not used, kept in the file",
               L->name, e->line, e->key, o->env);
        keep_line(s, "", e->raw, 0);
        return;
    }
    char why[256] = "";
    int typed = o->type == CFG_BOOL ? e->type == CFG_TOML_BOOL : o->type == CFG_INT ? e->type == CFG_TOML_INT
                                                                                    : e->type == CFG_TOML_STRING;
    if (!typed && o->was_bool && e->type == CFG_TOML_BOOL) {   // written when the option was a bool: 1 or 0
        typed = 1;   // doc: docs/dev/reference/settings.md#old-types
        rt_say("cfg: %s:%d: %s: %s was on or off before it took a number: read as %s, written so when the settings "
               "are next saved", L->name, e->line, e->raw, o->key, e->text);
    }
    if (!typed) snprintf(why, sizeof why, "%s", o->type == CFG_BOOL ? "write true or false"
                                              : o->type == CFG_INT   ? "write a whole number, without quotes"
                                                                     : "write it in quotes");
    if (!typed || !table_valid(s, i, e->text, why, sizeof why)) {
        rt_say("cfg: %s:%d: %s: \"%s\" is not valid (%s); the default is used, and the line is dropped when the "
               "settings are next saved", L->name, e->line, o->key, e->text, why);
        return;
    }
    if (i < (int)(sizeof L->line_of / sizeof *L->line_of)) {
        if (L->line_of[i])
            rt_say("cfg: %s:%d: %s is set again (first on line %d): line %d is used", L->name, e->line, o->key,
                   L->line_of[i], e->line);
        L->line_of[i] = e->line;
    }
    Slot *sl = &s->slot[i];
    replace(&sl->saved, e->text);
    snprintf(sl->saved_from, sizeof sl->saved_from, "%s:%d", L->name, e->line);
}

static void on_table(void *ctx, int line, const char *name, const char *raw) {
    (void)line, (void)name;
    Load *L = ctx;
    keep_line(L->s, name, raw, 1);
}

static void on_bad(void *ctx, int line, const char *table, const char *raw, const char *why) {
    Load *L = ctx;
    rt_say("cfg: %s:%d: not understood (%s): not used, kept in the file as written", L->name, line, why);
    keep_line(L->s, table, raw, 0);
}

static const char *base_name(const char *path) {
    const char *a = strrchr(path, '/'), *b = strrchr(path, '\\');
    return (b > a ? b : a) ? (b > a ? b : a) + 1 : path;
}

// doc: docs/dev/reference/settings.md#precedence
int cfg_store_load(CfgStore *s, const char *path) {
    snprintf(s->path, sizeof s->path, "%s", path);
    int kind = plat_path_kind(path);
    if (kind == 0) return 1;
    uint64_t n = 0;
    char *text = kind == 1 ? (char *)plat_file_read(path, &n) : NULL;
    if (!text || n > MAX_FILE) {
        rt_say("cfg: %s cannot be read as a settings file (%s): the defaults are used, and the file is not changed "
               "in this run", path, !text ? (kind == 2 ? "a folder" : "a read error") : "larger than 1 MiB");
        free(text);
        s->no_write = 1;
        return 0;
    }
    Load L = {.s = s, .name = base_name(path)};
    CfgTomlSink sink = {on_entry, on_table, on_bad, &L};
    int count = s->t->noptions;
    const char **was = malloc((size_t)count * sizeof *was);   // the run's values before: old strings stay valid
    if (!was) rt_fatal("cfg: out of memory");
    plat_mutex_lock(&s->lock);
    for (int i = 0; i < count; i++) was[i] = s->slot[i].value;
    cfg_toml_parse(text, (size_t)n, &sink);
    for (int i = 0; i < count; i++) {
        const char *from, *v = layered(&s->slot[i], &from);
        if (v == s->slot[i].saved) publish(s, &s->slot[i], v, from);
    }
    plat_mutex_unlock(&s->lock);
    free(text);
    // The owner modules' checks of the values the file gives this run, one at a time in the table's order, each
    // against those before it (the later ones held at their defaults meanwhile): of two players naming one
    // controller, the second is refused, and the start that follows is not refused for it.
    unsigned char *held = calloc((size_t)count, 1);
    if (!held) rt_fatal("cfg: out of memory");
    plat_mutex_lock(&s->lock);
    for (int i = 0; i < count; i++) {
        Slot *sl = &s->slot[i];
        for (int k = 0; k < s->ncheck && sl->saved && !sl->cmd && !sl->env; k++) held[i] |= s->check[k].option == i;
        if (held[i]) publish(s, sl, sl->def, "default");
    }
    plat_mutex_unlock(&s->lock);
    for (int i = 0; i < count; i++) {
        if (!held[i]) continue;
        Slot *sl = &s->slot[i];
        char v[1100], why[256] = "";
        plat_mutex_lock(&s->lock);
        snprintf(v, sizeof v, "%s", sl->saved);
        plat_mutex_unlock(&s->lock);
        int ok = module_valid(s, i, v, why, sizeof why);
        plat_mutex_lock(&s->lock);
        if (ok) {
            publish(s, sl, sl->saved, sl->saved_from);
        } else {
            rt_say("cfg: %s: %s: \"%s\" is refused (%s); the default is used, and the line is dropped when the "
                   "settings are next saved", sl->saved_from, s->t->options[i].key, v, why);
            replace(&sl->saved, NULL);
        }
        plat_mutex_unlock(&s->lock);
    }
    free(held);
    plat_mutex_lock(&s->lock);
    resolve_aa(s);
    plat_mutex_unlock(&s->lock);
    // The modules' copies follow the values the file changed.
    for (int i = 0; i < count; i++) {
        Call call[MAX_WATCH];
        plat_mutex_lock(&s->lock);
        int ncall = strcmp(was[i], s->slot[i].value) ? watchers(s, i, call) : 0;
        const char *now = s->slot[i].value;
        plat_mutex_unlock(&s->lock);
        for (int c = 0; c < ncall; c++) call[c].fn(call[c].ctx, s->t->options[i].key, now);
    }
    free(was);
    return 1;
}

// The file's text: the player's settings that differ from their defaults, in the table's order, then the lines kept.
static void compose(const CfgStore *s, CfgText *t) {
    cfg_text_add(t, "# Mario Tennis Fever recomp: your settings, as changed in the game's menu or the launcher\n"
                    "# (docs/user/settings.md). Only settings changed from the console's own are here. The game\n"
                    "# rewrites this file when a setting changes: comments are not kept.\n");
    for (int i = 0; i < s->t->noptions; i++) {
        const CfgOption *o = &s->t->options[i];
        const char *v = s->slot[i].saved;
        if (!v || o->row < 0) continue;
        if (cfg_toml_bare_key(o->key)) cfg_text_add(t, o->key);
        else cfg_text_add_quoted(t, o->key);
        cfg_text_add(t, " = ");
        if (o->type == CFG_BOOL) cfg_text_add(t, strcmp(v, "0") ? "true" : "false");
        else if (o->type == CFG_INT) cfg_text_add(t, v);
        else cfg_text_add_quoted(t, v);
        cfg_text_add(t, "\n");
    }
    for (int k = 0; k < s->nkept; k++)
        if (!*s->kept[k].table && !s->kept[k].header) cfg_text_add(t, s->kept[k].raw), cfg_text_add(t, "\n");
    for (int h = 0; h < s->nkept; h++) {
        if (!s->kept[h].header) continue;
        int first = 1;
        for (int e = 0; e < h; e++) first &= !(s->kept[e].header && !strcmp(s->kept[e].table, s->kept[h].table));
        if (!first) continue;   // a table named twice: its lines went under the first header
        cfg_text_add(t, "\n"), cfg_text_add(t, s->kept[h].raw), cfg_text_add(t, "\n");
        for (int k = 0; k < s->nkept; k++)
            if (!s->kept[k].header && !strcmp(s->kept[k].table, s->kept[h].table))
                cfg_text_add(t, s->kept[k].raw), cfg_text_add(t, "\n");
    }
}

// Under the lock. doc: docs/dev/reference/settings.md#saving
static void save(CfgStore *s) {
    if (!s->path[0]) return;
    s->unsaved = 1;
    if (s->no_write) {
        rt_say("cfg: %s was not readable at the start: the change is not saved", s->path);
        return;
    }
    char dir[1024];
    snprintf(dir, sizeof dir, "%s", s->path);
    char *cut = (char *)base_name(dir);
    if (cut > dir) {
        cut[-1] = 0;
        if (!plat_mkdir_p(dir)) rt_say("cfg: the folder %s cannot be made: the change is not saved", dir);
    }
    CfgText t = {0};
    compose(s, &t);
    if (t.failed) rt_say("cfg: out of memory writing %s: the change is not saved", s->path);
    else if (!plat_file_replace(s->path, t.p, t.n))
        rt_say("cfg: %s cannot be written (a full disk, or no permission?): the change holds for this run only", s->path);
    else s->unsaved = 0;
    cfg_text_free(&t);
}

// A restart row's change waits when the player chose, in this run, a value the run does not have. Not when the
// command line or the environment set the run's value: the next start given them has it again, and the menu says
// where it came from (cfg_menu_row_state's from).
static int waiting(const CfgStore *s, const Slot *sl, const CfgOption *o) {
    return o->row >= 0 && s->t->rows[o->row].applies == CFG_APPLIES_RESTART && sl->chosen && !sl->cmd && !sl->env &&
           strcmp(sl->saved ? sl->saved : sl->def, sl->value);
}

int cfg_store_shown(const CfgStore *s, int i, char *out, size_t cap) {
    const CfgOption *o = &s->t->options[i];
    plat_mutex_lock((PlatMutex *)&s->lock);
    const Slot *sl = &s->slot[i];
    int waits = waiting(s, sl, o);
    snprintf(out, cap, "%s", waits ? (sl->saved ? sl->saved : sl->def) : sl->value);
    plat_mutex_unlock((PlatMutex *)&s->lock);
    return waits;
}

typedef struct {
    Call calls[MAX_WATCH];
    int count, waits;
    const char *key, *value;
} Change;

static int choose_locked(CfgStore *s, int i, const char *value, Change *change, int *dirty) {
    const CfgOption *o = &s->t->options[i];
    const CfgRow *r = &s->t->rows[o->row];
    Slot *sl = &s->slot[i];
    int waited = waiting(s, sl, o), changed = 0;
    const char *keep = strcmp(value, sl->def) ? value : NULL;
    if (!same(sl->saved, keep)) {
        replace(&sl->saved, keep);
        snprintf(sl->saved_from, sizeof sl->saved_from, "menu");
        *dirty = changed = 1;
    }
    if (r->applies == CFG_APPLIES_LIVE && strcmp(sl->value, value)) {
        publish(s, sl, value, "menu");
        change->count = watchers(s, i, change->calls);
        changed = 1;
    }
    sl->chosen = 1;
    change->key = o->key;
    change->value = value;
    change->waits = waiting(s, sl, o);
    return changed || change->waits != waited;
}

// doc: docs/dev/reference/settings.md#changing-a-setting
int cfg_store_unsaved(CfgStore *s) {
    plat_mutex_lock(&s->lock);
    int unsaved = s->unsaved;
    plat_mutex_unlock(&s->lock);
    return unsaved;
}

int cfg_store_choose(CfgStore *s, int i, const char *value) {
    const CfgOption *o = &s->t->options[i];
    if (o->row < 0) return 0;
    int other = -1;
    const char *off = NULL;
    if (!strcmp(o->key, "fxaa") && strtoll(value, NULL, 0)) other = cfg_store_find(s, "smaa"), off = "off";
    if (!strcmp(o->key, "smaa") && smaa_on(value)) other = cfg_store_find(s, "fxaa"), off = "0";
    Change changes[2] = {0};
    int count = 0, dirty = 0;
    plat_mutex_lock(&s->lock);
    if (other >= 0 && s->t->options[other].row >= 0)
        count += choose_locked(s, other, off, &changes[count], &dirty);
    count += choose_locked(s, i, value, &changes[count], &dirty);
    if (dirty) save(s);
    plat_mutex_unlock(&s->lock);
    for (int n = 0; n < count; n++) {
        Change *c = &changes[n];
        rt_log("cfg: %s = %s (menu)%s", c->key, c->value, c->waits ? ", after a restart" : "");
        for (int k = 0; k < c->count; k++) c->calls[k].fn(c->calls[k].ctx, c->key, c->value);
    }
    return count != 0;
}

// ---- hooks

int cfg_store_watch(CfgStore *s, const char *key, CfgApplier fn, void *ctx) {
    int i = cfg_store_find(s, key), ok = 0;
    plat_mutex_lock(&s->lock);
    for (int w = 0; w < s->nwatch && i >= 0; w++)   // the same applier again: registered once
        ok |= s->watch[w].option == i && s->watch[w].fn == fn && s->watch[w].ctx == ctx;
    if (!ok && i >= 0 && s->nwatch < MAX_WATCH) {
        s->watch[s->nwatch].option = i, s->watch[s->nwatch].fn = fn, s->watch[s->nwatch++].ctx = ctx;
        ok = 1;
    }
    plat_mutex_unlock(&s->lock);
    if (!ok) rt_say("cfg: an applier for %s is not registered (%s)", key, i < 0 ? "no such option" : "the table is full");
    return ok;
}

int cfg_store_check(CfgStore *s, const char *key, CfgCheckFn fn, void *ctx) {
    int i = cfg_store_find(s, key), ok = 0;
    plat_mutex_lock(&s->lock);
    for (int k = 0; k < s->ncheck && i >= 0; k++)   // the same check again: registered once
        ok |= s->check[k].option == i && s->check[k].fn == fn && s->check[k].ctx == ctx;
    if (!ok && i >= 0 && s->ncheck < MAX_CHECK) {
        s->check[s->ncheck].option = i, s->check[s->ncheck].fn = fn, s->check[s->ncheck++].ctx = ctx;
        ok = 1;
    }
    plat_mutex_unlock(&s->lock);
    if (!ok) rt_say("cfg: a check for %s is not registered (%s)", key, i < 0 ? "no such option" : "the table is full");
    return ok;
}

const char *cfg_next(const CfgStore *s, const char *key, char *out, size_t cap) {
    int i = s ? cfg_store_find(s, key) : -1;
    if (i < 0) {
        if (cap) out[0] = 0;
        return out;
    }
    cfg_store_shown(s, i, out, cap);
    return out;
}

int cfg_store_watchers(CfgStore *s, int i) {
    plat_mutex_lock(&s->lock);
    int n = 0;
    for (int w = 0; w < s->nwatch; w++) n += s->watch[w].option == i;
    plat_mutex_unlock(&s->lock);
    return n;
}

void cfg_store_capability(CfgStore *s, CfgCapability cap, CfgCapabilityFn fn, void *ctx) {
    if ((unsigned)cap >= CFG_CAP_COUNT) return;
    plat_mutex_lock(&s->lock);
    s->cap[cap].fn = fn, s->cap[cap].ctx = ctx;
    plat_mutex_unlock(&s->lock);
}

void cfg_store_list(CfgStore *s, CfgList list, CfgListFn fn, void *ctx) {
    if ((unsigned)list >= CFG_LIST_COUNT) return;
    plat_mutex_lock(&s->lock);
    s->list[list].fn = fn, s->list[list].ctx = ctx;
    plat_mutex_unlock(&s->lock);
}

int cfg_store_has(CfgStore *s, CfgCapability cap) {
    if ((unsigned)cap >= CFG_CAP_COUNT) return -1;
    plat_mutex_lock(&s->lock);
    CfgCapabilityFn fn = s->cap[cap].fn;
    void *ctx = s->cap[cap].ctx;
    plat_mutex_unlock(&s->lock);
    return fn ? fn(ctx) != 0 : -1;
}

int cfg_store_list_item(CfgStore *s, CfgList list, int i, char *value, size_t vcap, char *name, size_t ncap) {
    if ((unsigned)list >= CFG_LIST_COUNT) return 0;
    plat_mutex_lock(&s->lock);
    CfgListFn fn = s->list[list].fn;
    void *ctx = s->list[list].ctx;
    plat_mutex_unlock(&s->lock);
    return fn ? fn(ctx, i, value, vcap, name, ncap) : 0;
}
