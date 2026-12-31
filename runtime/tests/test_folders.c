// The folders of a run (base/folders.h): the three situations decided for made-up folders whose names hold a space and
// a non-ASCII character, the defaults each gives the real settings table, the options that win over them, the
// settings file's place, and a folder that cannot be written. No checkout or game is needed.
// doc: docs/dev/reference/install-folders.md#how-to-test-it
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "base/cfg_store.h"
#include "base/folders.h"
#include "base/log.h"
#include "dispatch.h"
#include "platform/platform.h"
#include "selftest.h"

static char g_base[1100];   // <exe>/selftest-folders, made by the first test

// <base>/<rel> into out, its folders made.
static void dir_of(const char *rel, char *out, size_t cap) {
    if (!g_base[0] && (!st_folder("folders", g_base, sizeof g_base) || !plat_mkdir_p(g_base)))
        rt_fatal("selftest: the folders tests' folder cannot be made");
    snprintf(out, cap, "%s/%s", g_base, rel);
    CHECK(plat_mkdir_p(out));
}

static void put(const char *dir, const char *name) {
    char p[1300];
    snprintf(p, sizeof p, "%s/%s", dir, name);
    CHECK(plat_file_write(p, "x\n", 2));
}

// "é" in UTF-8: the platform helpers take UTF-8 paths (on Windows, through the manifest's code page and the wide calls)
#define E_ACUTE "\xc3\xa9"

static void t_situations(Cpu *c) {
    (void)c;
    Folders f;
    char co[1200], bin[1300], inst[1200], none[1200], data[1300], nested[1300], dirmark[1200];
    // a checkout: ARCHITECTURE.md three levels above build/bin/avx2/
    dir_of("checkout " E_ACUTE, co, sizeof co);
    put(co, FOLDERS_CHECKOUT_FILE);
    snprintf(bin, sizeof bin, "%s/build/bin/avx2", co);
    CHECK(plat_mkdir_p(bin));
    folders_decide(bin, NULL, &f);
    CHECK_EQ(f.situation, FOLDERS_CHECKOUT);
    CHECK(!strcmp(f.root, co) && !strcmp(f.program, bin) && !f.data[0]);
    // ... and RECOMPLAUNCHER_DATA does not make it an installation (only the settings file moves: t_settings_file)
    folders_decide(bin, "D:/elsewhere", &f);
    CHECK_EQ(f.situation, FOLDERS_CHECKOUT);
    CHECK(!f.data[0]);
    // an installation: the marker beside the program
    dir_of("install " E_ACUTE " b", inst, sizeof inst);
    put(inst, FOLDERS_MARKER);
    folders_decide(inst, NULL, &f);
    CHECK_EQ(f.situation, FOLDERS_INSTALLED);
    CHECK(!strcmp(f.root, inst) && !strcmp(f.program, inst) && !strcmp(f.data, inst));
    folders_decide(inst, "", &f);   // set but empty: as unset
    CHECK_EQ(f.situation, FOLDERS_INSTALLED);
    // ... with the RecompLauncher's data folder (a trailing separator is the same folder)
    snprintf(data, sizeof data, "%s/recompdata " E_ACUTE "/", inst);
    folders_decide(inst, data, &f);
    CHECK_EQ(f.situation, FOLDERS_LAUNCHER);
    data[strlen(data) - 1] = 0;
    CHECK(!strcmp(f.data, data) && !strcmp(f.program, inst) && !strcmp(f.root, inst));
    folders_decide(inst, "/", &f);   // a root keeps its separator
    CHECK(!strcmp(f.data, "/"));
    folders_decide(inst, "C:/", &f);
    CHECK(!strcmp(f.data, "C:/"));
    // The launcher's environment is absent after double-clicking the result of a headless preparation.
    char managed[1300], local[1300];
    dir_of("managed", inst, sizeof inst);
    put(inst, FOLDERS_MARKER);
    dir_of("managed/recompdata", managed, sizeof managed);
    dir_of("managed/recompdata/game", data, sizeof data);
    dir_of("managed/game", local, sizeof local);
    put(data, "ready.json");
    folders_decide(inst, NULL, &f);
    CHECK_EQ(f.situation, FOLDERS_INSTALLED);
    CHECK(!strcmp(f.data, managed) && !strcmp(f.program, inst));
    folders_decide(inst, "other", &f);
    CHECK(!strcmp(f.data, "other"));
    put(local, "ready.json");
    folders_decide(inst, "", &f);
    CHECK(!strcmp(f.data, inst));
    // a repair that stopped: ready.json is gone, the state of its steps names the same folder
    dir_of("repair", inst, sizeof inst);
    put(inst, FOLDERS_MARKER);
    dir_of("repair/recompdata", managed, sizeof managed);
    dir_of("repair/recompdata/game", data, sizeof data);
    dir_of("repair/game", local, sizeof local);
    put(data, "setup-state.json");
    folders_decide(inst, NULL, &f);
    CHECK(!strcmp(f.data, managed));
    put(local, "setup-state.json");
    folders_decide(inst, NULL, &f);
    CHECK(!strcmp(f.data, inst));
    put(data, "ready.json");
    folders_decide(inst, NULL, &f);
    CHECK(!strcmp(f.data, managed));
    // the marker wins: an installation made inside a checkout is an installation
    snprintf(nested, sizeof nested, "%s/build/install", co);
    CHECK(plat_mkdir_p(nested));
    put(nested, FOLDERS_MARKER);
    folders_decide(nested, NULL, &f);
    CHECK_EQ(f.situation, FOLDERS_INSTALLED);
    CHECK(!strcmp(f.data, nested));
    // a folder named as the marker is no marker
    dir_of("folder marker " E_ACUTE, dirmark, sizeof dirmark);
    char inner[1300];
    snprintf(inner, sizeof inner, "%s/%s", dirmark, FOLDERS_MARKER);
    CHECK(plat_mkdir_p(inner));
    folders_decide(dirmark, NULL, &f);
    CHECK(f.situation != FOLDERS_INSTALLED);
    // neither, and an unknown program folder: the current folder, as before installations
    dir_of("none " E_ACUTE, none, sizeof none);
    folders_decide(none, NULL, &f);
    CHECK(f.situation == FOLDERS_NONE || f.situation == FOLDERS_CHECKOUT);   // the test's own exe may sit in a checkout
    folders_decide(NULL, data, &f);
    CHECK_EQ(f.situation, FOLDERS_NONE);
    CHECK(!strcmp(f.root, ".") && !f.data[0] && !f.program[0]);
    CHECK(!strcmp(folders_name(FOLDERS_LAUNCHER), "installed, RecompLauncher's data"));
}

static const char *const *g_env;
static const char *fake_env(void *ctx, const char *name) {
    (void)ctx;
    for (const char *const *e = g_env; e && *e; e += 2)
        if (!strcmp(e[0], name)) return e[1];
    return NULL;
}

// A store over the real table for the folders f, with argv (NULL-terminated, after a program name) and env.
static CfgStore *store_for(const Folders *f, const char *const *argv, const char *const *env) {
    char *args[16] = {"mtf-recomp"};
    int argc = 1;
    for (; argv && *argv && argc < 15; argv++) args[argc++] = (char *)*argv;
    g_env = env;
    int inst = f->situation == FOLDERS_INSTALLED || f->situation == FOLDERS_LAUNCHER;
    CfgSources src = {argc, args, f->root, fake_env, NULL, inst ? f->data : NULL, f->program};
    return cfg_store_new(&CFG_TABLE, &src);
}

static const char *get(const CfgStore *s, const char *key) {
    int i = cfg_store_find(s, key);
    CHECK(i >= 0);
    return i >= 0 ? cfg_store_get(s, i) : "";
}

// value == a + b
static int is(const char *value, const char *a, const char *b) {
    size_t n = strlen(a);
    return !strncmp(value, a, n) && !strcmp(value + n, b);
}

static void t_defaults(Cpu *c) {
    (void)c;
    char co[1200], inst[1200], data[1300];
    dir_of("checkout " E_ACUTE, co, sizeof co);
    put(co, FOLDERS_CHECKOUT_FILE);
    dir_of("install " E_ACUTE " b", inst, sizeof inst);
    put(inst, FOLDERS_MARKER);
    snprintf(data, sizeof data, "%s/recompdata " E_ACUTE, inst);
    Folders f;
    // a checkout: the table's defaults under its root, the null back end, the translator on
    folders_decide(co, NULL, &f);
    CfgStore *s = store_for(&f, NULL, NULL);
    CHECK(is(get(s, "save-dir"), co, "/build/save") && is(get(s, "log-dir"), co, "/build/logs"));
    CHECK(is(get(s, "vk-pipeline-states"), co, "/assets/pipeline-states/pipeline-states.txt"));
    CHECK(!strcmp(get(s, "gpu"), "null") && !strcmp(get(s, "vk-translate"), "1"));
    char dirs[4096], want[2600];   // vk-shaders' later parts are made relative to the root as its first part is
    folders_expand(&f, get(s, "vk-shaders"), dirs, sizeof dirs);
    snprintf(want, sizeof want, "%s/build/sm86/out/shaders;%s/build/sm86/out/shaders-static", co, co);
    CHECK(!strcmp(dirs, want));
    folders_expand(&f, "D:/a;@b", dirs, sizeof dirs);
    snprintf(want, sizeof want, "D:/a;%s/b", co);
    CHECK(!strcmp(dirs, want));
    cfg_store_free(s);
    // an installation: written under it, read beside the program, Vulkan, no translator (no tools on a player's PC)
    folders_decide(inst, NULL, &f);
    s = store_for(&f, NULL, NULL);
    CHECK(is(get(s, "save-dir"), inst, "/save") && is(get(s, "config-dir"), inst, "/config"));
    CHECK(is(get(s, "log-dir"), inst, "/logs") && is(get(s, "game-dir"), inst, "/game"));
    CHECK(is(get(s, "vk-shaders"), inst, "/game/shaders") && is(get(s, "vk-cache-dir"), inst, "/game/shaders/cache"));
    CHECK(is(get(s, "font-dir"), inst, "/fonts") && is(get(s, "vk-pipeline-states"), inst, "/pipeline-states.txt"));
    CHECK(!strcmp(get(s, "gpu"), "vulkan") && !strcmp(get(s, "vk-translate"), "0"));
    char from[96];
    CHECK(!strcmp(cfg_store_from(s, cfg_store_find(s, "gpu"), from, sizeof from), "default"));
    cfg_store_free(s);
    // the RecompLauncher's data folder: everything written there, nothing beside the program
    folders_decide(inst, data, &f);
    s = store_for(&f, NULL, NULL);
    for (int i = 0; i < CFG_TABLE.noptions; i++) {
        const CfgOption *o = &CFG_TABLE.options[i];
        if (o->def[0] == '@') CHECK(o->installed != NULL);   // the generator's rule, held by the table it wrote
        if (!o->installed) continue;
        const char *v = cfg_store_get(s, i);
        if (!strncmp(o->installed, "{data}", 6)) CHECK(is(v, data, o->installed + 6));
        else if (!strncmp(o->installed, "{program}", 9)) CHECK(is(v, inst, o->installed + 9));
        CHECK(!strchr(v, '{') && v[0] != '@');
    }
    CHECK(is(get(s, "save-dir"), data, "/save") && is(get(s, "font-dir"), inst, "/fonts"));
    cfg_store_free(s);
}

// The command line and the environment win over every situation's default; nothing the player can set changes.
static void t_option_wins(Cpu *c) {
    (void)c;
    char inst[1200], mine[1300];
    dir_of("install " E_ACUTE " b", inst, sizeof inst);
    put(inst, FOLDERS_MARKER);
    snprintf(mine, sizeof mine, "%s/my saves " E_ACUTE, inst);
    Folders f;
    folders_decide(inst, NULL, &f);
    const char *argv[] = {"--save-dir", mine, "--gpu", "null", "--vk-translate=1", NULL};
    const char *env[] = {"MTF_LOG_DIR", "E:/logs " E_ACUTE, "MTF_GAME_DIR", "E:/game", NULL};
    CfgStore *s = store_for(&f, argv, env);
    CHECK(!strcmp(get(s, "save-dir"), mine) && !strcmp(get(s, "gpu"), "null") && !strcmp(get(s, "vk-translate"), "1"));
    CHECK(!strcmp(get(s, "log-dir"), "E:/logs " E_ACUTE) && !strcmp(get(s, "game-dir"), "E:/game"));
    CHECK(is(get(s, "config-dir"), inst, "/config"));   // what was not given keeps the installation's default
    cfg_store_free(s);
    // a checkout too (today's rule, unchanged)
    char co[1200];
    dir_of("checkout " E_ACUTE, co, sizeof co);
    put(co, FOLDERS_CHECKOUT_FILE);
    folders_decide(co, NULL, &f);
    const char *argv2[] = {"--gpu", "vulkan", NULL};
    s = store_for(&f, argv2, env);
    CHECK(!strcmp(get(s, "gpu"), "vulkan") && !strcmp(get(s, "log-dir"), "E:/logs " E_ACUTE));
    cfg_store_free(s);
}

// settings.toml: in the installation's config/, in the RecompLauncher's data folder's config/ (the same file
// recomplauncher.json names), and in a checkout with RECOMPLAUNCHER_DATA set where it was before installations.
static void t_settings_file(Cpu *c) {
    (void)c;
    char inst[1200], co[1200], data[1300], want[1400], got[1400];
    dir_of("install " E_ACUTE " b", inst, sizeof inst);
    put(inst, FOLDERS_MARKER);
    dir_of("checkout " E_ACUTE, co, sizeof co);
    put(co, FOLDERS_CHECKOUT_FILE);
    snprintf(data, sizeof data, "%s/recompdata " E_ACUTE, inst);
    Folders f;
    folders_decide(inst, NULL, &f);
    CfgStore *s = store_for(&f, NULL, NULL);
    cfg_settings_path(s, got, sizeof got);
    snprintf(want, sizeof want, "%s/config/settings.toml", inst);
    CHECK(!strcmp(got, want));
    cfg_store_free(s);
    const char *env[] = {FOLDERS_DATA_ENV, data, NULL};
    folders_decide(inst, data, &f);
    s = store_for(&f, NULL, env);
    cfg_settings_path(s, got, sizeof got);
    snprintf(want, sizeof want, "%s/config/settings.toml", data);
    CHECK(!strcmp(got, want));
    cfg_store_free(s);
    folders_decide(co, data, &f);
    s = store_for(&f, NULL, env);
    cfg_settings_path(s, got, sizeof got);
    CHECK(!strcmp(got, want));
    const char *argv[] = {"--config-dir", co, NULL};   // an explicit folder wins there too
    cfg_store_free(s);
    s = store_for(&f, argv, env);
    cfg_settings_path(s, got, sizeof got);
    snprintf(want, sizeof want, "%s/settings.toml", co);
    CHECK(!strcmp(got, want));
    cfg_store_free(s);
}

static void t_writable(Cpu *c) {
    (void)c;
    char base[1200], dir[1300], file[1300], under[1400], why[128], probe[1400];
    dir_of("writable " E_ACUTE, base, sizeof base);
    snprintf(dir, sizeof dir, "%s/new data " E_ACUTE "/deeper", base);
    CHECK(folders_writable(dir, why, sizeof why));
    CHECK_EQ(plat_path_kind(dir), 2);
    snprintf(probe, sizeof probe, "%s/.mtf-recomp-write-test", dir);
    CHECK_EQ(plat_path_kind(probe), 0);   // the probe is deleted
    // a folder that cannot be made: its parent is a file
    snprintf(file, sizeof file, "%s/a file " E_ACUTE, base);
    CHECK(plat_file_write(file, "x", 1));
    snprintf(under, sizeof under, "%s/data", file);
    why[0] = 0;
    CHECK(!folders_writable(under, why, sizeof why));
    CHECK(why[0] != 0);
}

const SelfTest st_folders[] = {
    {"folders-situations", NULL, t_situations},
    {"folders-defaults", NULL, t_defaults},
    {"folders-option-wins", NULL, t_option_wins},
    {"folders-settings-file", NULL, t_settings_file},
    {"folders-writable", NULL, t_writable},
    {NULL, NULL, NULL},
};
