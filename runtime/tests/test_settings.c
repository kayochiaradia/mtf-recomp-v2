// The settings: the TOML subset, the four sources and their precedence, the file kept and written, the menu's
// interface (rows, states, set, restore, the lists), the appliers, and the run's own table: every live row's module
// changes when the row does, and what one start saves is what the next start's modules read.
// doc: docs/dev/reference/settings.md#how-to-test-it
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app/desktop.h"
#include "base/cfg.h"
#include "base/cfg_facts.h"
#include "base/cfg_file.h"
#include "base/cfg_menu.h"
#include "base/cfg_store.h"
#include "base/log.h"
#include "dispatch.h"
#include "input/input.h"
#include "input/npad.h"
#include "input/pad_hd.h"
#include "input/rumble.h"
#include "kernel/kernel.h"
#include "platform/platform.h"
#include "selftest.h"

// ---- a made-up table: two tabs (main, adv), a page a link opens (sub)
//   main/top: speed (int slider 1..10, live), mode (str a/b/c, strict, restart), a link to sub
//   adv/diag: loud (bool toggle, live, advanced), extra (bool toggle, restart, advanced; shown when mode is b and a
//             gamepad is connected)
//   sub/"":   who (str, auto/none and the controllers' list, restart, left alone by restore)
//   name: an option of the command line and the environment only
enum { O_SPEED, O_MODE, O_LOUD, O_NAME, O_EXTRA, O_WHO };
enum { R_SPEED, R_MODE, R_LINK, R_LOUD, R_EXTRA, R_WHO };
static const CfgOption T_OPTIONS[] = {
    {"speed", "ST_SPEED", CFG_INT, "5", 1, 10, "a number", R_SPEED, 0, NULL},
    {"mode", "ST_MODE", CFG_STR, "a", 0, 0, "a word", R_MODE, 0, NULL},
    {"loud", "ST_LOUD", CFG_BOOL, "1", 0, 1, "a switch", R_LOUD, 0, NULL},
    {"name", "ST_NAME", CFG_STR, "x", 0, 0, "not a player's", -1, 0, NULL},
    {"extra", "ST_EXTRA", CFG_BOOL, "0", 0, 1, "an advanced switch", R_EXTRA, 0, NULL},
    {"who", "ST_WHO", CFG_STR, "auto", 0, 0, "a controller", R_WHO, 0, NULL},
};
static const CfgChoice T_MODE[] = {{"a", "m.a", "m.a.help", 0}, {"b", "m.b", "m.b.help", 0},
                                   {"c", "m.c", "m.c.help", 0}};
static const CfgChoice T_TOGGLE[] = {{"1", "value.on", NULL, 0}, {"0", "value.off", NULL, 0}};
static const CfgChoice T_WHO[] = {{"auto", "w.auto", NULL, 0}, {"none", "w.none", NULL, 0}};
static const char *const T_IS_B[] = {"b"};
static const CfgRule T_EXTRA_RULES[] = {{CFG_RULE_SETTING, O_MODE, T_IS_B, 1, 0, 0},
                                        {CFG_RULE_CAPABILITY, -1, NULL, 0, 0, CFG_CAP_GAMEPAD}};
static const CfgRow T_ROWS[] = {
    {.id = "speed", .option = O_SPEED, .page = 0, .section = 0, .order = 0, .kind = CFG_KIND_SLIDER,
     .applies = CFG_APPLIES_LIVE, .list = -1, .lo = 1, .hi = 10, .step = 1, .opens = -1, .label = "s", .help = "s.h"},
    {.id = "mode", .option = O_MODE, .page = 0, .section = 0, .order = 1, .kind = CFG_KIND_CHOICE,
     .applies = CFG_APPLIES_RESTART, .choices = T_MODE, .nchoices = 3, .list = -1, .opens = -1, .label = "m",
     .help = "m.h", .flags = CFG_ROW_STRICT},
    {.id = "more", .option = -1, .page = 0, .section = 0, .order = 2, .kind = CFG_KIND_LINK, .list = -1, .opens = 2,
     .label = "l", .help = "l.h"},
    {.id = "loud", .option = O_LOUD, .page = 1, .section = 1, .order = 0, .kind = CFG_KIND_TOGGLE,
     .applies = CFG_APPLIES_LIVE, .choices = T_TOGGLE, .nchoices = 2, .list = -1, .opens = -1, .label = "o",
     .help = "o.h", .flags = CFG_ROW_ADVANCED},
    {.id = "extra", .option = O_EXTRA, .page = 1, .section = 1, .order = 1, .kind = CFG_KIND_TOGGLE,
     .applies = CFG_APPLIES_RESTART, .choices = T_TOGGLE, .nchoices = 2, .list = -1, .opens = -1,
     .rules = T_EXTRA_RULES, .nrules = 2, .label = "e", .help = "e.h", .flags = CFG_ROW_ADVANCED},
    {.id = "who", .option = O_WHO, .page = 2, .section = 2, .order = 0, .kind = CFG_KIND_CHOICE,
     .applies = CFG_APPLIES_RESTART, .choices = T_WHO, .nchoices = 2, .list = CFG_LIST_CONTROLLERS, .opens = -1,
     .label = "w", .help = "w.h", .flags = CFG_ROW_NO_RESTORE},
};
static const CfgPage T_PAGES[] = {{"main", "p.main", NULL, CFG_PAGE_TAB},
                                  {"adv", "p.adv", "p.adv.notice", CFG_PAGE_TAB},
                                  {"sub", "p.sub", NULL, 0}};
static const CfgSection T_SECTIONS[] = {{"top", "s.top", 0}, {"diag", "s.diag", 1}, {"", NULL, 2}};
// fast: the old bool switch mode replaced (1 is b, 0 is c), as vsync is present-mode's
static const char *const T_FAST_OLD[] = {"1", "0"}, *const T_FAST_NEW[] = {"b", "c"};
static const CfgAlias T_ALIASES[] = {{"fast", "ST_FAST", CFG_BOOL, O_MODE, T_FAST_OLD, T_FAST_NEW, 2, "old"}};
static const CfgTable T = {T_OPTIONS, 6, T_ROWS, 6, T_PAGES, 3, T_SECTIONS, 3, T_ALIASES, 1};

// ---- a made-up table with a preset (docs/dev/reference/settings.md#presets): look sets detail (choice low/mid/high,
// restart) and filter (toggle, live), the two rows under it; other is a row of the same section it does not set.
// Levels: low (low, off), normal (mid, on: every default), high (high, on).
enum { PO_DETAIL, PO_FILTER, PO_OTHER };
enum { PR_LOOK, PR_DETAIL, PR_FILTER, PR_OTHER };
static const CfgOption P_OPTIONS[] = {
    {"detail", "SP_DETAIL", CFG_STR, "mid", 0, 0, "a level of detail", PR_DETAIL, 0, NULL},
    {"filter", "SP_FILTER", CFG_BOOL, "1", 0, 1, "a switch", PR_FILTER, 0, NULL},
    {"other", "SP_OTHER", CFG_BOOL, "0", 0, 1, "another switch", PR_OTHER, 0, NULL},
};
static const CfgChoice P_DETAIL[] = {{"low", "d.low", NULL, 0}, {"mid", "d.mid", NULL, 0},
                                     {"high", "d.high", NULL, 0}};
static const int P_MEMBERS[] = {PR_DETAIL, PR_FILTER};
static const char *const P_LOW[] = {"low", "0"}, *const P_NORMAL[] = {"mid", "1"}, *const P_HIGH[] = {"high", "1"};
static const CfgLevel P_LEVELS[] = {{"low", "k.low", "k.low.help", P_LOW},
                                    {"normal", "k.normal", "k.normal.help", P_NORMAL},
                                    {"high", "k.high", "k.high.help", P_HIGH}};
static const CfgPreset P_PRESET = {P_MEMBERS, 2, P_LEVELS, 3, "k.custom", "k.custom.help"};
static const CfgRow P_ROWS[] = {
    {.id = "look", .option = -1, .kind = CFG_KIND_PRESET, .applies = CFG_APPLIES_RESTART, .list = -1, .opens = -1,
     .label = "k", .help = "k.h", .preset = &P_PRESET},
    {.id = "detail", .option = PO_DETAIL, .order = 1, .kind = CFG_KIND_CHOICE, .applies = CFG_APPLIES_RESTART,
     .choices = P_DETAIL, .nchoices = 3, .list = -1, .opens = -1, .label = "d", .help = "d.h",
     .flags = CFG_ROW_STRICT | CFG_ROW_UNDER},
    {.id = "filter", .option = PO_FILTER, .order = 2, .kind = CFG_KIND_TOGGLE, .applies = CFG_APPLIES_LIVE,
     .choices = T_TOGGLE, .nchoices = 2, .list = -1, .opens = -1, .label = "f", .help = "f.h", .flags = CFG_ROW_UNDER},
    {.id = "other", .option = PO_OTHER, .order = 3, .kind = CFG_KIND_TOGGLE, .applies = CFG_APPLIES_LIVE,
     .choices = T_TOGGLE, .nchoices = 2, .list = -1, .opens = -1, .label = "o", .help = "o.h"},
};
static const CfgPage P_PAGES[] = {{"main", "p.main", NULL, CFG_PAGE_TAB}};
static const CfgSection P_SECTIONS[] = {{"q", "s.q", 0}};
static const CfgTable P = {P_OPTIONS, 3, P_ROWS, 4, P_PAGES, 1, P_SECTIONS, 1, NULL, 0};

// ---- the environment a test gives: name=value pairs
static const char *const *g_env;
static const char *fake_env(void *ctx, const char *name) {
    (void)ctx;
    for (const char *const *e = g_env; e && *e; e += 2)
        if (!strcmp(e[0], name)) return e[1];
    return NULL;
}

static char g_dir[1100];   // the tests' folder, made by the first test that needs it
static void path_of(const char *name, char *out, size_t cap) {
    if (!g_dir[0] && (!st_folder("settings", g_dir, sizeof g_dir) || !plat_mkdir_p(g_dir)))
        rt_fatal("selftest: the settings tests' folder cannot be made");
    snprintf(out, cap, "%s/%s", g_dir, name);
}

static void write_file(const char *path, const char *text) {
    plat_mkdir_p(g_dir);
    CHECK(plat_file_write(path, text, strlen(text)));
}

static char *read_file(const char *path) {
    uint64_t n = 0;
    char *t = (char *)plat_file_read(path, &n);
    return t ? t : calloc(1, 1);
}

// A store over the made-up table from argv (NULL-terminated, after a program name), env and a settings file (NULL:
// none; text "" or more: written first).
static CfgStore *store_with(const char *const *argv, const char *const *env, const char *file, const char *text) {
    char *args[16] = {"mtf-recomp"};
    int argc = 1;
    for (; argv && *argv && argc < 15; argv++) args[argc++] = (char *)*argv;
    g_env = env;
    char root[1200];
    path_of("root", root, sizeof root);
    CfgSources src = {argc, args, root, fake_env, NULL, NULL, NULL};
    CfgStore *s = cfg_store_new(&T, &src);
    if (file) {
        char path[1200];
        path_of(file, path, sizeof path);
        if (text) write_file(path, text);
        cfg_store_load(s, path);
    }
    return s;
}

static int is(const char *a, const char *b) { return a && b && !strcmp(a, b); }

static void from_of(CfgStore *s, int i, char *out) { cfg_store_from(s, i, out, 96); }

// ---- the TOML subset
typedef struct { int entries, tables, bad, bad_line[16]; char text[16][64], key[16][64], table[16][64]; } Seen;
static void seen_entry(void *ctx, const CfgTomlEntry *e) {
    Seen *s = ctx;
    if (s->entries < 16) {
        snprintf(s->text[s->entries], 64, "%s", e->text);
        snprintf(s->key[s->entries], 64, "%s", e->key);
        snprintf(s->table[s->entries], 64, "%s", e->table);
    }
    s->entries++;
}
static void seen_table(void *ctx, int line, const char *name, const char *raw) {
    (void)line, (void)name, (void)raw;
    ((Seen *)ctx)->tables++;
}
static void seen_bad(void *ctx, int line, const char *table, const char *raw, const char *why) {
    (void)table, (void)raw, (void)why;
    Seen *s = ctx;
    if (s->bad < 16) s->bad_line[s->bad] = line;
    s->bad++;
}

static void t_toml(Cpu *c) {
    (void)c;
    static const char text[] = "\xef\xbb\xbf# a comment\r\n"
                               "a = \"tab\\there \\u00e9\\\"\" # after\r\n"
                               "'b c' = 'C:\\no\\escapes'\n"
                               "\"d\" = -1_000\n"
                               "e = true\n"
                               "\n"
                               "[t]\n"
                               "f = false\n"
                               "g = 1.5\n"            // 9: a float
                               "h = [1, 2]\n"         // 10: an array
                               "i = { j = 1 }\n"      // 11: an inline table
                               "k.l = 1\n"            // 12: a dotted key
                               "[[m]]\n"              // 13: an array of tables
                               "n = \"\"\"x\"\"\"\n"  // 14: a multi-line string
                               "o = 007\n"            // 15: a leading zero
                               "p = \"open\n"         // 16: no closing quote
                               "q = 1 2\n"            // 17: text after the value
                               "r = 99999999999999999999\n";   // 18: too large
    Seen s = {0};
    CfgTomlSink sink = {seen_entry, seen_table, seen_bad, &s};
    cfg_toml_parse(text, sizeof text - 1, &sink);
    CHECK_EQ(s.entries, 5);
    CHECK_EQ(s.tables, 1);
    CHECK(is(s.key[0], "a") && is(s.text[0], "tab\there \xc3\xa9\""));
    CHECK(is(s.key[1], "b c") && is(s.text[1], "C:\\no\\escapes"));
    CHECK(is(s.key[2], "d") && is(s.text[2], "-1000"));
    CHECK(is(s.key[3], "e") && is(s.text[3], "1"));
    CHECK(is(s.key[4], "f") && is(s.text[4], "0") && is(s.table[4], "t"));
    CHECK_EQ(s.bad, 10);
    for (int i = 0; i < 10; i++) CHECK_EQ(s.bad_line[i], 9 + i);
}

// ---- precedence: command line > environment > file > default, each with where it came from
static void t_precedence(Cpu *c) {
    (void)c;
    const char *argv[] = {"--speed", "6", NULL}, *env[] = {"ST_SPEED", "4", NULL};
    const char *file = "speed = 3\n";
    char from[96];
    CfgStore *s = store_with(argv, env, "p1.toml", file);
    CHECK(is(cfg_store_get(s, O_SPEED), "6"));
    from_of(s, O_SPEED, from);
    CHECK(is(from, "command line"));
    cfg_store_free(s);
    s = store_with(NULL, env, "p1.toml", NULL);
    CHECK(is(cfg_store_get(s, O_SPEED), "4"));
    from_of(s, O_SPEED, from);
    CHECK(is(from, "ST_SPEED"));
    cfg_store_free(s);
    s = store_with(NULL, NULL, "p1.toml", NULL);
    CHECK(is(cfg_store_get(s, O_SPEED), "3"));
    CHECK_EQ(cfg_store_num(s, O_SPEED), 3);
    from_of(s, O_SPEED, from);
    CHECK(is(from, "p1.toml:1"));
    cfg_store_free(s);
    s = store_with(NULL, NULL, "p-none.toml", NULL);   // no such file: no error, the default
    CHECK(is(cfg_store_get(s, O_SPEED), "5"));
    from_of(s, O_SPEED, from);
    CHECK(is(from, "default"));
    CHECK(is(cfg_store_get(s, O_NAME), "x"));
    cfg_store_free(s);
    // "--loud" alone is 1, "--loud 0" takes the 0, "--mode=b" the value after '='
    const char *argv2[] = {"--loud", "0", "--mode=b", NULL};
    s = store_with(argv2, NULL, NULL, NULL);
    CHECK(is(cfg_store_get(s, O_LOUD), "0") && is(cfg_store_get(s, O_MODE), "b"));
    cfg_store_free(s);
}

// ---- a bad value in each source warns and leaves the source below
static void t_bad_values(Cpu *c) {
    (void)c;
    const char *argv[] = {"--speed", "99", NULL}, *env[] = {"ST_SPEED", "abc", "ST_MODE", "", NULL};
    CfgStore *s = store_with(argv, env, "b1.toml", "speed = 11\nmode = \"z\"\nloud = 1\n");
    CHECK(is(cfg_store_get(s, O_SPEED), "5"));   // the command line's 99, the environment's abc, the file's 11
    CHECK(is(cfg_store_get(s, O_MODE), "a"));    // the environment's "" and the file's "z" (not a choice)
    CHECK(is(cfg_store_get(s, O_LOUD), "1"));    // a number where true or false belongs
    cfg_store_free(s);
    const char *argv2[] = {"--speed", "0x8", NULL};   // the command line keeps its old reading: any base
    s = store_with(argv2, NULL, "b2.toml", "speed = 2\n");
    CHECK(is(cfg_store_get(s, O_SPEED), "0x8"));
    CHECK_EQ(cfg_store_num(s, O_SPEED), 8);
    cfg_store_free(s);
}

// ---- what one store saves another reads; the file holds only the player's changed settings
static void t_round_trip(Cpu *c) {
    (void)c;
    char path[1200], why[128];
    path_of("r1.toml", path, sizeof path);
    CfgStore *a = store_with(NULL, NULL, "r1.toml", NULL);   // no file yet
    CHECK_EQ(cfg_menu_set(a, R_SPEED, "7", why, sizeof why), CFG_SET_DONE);
    CHECK_EQ(cfg_menu_set(a, R_MODE, "b", why, sizeof why), CFG_SET_DONE);
    CHECK_EQ(cfg_menu_set(a, R_LOUD, "0", why, sizeof why), CFG_SET_DONE);
    char *text = read_file(path);
    CHECK(strstr(text, "\nspeed = 7\n") && strstr(text, "\nmode = \"b\"\n") && strstr(text, "\nloud = false\n"));
    CHECK(!strstr(text, "extra") && !strstr(text, "who") && !strstr(text, "name"));   // at their defaults
    free(text);
    CfgStore *b = store_with(NULL, NULL, "r1.toml", NULL);
    CHECK(is(cfg_store_get(b, O_SPEED), "7") && is(cfg_store_get(b, O_MODE), "b") && is(cfg_store_get(b, O_LOUD), "0"));
    cfg_store_free(a), cfg_store_free(b);
}

// ---- an old name (CfgAlias) on the command line, in the environment and in the file is read as its option's value;
// the new name wins when both are given; a save writes the new name and drops the old line
static void t_old_names(Cpu *c) {
    (void)c;
    char from[96], path[1200], why[128];
    const char *argv[] = {"--fast", "0", NULL}, *bare[] = {"--fast", NULL}, *both[] = {"--fast=0", "--mode", "a", NULL};
    const char *env[] = {"ST_FAST", "1", NULL}, *env_both[] = {"ST_FAST", "1", "ST_MODE", "c", NULL};
    CfgStore *s = store_with(argv, NULL, NULL, NULL);
    CHECK(is(cfg_store_get(s, O_MODE), "c"));
    from_of(s, O_MODE, from);
    CHECK(is(from, "command line"));
    cfg_store_free(s);
    s = store_with(bare, NULL, NULL, NULL);                       // a bool's bare old name is 1
    CHECK(is(cfg_store_get(s, O_MODE), "b"));
    cfg_store_free(s);
    s = store_with(both, NULL, NULL, NULL);                       // the new name wins, whatever the order
    CHECK(is(cfg_store_get(s, O_MODE), "a"));
    cfg_store_free(s);
    s = store_with(NULL, env, NULL, NULL);
    CHECK(is(cfg_store_get(s, O_MODE), "b"));
    from_of(s, O_MODE, from);
    CHECK(is(from, "ST_FAST"));                                   // the variable given, not the new name's
    cfg_store_free(s);
    s = store_with(NULL, env_both, NULL, NULL);
    CHECK(is(cfg_store_get(s, O_MODE), "c"));
    cfg_store_free(s);
    const char *argv_bad[] = {"--fast=7", NULL};                 // not one of its values: the default stays
    s = store_with(argv_bad, NULL, NULL, NULL);
    CHECK(is(cfg_store_get(s, O_MODE), "a"));
    cfg_store_free(s);
    // the run's table: main.c skips an old name's words as an option's (vsync is present-mode's old name)
    CHECK(cfg_is_option("--vsync") && cfg_is_option("--vsync=0") && !cfg_is_option("--vsyncx"));
    CHECK(cfg_option_words("--vsync", "0") == 2 && cfg_option_words("--vsync", "--x") == 1);
    // the file: the old line read, then written under the new name at the next save
    path_of("o1.toml", path, sizeof path);
    s = store_with(NULL, NULL, "o1.toml", "fast = false\nspeed = 4\n");
    CHECK(is(cfg_store_get(s, O_MODE), "c"));
    from_of(s, O_MODE, from);
    CHECK(is(from, "o1.toml:1 (fast)"));
    CHECK_EQ(cfg_menu_set(s, R_SPEED, "6", why, sizeof why), CFG_SET_DONE);
    char *text = read_file(path);
    CHECK(strstr(text, "\nmode = \"c\"\n") && strstr(text, "\nspeed = 6\n") && !strstr(text, "fast"));
    free(text);
    cfg_store_free(s);
    s = store_with(NULL, NULL, "o2.toml", "mode = \"a\"\nfast = false\n");   // its own line first: it wins
    CHECK(is(cfg_store_get(s, O_MODE), "a"));
    cfg_store_free(s);
    s = store_with(NULL, NULL, "o3.toml", "fast = false\nmode = \"b\"\n");   // its own line after: it wins
    CHECK(is(cfg_store_get(s, O_MODE), "b"));
    cfg_store_free(s);
    s = store_with(NULL, NULL, "o4.toml", "fast = 1\n");                    // a number where true or false belongs
    CHECK(is(cfg_store_get(s, O_MODE), "a"));
    cfg_store_free(s);
}

static const char *no_env(void *ctx, const char *name);

// ---- an option that was a bool and takes a number now (the run's vk-pools-lazy, CfgOption.was_bool): an earlier
// version's true and false in the file read as 1 and 0 and are written as numbers at the next save; a bare
// --vk-pools-lazy is 1 and leaves the next option alone. doc: docs/dev/reference/settings.md#old-types
static const char *lazy_from(const char *const *argv, const char *name, const char *text, CfgStore **out) {
    char *args[8] = {"mtf-recomp"}, root[1200], path[1200];
    int argc = 1;
    for (; argv && *argv && argc < 7; argv++) args[argc++] = (char *)*argv;
    path_of("root", root, sizeof root);
    CfgSources src = {argc, args, root, no_env, NULL, NULL, NULL};
    *out = cfg_store_new(&CFG_TABLE, &src);
    if (name) {
        path_of(name, path, sizeof path);
        write_file(path, text);
        cfg_store_load(*out, path);
    }
    return cfg_store_get(*out, cfg_store_find(*out, "vk-pools-lazy"));
}

static void t_old_types(Cpu *c) {
    (void)c;
    char path[1200], why[128];
    CfgStore *s;
    int lazy = cfg_store_find(cfg_main(), "vk-pools-lazy");
    CHECK(lazy >= 0 && CFG_TABLE.options[lazy].type == CFG_INT && CFG_TABLE.options[lazy].was_bool);
    CHECK(is(lazy_from(NULL, "t1.toml", "vk-pools-lazy = false\n", &s), "0"));
    CHECK_EQ(cfg_menu_set(s, cfg_menu_row(s, "vk-mem-trim"), "0", why, sizeof why), CFG_SET_DONE);   // a save
    path_of("t1.toml", path, sizeof path);
    char *text = read_file(path);
    CHECK(strstr(text, "\nvk-pools-lazy = 0\n") && !strstr(text, "vk-pools-lazy = false"));
    free(text);
    cfg_store_free(s);
    // true, a number, one out of range (the default), a string (the default)
    static const char *const FILES[][2] = {{"vk-pools-lazy = true\n", "1"}, {"vk-pools-lazy = 2\n", "2"},
                                           {"vk-pools-lazy = 3\n", "3"}, {"vk-pools-lazy = 4\n", "2"},
                                           {"vk-pools-lazy = \"1\"\n", "2"}};
    for (int k = 0; k < (int)(sizeof FILES / sizeof FILES[0]); k++) {
        char name[32];
        snprintf(name, sizeof name, "t%d.toml", k + 2);
        CHECK(is(lazy_from(NULL, name, FILES[k][0], &s), FILES[k][1]));
        cfg_store_free(s);
    }
    const char *bare[] = {"--vk-pools-lazy", "--vk-mem-trim", "0", NULL}, *two[] = {"--vk-pools-lazy", "2", NULL};
    CHECK(is(lazy_from(bare, NULL, NULL, &s), "1"));
    CHECK(is(cfg_store_get(s, cfg_store_find(s, "vk-mem-trim")), "0"));   // the next option kept its own word
    cfg_store_free(s);
    CHECK(is(lazy_from(two, NULL, NULL, &s), "2"));
    cfg_store_free(s);
    CHECK(cfg_option_words("--vk-pools-lazy", "--x") == 1 && cfg_option_words("--vk-pools-lazy", "2") == 2);
    CHECK(cfg_option_words("--vk-pools-lazy", NULL) == 1 && cfg_option_words("--vk-pools-lazy", "x") == 1);
}

// ---- lines this version does not use are kept, and written back as they were
static void t_unknown_kept(Cpu *c) {
    (void)c;
    char path[1200], why[128];
    path_of("u1.toml", path, sizeof path);
    CfgStore *s = store_with(NULL, NULL, "u1.toml",
                             "# old comment\nfuture = 1\nname = \"y\"\nspeed = 12\nbad line\n[window]\nx = 2\n");
    CHECK(is(cfg_store_get(s, O_NAME), "x"));   // not a player setting: the file does not set it
    CHECK_EQ(cfg_menu_set(s, R_SPEED, "2", why, sizeof why), CFG_SET_DONE);
    char *text = read_file(path);
    CHECK(strstr(text, "\nfuture = 1\n") && strstr(text, "\nname = \"y\"\n") && strstr(text, "\nbad line\n"));
    CHECK(strstr(text, "\n[window]\nx = 2\n"));
    CHECK(strstr(text, "\nspeed = 2\n") && !strstr(text, "speed = 12"));   // a bad value of a known key is dropped
    CHECK(!strstr(text, "old comment"));                                   // comments are not kept
    free(text);
    cfg_store_free(s);
}

// ---- a setting put back to its default leaves the file; a command-line value is never written
static void t_default_and_cmd_not_written(Cpu *c) {
    (void)c;
    char path[1200], why[128];
    path_of("d1.toml", path, sizeof path);
    const char *argv[] = {"--mode", "c", NULL};
    CfgStore *s = store_with(argv, NULL, "d1.toml", "speed = 7\n");
    CHECK(is(cfg_store_get(s, O_MODE), "c"));
    CHECK_EQ(cfg_menu_set(s, R_SPEED, "5", why, sizeof why), CFG_SET_DONE);   // the default
    CHECK_EQ(cfg_menu_set(s, R_LOUD, "0", why, sizeof why), CFG_SET_DONE);    // makes the file be written
    char *text = read_file(path);
    CHECK(!strstr(text, "speed") && !strstr(text, "mode") && strstr(text, "loud = false"));
    free(text);
    CHECK(is(cfg_store_get(s, O_MODE), "c"));
    cfg_store_free(s);
}

// ---- visibility: another setting's value, then a capability a fake hook answers
static int g_has;
static int fake_cap(void *ctx) {
    (void)ctx;
    return g_has;
}

static void t_visibility(Cpu *c) {
    (void)c;
    char why[128];
    CfgStore *s = store_with(NULL, NULL, NULL, NULL);
    CfgRowState st;
    cfg_menu_row_state(s, R_EXTRA, &st);
    CHECK_EQ(st.shown, CFG_HIDDEN_SETTING);   // mode is a
    CHECK_EQ(st.rule, 0);
    CHECK_EQ(st.about, O_MODE);
    CHECK_EQ(cfg_menu_set(s, R_MODE, "b", why, sizeof why), CFG_SET_DONE);   // after a restart; the menu shows b
    cfg_menu_row_state(s, R_EXTRA, &st);
    CHECK_EQ(st.shown, CFG_HIDDEN_CAPABILITY);   // no hook: counted as absent
    CHECK_EQ(st.about, CFG_CAP_GAMEPAD);
    cfg_store_capability(s, CFG_CAP_GAMEPAD, fake_cap, NULL);
    g_has = 0;
    cfg_menu_row_state(s, R_EXTRA, &st);
    CHECK_EQ(st.shown, CFG_HIDDEN_CAPABILITY);
    g_has = 1;
    cfg_menu_row_state(s, R_EXTRA, &st);
    CHECK_EQ(st.shown, CFG_SHOWN);
    CHECK_EQ(st.rule, -1);
    cfg_store_free(s);
}

// ---- appliers: called once per change of the run's value, never for an equal set nor for a restart row's change
static int g_calls;
static char g_last[64];
static void applier(void *ctx, const char *key, const char *value) {
    (void)key;
    (*(int *)ctx)++;
    snprintf(g_last, sizeof g_last, "%s", value);
}

static void t_appliers(Cpu *c) {
    (void)c;
    char why[128];
    int mode_calls = 0;
    g_calls = 0;
    CfgStore *s = store_with(NULL, NULL, NULL, NULL);
    int unwatched[4];
    CHECK_EQ(cfg_menu_live_unwatched(s, unwatched, 4), 2);   // speed and loud say live: the start check refuses
    CHECK(cfg_store_watch(s, "speed", applier, &g_calls));
    CHECK_EQ(cfg_menu_live_unwatched(s, unwatched, 4), 1);
    CHECK_EQ(unwatched[0], R_LOUD);
    CHECK(cfg_store_watch(s, "speed", applier, &g_calls));   // the same one again: still one
    CHECK_EQ(cfg_store_watchers(s, O_SPEED), 1);
    CHECK(cfg_store_watch(s, "mode", applier, &mode_calls));
    CHECK(!cfg_store_watch(s, "nothing", applier, &g_calls));
    CHECK_EQ(cfg_menu_set(s, R_SPEED, "7", why, sizeof why), CFG_SET_DONE);
    CHECK_EQ(g_calls, 1);
    CHECK(is(g_last, "7") && is(cfg_store_get(s, O_SPEED), "7"));
    CHECK_EQ(cfg_menu_set(s, R_SPEED, "7", why, sizeof why), CFG_SET_SAME);
    CHECK_EQ(g_calls, 1);
    CHECK_EQ(cfg_menu_set(s, R_MODE, "b", why, sizeof why), CFG_SET_DONE);   // restart: saved, not applied
    CHECK_EQ(mode_calls, 0);
    CHECK(is(cfg_store_get(s, O_MODE), "a"));
    cfg_store_override(s, O_SPEED, "8", "test");   // a module's correction: the copies follow
    CHECK_EQ(g_calls, 2);
    cfg_store_override(s, O_SPEED, "8", "test");
    CHECK_EQ(g_calls, 2);
    CHECK_EQ(cfg_menu_restore(s, CFG_RESTORE_ROW, R_SPEED), 1);
    CHECK_EQ(g_calls, 3);
    CHECK(is(g_last, "5"));
    cfg_store_free(s);
}

// ---- an owner module's check: it reads another setting as the next start will have it; the file's values pass it
static int g_checks;
static int check_who(void *ctx, const CfgStore *s, const char *key, const char *value, char *why, size_t cap) {
    (void)ctx, (void)key;
    g_checks++;
    char mode[64];
    if (!strcmp(value, "pad-1") && is(cfg_next(s, "mode", mode, sizeof mode), "c"))
        return snprintf(why, cap, "pad-1 is not for mode c"), 0;
    return 1;
}

static void t_checks(Cpu *c) {
    (void)c;
    char why[128], from[96];
    g_checks = 0, g_calls = 0;
    CfgStore *s = store_with(NULL, NULL, NULL, NULL);
    CHECK(cfg_store_check(s, "who", check_who, NULL));
    CHECK(cfg_store_check(s, "who", check_who, NULL));   // once
    CHECK(!cfg_store_check(s, "nothing", check_who, NULL));
    CHECK_EQ(cfg_menu_set(s, R_WHO, "pad-1", why, sizeof why), CFG_SET_DONE);
    CHECK_EQ(g_checks, 1);
    CHECK_EQ(cfg_menu_set(s, R_MODE, "c", why, sizeof why), CFG_SET_DONE);   // waits for the restart: next start's c
    CHECK_EQ(cfg_menu_set(s, R_WHO, "pad-1", why, sizeof why), CFG_SET_BAD_VALUE);
    CHECK(is(why, "pad-1 is not for mode c"));
    CHECK_EQ(cfg_menu_set(s, R_WHO, "x", why, sizeof why), CFG_SET_DONE);
    cfg_store_free(s);
    // a file: the checks and the appliers registered first, as main.c does; a value refused falls to the default
    s = store_with(NULL, NULL, NULL, NULL);
    CHECK(cfg_store_check(s, "who", check_who, NULL));
    CHECK(cfg_store_watch(s, "speed", applier, &g_calls));
    CHECK(cfg_store_watch(s, "loud", applier, &g_calls));
    char path[1200];
    path_of("c1.toml", path, sizeof path);
    write_file(path, "mode = \"c\"\nwho = \"pad-1\"\nspeed = 3\nloud = true\n");
    CHECK(cfg_store_load(s, path));
    CHECK(is(cfg_store_get(s, O_MODE), "c") && is(cfg_store_get(s, O_WHO), "auto"));
    CHECK(is(cfg_store_from(s, O_WHO, from, sizeof from), "default"));
    CHECK_EQ(g_calls, 1);   // speed's 3; loud's true is the value it had
    CHECK(is(g_last, "3"));
    cfg_store_free(s);
}

// ---- restore one row, one tab (with the pages its links open), everything; rows marked to stay, stay
static void t_restore(Cpu *c) {
    (void)c;
    char why[128];
    const char *argv[] = {"--extra", NULL};
    CfgStore *s = store_with(NULL, NULL, NULL, NULL);
    CHECK_EQ(cfg_menu_set(s, R_SPEED, "7", why, sizeof why), CFG_SET_DONE);
    CHECK_EQ(cfg_menu_set(s, R_MODE, "b", why, sizeof why), CFG_SET_DONE);
    CHECK_EQ(cfg_menu_set(s, R_LOUD, "0", why, sizeof why), CFG_SET_DONE);
    CHECK_EQ(cfg_menu_set(s, R_EXTRA, "1", why, sizeof why), CFG_SET_DONE);
    CHECK_EQ(cfg_menu_set(s, R_WHO, "pad-1", why, sizeof why), CFG_SET_DONE);   // a controller's identity: open row
    CfgRowState st;
    CHECK_EQ(cfg_menu_restore(s, CFG_RESTORE_ROW, R_SPEED), 1);
    cfg_menu_row_state(s, R_SPEED, &st);
    CHECK(is(st.value, "5") && st.at_default);
    CHECK_EQ(cfg_menu_restore(s, CFG_RESTORE_PAGE, 1), 2);   // adv: loud and extra
    cfg_menu_row_state(s, R_LOUD, &st);
    CHECK(is(st.value, "1"));
    cfg_menu_row_state(s, R_MODE, &st);
    CHECK(is(st.value, "b"));   // main's: untouched
    CHECK_EQ(cfg_menu_restore(s, CFG_RESTORE_PAGE, 0), 1);   // main and sub (its link): mode; who stays
    cfg_menu_row_state(s, R_WHO, &st);
    CHECK(is(st.value, "pad-1"));
    CHECK_EQ(cfg_menu_set(s, R_MODE, "c", why, sizeof why), CFG_SET_DONE);
    CHECK_EQ(cfg_menu_restore(s, CFG_RESTORE_ALL, 0), 1);
    cfg_menu_row_state(s, R_WHO, &st);
    CHECK(is(st.value, "pad-1"));
    CHECK_EQ(cfg_menu_restore(s, CFG_RESTORE_ROW, R_WHO), 1);   // the row itself: back to auto
    cfg_menu_row_state(s, R_WHO, &st);
    CHECK(is(st.value, "auto"));
    CHECK_EQ(cfg_menu_restore(s, CFG_RESTORE_ALL, 0), 0);   // nothing left to change
    cfg_store_free(s);
    s = store_with(argv, NULL, NULL, NULL);   // --extra: the run's value stays the command line's
    CHECK_EQ(cfg_menu_restore(s, CFG_RESTORE_ALL, 0), 0);
    CHECK(is(cfg_store_get(s, O_EXTRA), "1"));
    cfg_store_free(s);
}

// ---- the restart list, and the changed advanced rows for the bug report
static void t_lists(Cpu *c) {
    (void)c;
    char why[128];
    int rows[8];
    CfgStore *s = store_with(NULL, NULL, NULL, NULL);
    CHECK_EQ(cfg_menu_restart_list(s, rows, 8), 0);
    CHECK_EQ(cfg_menu_set(s, R_SPEED, "9", why, sizeof why), CFG_SET_DONE);   // live: no restart
    CHECK_EQ(cfg_menu_set(s, R_MODE, "c", why, sizeof why), CFG_SET_DONE);
    CHECK_EQ(cfg_menu_set(s, R_EXTRA, "1", why, sizeof why), CFG_SET_DONE);
    CHECK_EQ(cfg_menu_restart_list(s, rows, 8), 2);
    CHECK(rows[0] == R_MODE && rows[1] == R_EXTRA);
    CfgRowState st;
    cfg_menu_row_state(s, R_MODE, &st);
    CHECK(st.pending_restart && is(st.value, "c") && is(st.value_text, "m.c") && !st.at_default);
    CHECK(is(cfg_store_get(s, O_MODE), "a"));
    CHECK_EQ(cfg_menu_set(s, R_MODE, "a", why, sizeof why), CFG_SET_DONE);   // back as the run has it: nothing waits
    CHECK_EQ(cfg_menu_restart_list(s, rows, 8), 1);
    CHECK_EQ(rows[0], R_EXTRA);
    CHECK_EQ(cfg_menu_advanced_changed(s, rows, 8), 0);   // extra waits for the restart: this run's is the default
    CHECK_EQ(cfg_menu_set(s, R_LOUD, "0", why, sizeof why), CFG_SET_DONE);
    CHECK_EQ(cfg_menu_advanced_changed(s, rows, 8), 1);
    CHECK_EQ(rows[0], R_LOUD);
    cfg_store_free(s);
    const char *argv[] = {"--extra", "1", "--mode", "c", NULL};   // whoever changed it: the command line too
    s = store_with(argv, NULL, NULL, NULL);
    CHECK_EQ(cfg_menu_advanced_changed(s, rows, 8), 1);
    CHECK_EQ(rows[0], R_EXTRA);
    // the command line's value holds for the run: the player's choice is saved for the next start without it, and
    // nothing is said to wait (the next start given the same command line has the same value again)
    CHECK_EQ(cfg_menu_set(s, R_MODE, "b", why, sizeof why), CFG_SET_DONE);
    CHECK_EQ(cfg_menu_restart_list(s, rows, 8), 0);
    CfgRowState st2;
    cfg_menu_row_state(s, R_MODE, &st2);
    CHECK(is(st2.value, "c") && is(st2.from, "command line"));
    cfg_store_free(s);
}

// ---- the menu's reading of the table: tabs, sections, rows, states, choices with a list's items, refusals
static int fake_list(void *ctx, int i, char *value, size_t vcap, char *name, size_t ncap) {
    (void)ctx;
    if (i >= 2) return 0;
    snprintf(value, vcap, "pad-%d", i), snprintf(name, ncap, "Pad %d", i);
    return 1;
}

static void t_menu(Cpu *c) {
    (void)c;
    char why[128];
    int ids[8];
    CfgStore *s = store_with(NULL, NULL, NULL, NULL);
    CHECK_EQ(cfg_menu_tabs(s, ids, 8), 2);
    CHECK(ids[0] == 0 && ids[1] == 1);
    CHECK(is(T.pages[1].notice, "p.adv.notice"));
    CHECK_EQ(cfg_menu_page_sections(s, 0, ids, 8), 1);
    CHECK_EQ(cfg_menu_section_rows(s, 0, ids, 8), 3);
    CHECK(ids[0] == R_SPEED && ids[1] == R_MODE && ids[2] == R_LINK);
    CHECK_EQ(cfg_menu_row(s, "loud"), R_LOUD);
    CHECK_EQ(cfg_menu_row(s, "name"), -1);   // not a player setting: no row
    CHECK_EQ(cfg_menu_page(s, "sub"), 2);
    CfgRowState st;
    cfg_menu_row_state(s, R_LOUD, &st);
    CHECK(is(st.value, "1") && is(st.value_text, "value.on") && st.at_default && !st.pending_restart);
    CHECK(is(st.from, "default") && st.shown == CFG_SHOWN);
    cfg_menu_row_state(s, R_LINK, &st);
    CHECK(is(st.value, "") && st.shown == CFG_SHOWN);
    CfgChoiceItem items[8];
    CHECK_EQ(cfg_menu_choices(s, R_WHO, items, 8), 2);   // no list hook yet: the row's own
    cfg_store_list(s, CFG_LIST_CONTROLLERS, fake_list, NULL);
    CHECK_EQ(cfg_menu_choices(s, R_WHO, items, 8), 4);
    CHECK(is(items[0].value, "auto") && is(items[0].label, "w.auto"));
    CHECK(is(items[3].value, "pad-1") && is(items[3].name, "Pad 1") && !items[3].label);
    CHECK_EQ(cfg_menu_set(s, R_MODE, "z", why, sizeof why), CFG_SET_BAD_VALUE);
    CHECK(is(why, "not one of a, b, c"));
    CHECK_EQ(cfg_menu_set(s, R_SPEED, "11", why, sizeof why), CFG_SET_BAD_VALUE);
    CHECK_EQ(cfg_menu_set(s, R_SPEED, "0x7", why, sizeof why), CFG_SET_BAD_VALUE);   // the menu writes decimal
    CHECK_EQ(cfg_menu_set(s, R_LOUD, "2", why, sizeof why), CFG_SET_BAD_VALUE);
    CHECK_EQ(cfg_menu_set(s, R_LINK, "x", why, sizeof why), CFG_SET_NO_VALUE);
    CHECK_EQ(cfg_menu_set(s, 99, "x", why, sizeof why), CFG_SET_NO_ROW);
    cfg_store_free(s);
}

// ---- a settings file that cannot be read is never replaced in that run
static void t_unreadable(Cpu *c) {
    (void)c;
    char path[1200], why[128];
    path_of("folder.toml", path, sizeof path);
    CHECK(plat_mkdir_p(path));
    CfgStore *s = store_with(NULL, NULL, NULL, NULL);
    CHECK_EQ(cfg_store_load(s, path), 0);
    CHECK_EQ(cfg_menu_set(s, R_SPEED, "3", why, sizeof why), CFG_SET_DONE);   // holds for the run
    CHECK(is(cfg_store_get(s, O_SPEED), "3"));
    CHECK_EQ(plat_path_kind(path), 2);
    cfg_store_free(s);
}

// ---- the run's own table: each live row's module changes at once (its applier), and what a start saves is what the
// next start's modules read
static void t_live_rows(Cpu *c) {
    (void)c;
    char why[128];
    CfgStore *run = cfg_main();
    int live[16], n = cfg_menu_live_unwatched(run, live, 16);
    CHECK_EQ(n, 0);
    int vib = cfg_menu_row(run, "vibration"), yield = cfg_menu_row(run, "ipc-yield");
    CHECK(vib >= 0 && yield >= 0);
    CHECK_EQ(CFG_TABLE.rows[vib].applies, CFG_APPLIES_LIVE);
    CHECK_EQ(hid_npad_vibration_on(), 1);
    CHECK_EQ(cfg_menu_set(run, vib, "0", why, sizeof why), CFG_SET_DONE);
    CHECK_EQ(hid_npad_vibration_on(), 0);   // npad's own copy, which hid_npad_vibrate reads
    CHECK_EQ(cfg_menu_restore(run, CFG_RESTORE_ROW, vib), 1);
    CHECK_EQ(hid_npad_vibration_on(), 1);
    CHECK_EQ(kern_ipc_yield_on(), 1);
    CHECK_EQ(cfg_menu_set(run, yield, "0", why, sizeof why), CFG_SET_DONE);
    CHECK_EQ(kern_ipc_yield_on(), 0);   // the kernel's copy, which each IPC request reads
    CHECK_EQ(cfg_menu_restore(run, CFG_RESTORE_ROW, yield), 1);
    CHECK_EQ(kern_ipc_yield_on(), 1);
    int strength = cfg_menu_row(run, "rumble-strength");
    CHECK(strength >= 0 && CFG_TABLE.rows[strength].applies == CFG_APPLIES_LIVE);
    CHECK_EQ(rumble_strength_percent(), RUMBLE_STRENGTH);
    CHECK_EQ(cfg_menu_set(run, strength, "70", why, sizeof why), CFG_SET_DONE);
    CHECK_EQ(rumble_strength_percent(), 70);   // rumble.c's copy, which each round of plain rumble reads
    CHECK_EQ(cfg_menu_set(run, strength, "75", why, sizeof why), CFG_SET_BAD_VALUE);   // not on the slider's steps
    CHECK_EQ(cfg_menu_restore(run, CFG_RESTORE_ROW, strength), 1);
    CHECK_EQ(rumble_strength_percent(), RUMBLE_STRENGTH);
    int hd = cfg_menu_row(run, "hd-rumble");   // HD rumble's routing keeps both switches (pad_hd.c)
    CHECK(hd >= 0 && CFG_TABLE.rows[hd].applies == CFG_APPLIES_LIVE);
    CHECK_EQ(pad_hd_on(), 1);
    CHECK_EQ(cfg_menu_set(run, hd, "0", why, sizeof why), CFG_SET_DONE);
    CHECK_EQ(pad_hd_on(), 0);
    CHECK_EQ(cfg_menu_restore(run, CFG_RESTORE_ROW, hd), 1);
    CHECK_EQ(pad_hd_on(), 1);
    CHECK_EQ(cfg_menu_set(run, vib, "0", why, sizeof why), CFG_SET_DONE);
    CHECK_EQ(pad_hd_on(), 0);
    CHECK_EQ(cfg_menu_restore(run, CFG_RESTORE_ROW, vib), 1);
    CHECK_EQ(pad_hd_on(), 1);
}

static const char *no_env(void *ctx, const char *name) {
    (void)ctx, (void)name;
    return NULL;
}

// A store over the run's own table, as a start makes it (no command line, no environment), made the run's store with
// the modules' part registered on it (their appliers, copies and checks: what main.c does before reading the file),
// then the file at path read. Returns the store it replaced.
static CfgStore *start_with(const char *path, CfgStore **made) {
    char *argv[] = {"mtf-recomp"}, root[1200];
    path_of("root", root, sizeof root);
    CfgSources src = {1, argv, root, no_env, NULL, NULL, NULL};
    *made = cfg_store_new(&CFG_TABLE, &src);
    CfgStore *was = cfg_main_swap(*made);
    input_settings();
    kern_ipc_settings();
    desktop_settings();
    cfg_store_load(*made, path);
    return was;
}

// Back on the run's store; the modules' copies taken from it again (their appliers were registered there: once). The
// test's store is kept, not freed: a thread that read one of its strings during the swap may still hold it.
static void back_to(CfgStore *was) {
    cfg_main_swap(was);
    input_settings();
    kern_ipc_settings();
    desktop_settings();
}

// ---- the modules' checks on the run's own table: no setting makes the next start refuse to begin
static void t_players(Cpu *c) {
    (void)c;
    char path[1200], why[256];
    path_of("players/settings.toml", path, sizeof path);
    CfgStore *s, *was = start_with(path, &s);
    int p1 = cfg_menu_row(s, "player1"), p2 = cfg_menu_row(s, "player2"), keys = cfg_menu_row(s, "keyboard-map");
    CHECK_EQ(cfg_menu_set(s, p1, "keyboard", why, sizeof why), CFG_SET_DONE);
    CHECK_EQ(cfg_menu_set(s, p2, "keyboard", why, sizeof why), CFG_SET_BAD_VALUE);   // player1 has it at the next start
    CHECK(strstr(why, "player1 and player2 both name the controller keyboard") != NULL);
    CHECK_EQ(cfg_menu_set(s, p2, "a pad", why, sizeof why), CFG_SET_BAD_VALUE);
    CHECK_EQ(cfg_menu_set(s, p2, "none", why, sizeof why), CFG_SET_DONE);
    CHECK_EQ(cfg_menu_set(s, keys, "A=NOSUCHKEY", why, sizeof why), CFG_SET_BAD_VALUE);
    CHECK_EQ(cfg_menu_set(s, keys, "A=SPACE", why, sizeof why), CFG_SET_DONE);
    CHECK_EQ(input_check_options(), 1);
    back_to(was);
    // a file that names one controller twice (written by hand): the second is refused, and the start goes on
    path_of("players/twice.toml", path, sizeof path);
    write_file(path, "player1 = \"keyboard\"\nplayer2 = \"keyboard\"\nkeyboard-map = \"A=NOSUCHKEY\"\n");
    was = start_with(path, &s);
    char from[96];
    CHECK(is(cfg_str("player1"), "keyboard") && is(cfg_str("player2"), "auto"));
    CHECK(is(cfg_store_from(s, cfg_store_find(s, "player2"), from, sizeof from), "default"));
    CHECK(is(cfg_str("keyboard-map"), "default"));
    CHECK_EQ(input_check_options(), 1);
    back_to(was);
}

// ---- rows taken out of the menu (plano-23 stage 1: vk-translate and vk-validation, tools of a development PC): an
// old file's lines are read without error and not used (warned about as "not a player setting"), the rest of the file
// is read, and the lines are kept at the next save. doc: docs/dev/reference/settings.md#the-advanced-tab
static void t_removed_rows(Cpu *c) {
    (void)c;
    char path[1200], from[96], why[128];
    path_of("removed", path, sizeof path);
    CHECK(plat_mkdir_p(path));
    path_of("removed/settings.toml", path, sizeof path);
    write_file(path, "vk-translate = 2\nvk-validation = true\nfxaa = false\n");
    CfgStore *s, *was = start_with(path, &s);
    int tr = cfg_store_find(s, "vk-translate"), val = cfg_store_find(s, "vk-validation");
    CHECK(tr >= 0 && val >= 0);   // still options of the command line and the environment
    CHECK(cfg_menu_row(s, "vk-translate") < 0 && cfg_menu_row(s, "vk-validation") < 0);
    CHECK(is(cfg_store_get(s, tr), "1") && is(cfg_store_from(s, tr, from, sizeof from), "default"));
    CHECK(is(cfg_store_get(s, val), "0") && is(cfg_store_from(s, val, from, sizeof from), "default"));
    int fxaa = cfg_menu_row(s, "fxaa");
    CHECK(fxaa >= 0 && is(cfg_store_get(s, cfg_store_find(s, "fxaa")), "0"));   // the line after them read
    CHECK_EQ(cfg_menu_set(s, fxaa, "1", why, sizeof why), CFG_SET_DONE);       // its default: it leaves the file
    char *text = read_file(path);
    CHECK(strstr(text, "vk-translate = 2\n") && strstr(text, "vk-validation = true\n") && !strstr(text, "fxaa"));
    free(text);
    back_to(was);
}

// ---- the old Original scene scale switch on the run's table (plano-23 stage 3a): game-scene-scale on the command line,
// in the environment and in the file is read as scene-scale (1 game, 0 100); the file's line is written under the new
// name, or dropped when the value is the default
static void t_scene_scale_old_name(Cpu *c) {
    (void)c;
    char path[1200], from[96], why[128], root[1200];
    path_of("root", root, sizeof root);
    char *argv[] = {"mtf-recomp", "--game-scene-scale", "1"};
    const char *env[] = {"MTF_GAME_SCENE_SCALE", "1", NULL};
    CfgSources src = {3, argv, root, fake_env, NULL, NULL, NULL};
    g_env = NULL;
    CfgStore *s = cfg_store_new(&CFG_TABLE, &src);
    int o = cfg_store_find(s, "scene-scale");
    CHECK(o >= 0 && is(cfg_store_get(s, o), "game") && is(cfg_store_from(s, o, from, sizeof from), "command line"));
    cfg_store_free(s);
    src.argc = 1;
    g_env = env;
    s = cfg_store_new(&CFG_TABLE, &src);
    CHECK(is(cfg_store_get(s, o), "game") && is(cfg_store_from(s, o, from, sizeof from), "MTF_GAME_SCENE_SCALE"));
    cfg_store_free(s);
    g_env = NULL;
    s = cfg_store_new(&CFG_TABLE, &src);
    CHECK(is(cfg_store_get(s, o), "100"));   // the default: the whole Resolution
    cfg_store_free(s);
    CHECK(cfg_is_option("--game-scene-scale") && cfg_option_words("--game-scene-scale", "0") == 2);
    // a file of before with the switch off (the owner's): 100, the default, so the next save drops the line
    path_of("scene", path, sizeof path);
    CHECK(plat_mkdir_p(path));
    path_of("scene/settings.toml", path, sizeof path);
    write_file(path, "game-scene-scale = false\nfxaa = false\n");
    CfgStore *was = start_with(path, &s);
    CHECK(is(cfg_store_get(s, o), "100"));   // read as the default: nothing of the line is kept
    CHECK_EQ(cfg_menu_set(s, cfg_menu_row(s, "fxaa"), "1", why, sizeof why), CFG_SET_DONE);
    char *text = read_file(path);
    CHECK(!strstr(text, "scene-scale") && !strstr(text, "fxaa"));
    free(text);
    back_to(was);
    // with the switch on: game, written as scene-scale = "game"
    write_file(path, "game-scene-scale = true\n");
    was = start_with(path, &s);
    CHECK(is(cfg_store_get(s, o), "game") && strstr(cfg_store_from(s, o, from, sizeof from), "(game-scene-scale)"));
    CHECK_EQ(cfg_menu_set(s, cfg_menu_row(s, "fxaa"), "0", why, sizeof why), CFG_SET_DONE);
    text = read_file(path);
    CHECK(strstr(text, "scene-scale = \"game\"\n") && !strstr(text, "game-scene-scale") && strstr(text, "fxaa = false\n"));
    free(text);
    CHECK_EQ(cfg_menu_set(s, cfg_menu_row(s, "scene-scale"), "75", why, sizeof why), CFG_SET_BAD_VALUE);   // 3b's
    back_to(was);
}

static int refuse_filter_off(void *ctx, const CfgStore *s, const char *key, const char *value, char *why, size_t cap) {
    (void)ctx, (void)s, (void)key;
    return strcmp(value, "0") ? 1 : (snprintf(why, cap, "filter stays on here"), 0);
}

static const char *preset_value(CfgStore *s, CfgRowState *st) {
    cfg_menu_row_state(s, PR_LOOK, st);
    return st->value;
}

// ---- a preset (plano-23 stage 5) on a made-up table: its value derived from its rows, a level set (all its rows or
// none of them), Custom after one row changed (offered only then; choosing it does nothing), restored with its rows,
// the restart its rows wait for; nothing of it in the file
static void t_preset(Cpu *c) {
    (void)c;
    char root[1200], path[1200], why[128];
    path_of("root", root, sizeof root);
    path_of("preset.toml", path, sizeof path);
    write_file(path, "");
    char *argv[] = {"mtf-recomp"};
    CfgSources src = {1, argv, root, no_env, NULL, NULL, NULL};
    CfgStore *s = cfg_store_new(&P, &src);
    cfg_store_load(s, path);
    CfgRowState st;
    CfgChoiceItem items[8];
    CHECK(is(preset_value(s, &st), "normal") && is(st.value_text, "k.normal"));
    CHECK(st.at_default && !st.pending_restart && !st.from[0]);
    CHECK_EQ(cfg_menu_choices(s, PR_LOOK, items, 8), 3);   // the levels; no Custom while a level holds
    CHECK(is(items[2].value, "high") && is(items[2].label, "k.high") && is(items[2].help, "k.high.help"));
    CHECK_EQ(cfg_menu_set(s, PR_LOOK, "high", why, sizeof why), CFG_SET_DONE);
    CHECK(is(preset_value(s, &st), "high") && !st.at_default && st.pending_restart);   // detail waits for a restart
    CHECK(is(cfg_store_get(s, PO_FILTER), "1"));
    CfgRowState d;
    cfg_menu_row_state(s, PR_DETAIL, &d);
    CHECK(is(d.value, "high") && d.pending_restart);
    char *text = read_file(path);
    CHECK(strstr(text, "detail = \"high\"\n") && !strstr(text, "look") && !strstr(text, "filter"));
    free(text);
    CHECK_EQ(cfg_menu_set(s, PR_LOOK, "high", why, sizeof why), CFG_SET_SAME);
    CHECK_EQ(cfg_menu_set(s, PR_LOOK, "ultra", why, sizeof why), CFG_SET_BAD_VALUE);
    CHECK(strstr(why, "levels") != NULL);
    // one row changed on its own: Custom, offered last and only now; choosing it changes nothing
    CHECK_EQ(cfg_menu_set(s, PR_FILTER, "0", why, sizeof why), CFG_SET_DONE);
    CHECK(is(preset_value(s, &st), CFG_PRESET_CUSTOM) && is(st.value_text, "k.custom"));
    CHECK_EQ(cfg_menu_choices(s, PR_LOOK, items, 8), 4);
    CHECK(is(items[3].value, CFG_PRESET_CUSTOM) && is(items[3].label, "k.custom") && is(items[3].help, "k.custom.help"));
    CHECK_EQ(cfg_menu_set(s, PR_LOOK, CFG_PRESET_CUSTOM, why, sizeof why), CFG_SET_SAME);
    CHECK(is(cfg_store_get(s, PO_FILTER), "0"));
    // a level one of whose rows refuses its value: none of them is set
    cfg_store_check(s, "filter", refuse_filter_off, NULL);
    CHECK_EQ(cfg_menu_set(s, PR_LOOK, "low", why, sizeof why), CFG_SET_BAD_VALUE);
    CHECK(strstr(why, "stays on") != NULL);
    cfg_menu_row_state(s, PR_DETAIL, &d);
    CHECK(is(d.value, "high"));
    // restoring the preset restores its rows (not the other row of its section); the restart no longer waits
    CHECK_EQ(cfg_menu_set(s, PR_OTHER, "1", why, sizeof why), CFG_SET_DONE);
    CHECK_EQ(cfg_menu_restore(s, CFG_RESTORE_ROW, PR_LOOK), 2);
    CHECK(is(preset_value(s, &st), "normal") && st.at_default && !st.pending_restart);
    CHECK(is(cfg_store_get(s, PO_OTHER), "1"));
    CHECK_EQ(cfg_menu_restart_list(s, NULL, 0), 0);
    // a page's restore covers the rows under it as rows; a preset row is no restart row of its own
    CHECK_EQ(cfg_menu_set(s, PR_LOOK, "low", why, sizeof why), CFG_SET_BAD_VALUE);   // the check still refuses
    CHECK_EQ(cfg_menu_set(s, PR_DETAIL, "low", why, sizeof why), CFG_SET_DONE);
    CHECK(is(preset_value(s, &st), CFG_PRESET_CUSTOM));
    int rows[8];
    CHECK_EQ(cfg_menu_restart_list(s, rows, 8), 1);
    CHECK_EQ(rows[0], PR_DETAIL);
    CHECK_EQ(cfg_menu_restore(s, CFG_RESTORE_PAGE, 0), 2);   // detail and other
    CHECK(is(preset_value(s, &st), "normal"));
    text = read_file(path);
    CHECK(!strstr(text, "detail") && !strstr(text, "other") && !strstr(text, "look"));
    free(text);
    CHECK_EQ(cfg_menu_live_unwatched(s, rows, 8), 2);   // filter and other: a preset row is never one
    cfg_store_free(s);
}

// A value of row r other than its default that the menu accepts (the first such of its choices, or a key changed for
// keyboard-map); NULL when it has none. Recorded in out.
static const char *change_row(CfgStore *s, int r, char *out, size_t cap) {
    const CfgRow *row = &CFG_TABLE.rows[r];
    const char *def = cfg_store_default(s, row->option);
    char why[256];
    for (int k = 0; k < row->nchoices; k++)
        if (strcmp(row->choices[k].value, def) && cfg_menu_set(s, r, row->choices[k].value, why, sizeof why) == CFG_SET_DONE)
            return snprintf(out, cap, "%s", row->choices[k].value), out;
    if (CFG_TABLE.options[row->option].type == CFG_STR && cfg_menu_set(s, r, "A=SPACE", why, sizeof why) == CFG_SET_DONE)
        return snprintf(out, cap, "A=SPACE"), out;
    return NULL;
}

// ---- persistence end to end: one start's menu changes every row that has a value; the next start reads the file
// with the modules registered as main.c registers them, and each module sees the value
static void t_next_start(Cpu *c) {
    (void)c;
    char path[1200];
    path_of("next/settings.toml", path, sizeof path);
    static char chosen[256][128];
    int changed = 0;
    CfgStore *first, *next, *was = start_with(path, &first);
    for (int r = 0; r < CFG_TABLE.nrows && r < 256; r++) {
        chosen[r][0] = 0;
        if (CFG_TABLE.rows[r].option >= 0 && change_row(first, r, chosen[r], sizeof chosen[r])) changed++;
    }
    CHECK(changed >= 20);
    back_to(was);
    was = start_with(path, &next);
    for (int r = 0; r < CFG_TABLE.nrows && r < 256; r++) {
        const CfgRow *row = &CFG_TABLE.rows[r];
        if (!chosen[r][0]) continue;
        char from[96];
        cfg_store_from(next, row->option, from, sizeof from);
        int ok = is(cfg_store_get(next, row->option), chosen[r]) && !strncmp(from, "settings.toml:", 14);
        if (!ok) rt_say("selftest: settings-next-start: %s is %s (%s), not %s", row->id, cfg_store_get(next, row->option),
                        from, chosen[r]);
        CHECK(ok);
    }
    // what the modules read at this start: input's and the kernel's copies (set by their appliers as the file was
    // read), player 1's button look (face-buttons), the players' check of the start, a Vulkan option's value
    CHECK_EQ(hid_npad_vibration_on(), 0);
    CHECK_EQ(kern_ipc_yield_on(), 0);
    InputLook look;
    input_player1_look(&look);
    CHECK_EQ(look.face, INPUT_FACE_POSITION);
    CHECK_EQ(input_check_options(), 1);
    CHECK_EQ(cfg_bool("vk-mem-trim"), 0);
    int cursor = -1, awake = -1;   // the desktop's copies (cursor-hide, keep-awake), both changed to 0
    desktop_options(&cursor, &awake);
    CHECK(cursor == 0 && awake == 0);
    char why[128];
    CHECK_EQ(cfg_menu_set(next, cfg_menu_row(next, "vibration"), "1", why, sizeof why), CFG_SET_DONE);
    CHECK_EQ(hid_npad_vibration_on(), 1);   // the applier on the new start's store
    back_to(was);
    CHECK_EQ(hid_npad_vibration_on(), cfg_bool("vibration"));
    CHECK_EQ(kern_ipc_yield_on(), cfg_bool("ipc-yield"));
    desktop_options(&cursor, &awake);
    CHECK(cursor == cfg_bool("cursor-hide") && awake == cfg_bool("keep-awake"));
}

// ---- values a PC may lack (docs/dev/reference/settings.md#values-a-pc-may-lack), on the run's table: the Upscaler's
// dlss and fsr offered only once their engine's probe says they run here; the rows under it shown with their engine;
// the saved engine still named after it stops running here; the old names of the upscaling rows
static int g_dlss, g_fsr;
static int cap_dlss(void *ctx) { return (void)ctx, g_dlss; }
static int cap_fsr(void *ctx) { return (void)ctx, g_fsr; }

static int listed(CfgStore *s, int row, const char *value) {
    CfgChoiceItem items[8];
    int n = cfg_menu_choices(s, row, items, 8);
    for (int i = 0; i < n && i < 8; i++)
        if (is(items[i].value, value)) return 1;
    return 0;
}

static CfgShown row_shown(CfgStore *s, int row) {
    CfgRowState st;
    cfg_menu_row_state(s, row, &st);
    return st.shown;
}

static void t_aa_exclusive(Cpu *c) {
    (void)c;
    char path[1200], why[128];
    path_of("aa-exclusive.toml", path, sizeof path);
    write_file(path, "fxaa = true\nsmaa = \"high\"\n");
    CfgStore *s, *was = start_with(path, &s);
    CHECK(!cfg_bool("fxaa") && is(cfg_choice("smaa"), "high"));
    CHECK_EQ(cfg_menu_set(s, cfg_menu_row(s, "fxaa"), "1", why, sizeof why), CFG_SET_DONE);
    back_to(was);
    was = start_with(path, &s);
    CHECK(cfg_bool("fxaa") && is(cfg_choice("smaa"), "off"));
    CHECK_EQ(cfg_menu_set(s, cfg_menu_row(s, "smaa"), "medium", why, sizeof why), CFG_SET_DONE);
    back_to(was);
    was = start_with(path, &s);
    CHECK(!cfg_bool("fxaa") && is(cfg_choice("smaa"), "medium"));
    CHECK_EQ(cfg_menu_set(s, cfg_menu_row(s, "smaa"), "off", why, sizeof why), CFG_SET_DONE);
    back_to(was);
    was = start_with(path, &s);
    CHECK(!cfg_bool("fxaa") && is(cfg_choice("smaa"), "off"));
    back_to(was);
    char *fxaa_last[] = {"game", "--smaa=high", "--fxaa=1"};
    char *smaa_last[] = {"game", "--fxaa=1", "--smaa=high"};
    CfgSources src = {.argc = 3, .argv = fxaa_last, .root = "."};
    s = cfg_store_new(&CFG_TABLE, &src);
    int f = cfg_store_find(s, "fxaa"), m = cfg_store_find(s, "smaa");
    CHECK(cfg_store_num(s, f) && is(cfg_store_get(s, m), "off"));
    cfg_store_free(s);
    src.argv = smaa_last;
    s = cfg_store_new(&CFG_TABLE, &src);
    CHECK(!cfg_store_num(s, f) && is(cfg_store_get(s, m), "high"));
    cfg_store_free(s);
}

static void t_values_a_pc_may_lack(Cpu *c) {
    (void)c;
    char path[1200], why[128];
    path_of("upscale", path, sizeof path);
    CHECK(plat_mkdir_p(path));
    path_of("upscale/settings.toml", path, sizeof path);
    write_file(path, "");
    CfgStore *s, *was = start_with(path, &s);
    int up = cfg_menu_row(s, "upscaler"), q = cfg_menu_row(s, "upscale-quality");
    int model = cfg_menu_row(s, "dlss-model"), sharp = cfg_menu_row(s, "upscale-sharpness");
    CHECK(up >= 0 && q >= 0 && model >= 0 && sharp >= 0);
    // no answer yet (the probes still running, or no Vulkan back end): the game's own picture only
    CHECK(listed(s, up, "game") && listed(s, up, "off") && !listed(s, up, "dlss") && !listed(s, up, "fsr"));
    CHECK(cfg_menu_offered(s, up, "game") && !cfg_menu_offered(s, up, "fsr"));
    CHECK_EQ(cfg_menu_set(s, up, "dlss", why, sizeof why), CFG_SET_BAD_VALUE);
    CHECK(!strncmp(why, "[not-offered]", 13));
    cfg_store_capability(s, CFG_CAP_DLSS, cap_dlss, NULL);
    cfg_store_capability(s, CFG_CAP_FSR, cap_fsr, NULL);
    g_dlss = 0, g_fsr = 1;
    CHECK(!listed(s, up, "dlss") && listed(s, up, "fsr"));
    CHECK(row_shown(s, q) == CFG_HIDDEN_SETTING && row_shown(s, sharp) == CFG_HIDDEN_SETTING);
    CHECK_EQ(cfg_menu_set(s, up, "fsr", why, sizeof why), CFG_SET_DONE);
    CHECK(row_shown(s, q) == CFG_SHOWN && row_shown(s, sharp) == CFG_SHOWN);
    CHECK_EQ(row_shown(s, model), CFG_HIDDEN_SETTING);
    g_dlss = 1;
    CHECK_EQ(cfg_menu_set(s, up, "dlss", why, sizeof why), CFG_SET_DONE);
    CHECK(row_shown(s, q) == CFG_SHOWN && row_shown(s, model) == CFG_SHOWN);
    CHECK_EQ(row_shown(s, sharp), CFG_HIDDEN_SETTING);   // DLSS takes no sharpening
    // A change of card or a removed runtime hides that engine and all of its child rows.
    g_dlss = 0;
    CHECK_EQ(row_shown(s, model), CFG_HIDDEN_SETTING);
    CHECK_EQ(row_shown(s, q), CFG_HIDDEN_SETTING);
    CHECK(!listed(s, up, "dlss"));
    CHECK_EQ(cfg_menu_set(s, up, "dlss", why, sizeof why), CFG_SET_BAD_VALUE);
    CHECK_EQ(cfg_menu_set(s, up, "game", why, sizeof why), CFG_SET_DONE);
    CHECK(!listed(s, up, "dlss"));
    CHECK_EQ(cfg_menu_set(s, up, "dlss", why, sizeof why), CFG_SET_BAD_VALUE);
    back_to(was);
    // a file may hold an engine this PC lacks: read and kept, the run gives the game's picture (vk_view_start)
    int o = cfg_store_find(s, "upscaler");
    write_file(path, "upscaler = \"dlss\"\n");
    was = start_with(path, &s);
    CHECK(is(cfg_store_get(s, o), "dlss"));
    CfgRowState state;
    cfg_menu_row_state(s, up, &state);
    CHECK(is(state.value, "game") && !listed(s, up, "dlss") && state.shown == CFG_SHOWN);
    CHECK_EQ(row_shown(s, cfg_menu_row(s, "scene-scale")), CFG_SHOWN);
    CHECK_EQ(cfg_menu_set(s, cfg_menu_row(s, "fxaa"), "0", why, sizeof why), CFG_SET_DONE);
    char *text = read_file(path);
    CHECK(strstr(text, "upscaler = \"dlss\"\n") != NULL);
    free(text);
    back_to(was);
    // the old provider row: read as upscaler (off is game); its copy is none of upscaler's values. The other old rows
    // of 2026-12-11 are not settings of this version: their lines are kept, not used
    write_file(path, "vk-view-provider = \"fsr\"\nvk-dlss-mode = \"dlaa\"\nvk-fsr-sharpness = 40\n");
    was = start_with(path, &s);
    CHECK(is(cfg_store_get(s, o), "fsr") && cfg_store_find(s, "vk-dlss-mode") < 0);
    CHECK_EQ(cfg_menu_set(s, cfg_menu_row(s, "fxaa"), "0", why, sizeof why), CFG_SET_DONE);
    text = read_file(path);
    CHECK(strstr(text, "upscaler = \"fsr\"\n") && !strstr(text, "vk-view-provider"));
    CHECK(strstr(text, "vk-dlss-mode = \"dlaa\"\n") && strstr(text, "vk-fsr-sharpness = 40\n"));
    free(text);
    back_to(was);
    write_file(path, "vk-view-provider = \"copy\"\nfxaa = false\n");
    was = start_with(path, &s);
    CHECK(is(cfg_store_get(s, o), "game") && is(cfg_store_get(s, cfg_store_find(s, "fxaa")), "0"));
    CHECK_EQ(cfg_menu_set(s, cfg_menu_row(s, "fxaa"), "1", why, sizeof why), CFG_SET_DONE);
    text = read_file(path);
    CHECK(!strstr(text, "vk-view-provider") && !strstr(text, "upscaler"));
    free(text);
    back_to(was);
    // the command line: the old name and its values; copy (a diagnostic) by the new name only
    char root[1200], *old[] = {"mtf-recomp", "--vk-view-provider", "off"};
    char *diag[] = {"mtf-recomp", "--upscaler", "copy"};
    path_of("root", root, sizeof root);
    CfgSources src = {3, old, root, fake_env, NULL, NULL, NULL};
    g_env = NULL;
    CfgStore *cmd = cfg_store_new(&CFG_TABLE, &src);
    CHECK(is(cfg_store_get(cmd, o), "game"));
    cfg_store_free(cmd);
    src.argv = diag;
    cmd = cfg_store_new(&CFG_TABLE, &src);
    CHECK(is(cfg_store_get(cmd, o), "copy"));
    cfg_store_free(cmd);
}

static int two_gpus(void *ctx, int i, char *value, size_t vcap, char *name, size_t ncap) {
    (void)ctx;
    if (i > 1) return 0;
    snprintf(value, vcap, "%d", i * 2), snprintf(name, ncap, i ? "Card\tB" : "Card A");
    return 1;
}

// The launcher's facts: every capability by its name, the cards, beside the settings file; nothing without one.
static void t_facts(Cpu *c) {
    (void)c;
    char path[1200], facts[1200];
    path_of("facts", path, sizeof path);
    CHECK(plat_mkdir_p(path));
    path_of("facts/settings.toml", path, sizeof path);
    path_of("facts/" CFG_FACTS_FILE, facts, sizeof facts);
    CfgStore *s, *was = start_with(path, &s);
    g_dlss = 1, g_fsr = 0;
    cfg_store_capability(s, CFG_CAP_DLSS, cap_dlss, NULL);
    cfg_store_capability(s, CFG_CAP_FSR, cap_fsr, NULL);
    cfg_store_list(s, CFG_LIST_GPUS, two_gpus, NULL);
    CHECK(cfg_facts_save(s));
    char *text = read_file(facts);
    CHECK(!strncmp(text, "facts\t1\n", 8));
    CHECK(strstr(text, "\ncapability\tdlss\t1\n") && strstr(text, "\ncapability\tfsr\t0\n"));
    CHECK(strstr(text, "\ncapability\txess\t0\n") != NULL);   // no hook: absent
    CHECK(strstr(text, "\ngpus\t0\tCard A\ngpus\t2\tCard B\n") != NULL);
    free(text);
    g_dlss = 0;
    CHECK(cfg_facts_save(s));
    text = read_file(facts);
    CHECK(strstr(text, "\ncapability\tdlss\t0\n") != NULL);
    free(text);
    back_to(was);
    CfgSources none = {0};
    CfgStore *bare = cfg_store_new(&CFG_TABLE, &none);
    CHECK(!cfg_facts_save(bare));
    cfg_store_free(bare);
}

const SelfTest st_settings[] = {
    {"settings-toml", NULL, t_toml},
    {"settings-precedence", NULL, t_precedence},
    {"settings-bad-values", NULL, t_bad_values},
    {"settings-round-trip", NULL, t_round_trip},
    {"settings-old-names", NULL, t_old_names},
    {"settings-old-types", NULL, t_old_types},
    {"settings-unknown-kept", NULL, t_unknown_kept},
    {"settings-not-written", NULL, t_default_and_cmd_not_written},
    {"settings-visibility", NULL, t_visibility},
    {"settings-appliers", NULL, t_appliers},
    {"settings-checks", NULL, t_checks},
    {"settings-restore", NULL, t_restore},
    {"settings-lists", NULL, t_lists},
    {"settings-menu", NULL, t_menu},
    {"settings-unreadable", NULL, t_unreadable},
    {"settings-live-rows", NULL, t_live_rows},
    {"settings-players", NULL, t_players},
    {"settings-removed-rows", NULL, t_removed_rows},
    {"settings-scene-scale-old-name", NULL, t_scene_scale_old_name},
    {"settings-preset", NULL, t_preset},
    {"settings-next-start", NULL, t_next_start},
    {"settings-aa-exclusive", NULL, t_aa_exclusive},
    {"settings-values-a-pc-may-lack", NULL, t_values_a_pc_may_lack},
    {"settings-facts", NULL, t_facts},
    {NULL, NULL, NULL},
};
