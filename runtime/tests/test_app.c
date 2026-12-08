// Self-tests of the composition root's own rules (runtime/app): the desktop's pointer and keep-awake rules, and what
// the executable's manifest made of the process. No window, no game. doc: docs/dev/reference/window.md#how-to-test-it
#include <stdint.h>

#include "app/desktop.h"
#include "base/cfg.h"
#include "base/cfg_menu.h"
#include "base/cfg_store.h"
#include "base/log.h"
#include "platform/platform.h"
#include "selftest.h"

#define S 1000000000ull
#define NEVER UINT64_MAX   // input_idle_ns before any controller was used

// ---- the pointer: hidden with the window in front and the menu closed, at once when a controller is used, after
// 2.5 s when the mouse rests; never with the option off, the menu open or the window behind
static void t_cursor_rule(Cpu *c) {
    (void)c;
    const uint64_t t0 = 100 * S;   // the mouse last moved (or the window opened) at t0
    CHECK_EQ(desktop_cursor_rule(1, 1, 0, t0 + 2 * S, t0, NEVER), 0);                    // resting 2 s: shown
    CHECK_EQ(desktop_cursor_rule(1, 1, 0, t0 + DESKTOP_CURSOR_STILL_NS - 1, t0, NEVER), 0);
    CHECK_EQ(desktop_cursor_rule(1, 1, 0, t0 + DESKTOP_CURSOR_STILL_NS, t0, NEVER), 1);   // 2.5 s: hidden
    CHECK_EQ(desktop_cursor_rule(1, 1, 0, t0 + S / 2, t0, S / 4), 1);   // a controller used after the mouse moved
    CHECK_EQ(desktop_cursor_rule(1, 1, 0, t0 + S / 2, t0, S), 0);       // used before it moved: the mouse wins
    CHECK_EQ(desktop_cursor_rule(1, 1, 0, t0, t0, 0), 0);               // the same instant: shown
    CHECK_EQ(desktop_cursor_rule(0, 1, 0, t0 + 60 * S, t0, 0), 0);      // cursor-hide 0
    CHECK_EQ(desktop_cursor_rule(1, 0, 0, t0 + 60 * S, t0, 0), 0);      // the window behind another program
    CHECK_EQ(desktop_cursor_rule(1, 1, 1, t0 + 60 * S, t0, 0), 0);      // the settings menu open
    CHECK_EQ(desktop_cursor_rule(1, 1, 0, t0 - S, t0, 0), 0);           // a movement stamped after now (racing reads)
}

// ---- keep-awake: only with the option on and the window in front, not minimized
static void t_awake_rule(Cpu *c) {
    (void)c;
    CHECK_EQ(desktop_awake_rule(1, 1, 0), 1);
    CHECK_EQ(desktop_awake_rule(0, 1, 0), 0);   // keep-awake 0
    CHECK_EQ(desktop_awake_rule(1, 0, 0), 0);   // behind another program
    CHECK_EQ(desktop_awake_rule(1, 1, 1), 0);   // minimized (Windows can leave the focus on a minimized window)
    CHECK_EQ(desktop_awake_rule(1, 0, 1), 0);
}

// ---- the two rows apply at once: the menu's change reaches the copies the desktop thread reads, and a restore puts
// the defaults (both on) back
static const char *no_env(void *ctx, const char *name) {
    (void)ctx, (void)name;
    return NULL;
}

static void t_appliers(Cpu *c) {
    (void)c;
    char *argv[] = {"mtf-recomp"}, why[256];
    CfgSources src = {1, argv, ".", no_env, NULL};
    CfgStore *s = cfg_store_new(&CFG_TABLE, &src), *was = cfg_main_swap(s);
    desktop_settings();
    int cursor = -1, awake = -1;
    desktop_options(&cursor, &awake);
    CHECK(cursor == 1 && awake == 1);
    CHECK_EQ(cfg_menu_set(s, cfg_menu_row(s, "cursor-hide"), "0", why, sizeof why), CFG_SET_DONE);
    desktop_options(&cursor, &awake);
    CHECK(cursor == 0 && awake == 1);
    CHECK_EQ(cfg_menu_set(s, cfg_menu_row(s, "keep-awake"), "0", why, sizeof why), CFG_SET_DONE);
    desktop_options(&cursor, &awake);
    CHECK(cursor == 0 && awake == 0);
    CHECK(cfg_menu_restore(s, CFG_RESTORE_ALL, 0) > 0);
    desktop_options(&cursor, &awake);
    CHECK(cursor == 1 && awake == 1);
    cfg_main_swap(was);   // the test's store is kept: a module may still hold one of its strings
}

// ---- the manifest linked into this executable (tools/brand/mtf-recomp.manifest): Windows runs the process
// per-monitor DPI aware (v2) with UTF-8 as its code page. Elsewhere executables carry none: nothing to check.
static void t_manifest(Cpu *c) {
    (void)c;
    int dpi = -1, utf8 = -1;
    if (!plat_manifest_in_effect(&dpi, &utf8)) {
        rt_log("selftest: window-manifest: this system's executables carry no manifest (checked on Windows)");
        CHECK(dpi == 0 && utf8 == 0);
        return;
    }
    rt_log("selftest: window-manifest: per-monitor DPI aware v2 %d, UTF-8 code page %d", dpi, utf8);
    CHECK_EQ(dpi, 1);
    CHECK_EQ(utf8, 1);
}

const SelfTest st_app[] = {
    {"window-cursor-rule", NULL, t_cursor_rule},
    {"window-awake-rule", NULL, t_awake_rule},
    {"window-appliers", NULL, t_appliers},
    {"window-manifest", NULL, t_manifest},
    {NULL, NULL, NULL},
};
