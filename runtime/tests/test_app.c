// Self-tests of the composition root's own rules (runtime/app): the desktop's pointer and keep-awake rules, what the
// executable's manifest made of the process, the Win32 window owner and the watchdog's hang rule. No game.
// doc: docs/dev/reference/window.md#how-to-test-it, docs/dev/reference/build.md#the-watchdog
#include <stdint.h>

#include "app/desktop.h"
#include "app/watchdog.h"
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
// the defaults (both on) back; the window-size row follows the desktop's capability
static const char *no_env(void *ctx, const char *name) {
    (void)ctx, (void)name;
    return NULL;
}

static void t_appliers(Cpu *c) {
    (void)c;
    char *argv[] = {"mtf-recomp"}, why[256];
    CfgSources src = {1, argv, ".", no_env, NULL, NULL, NULL};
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
    // the desktop's capability for window-size (plano-23 stage 2): the platform's answer (Windows: yes; Linux: not
    // under gamescope); the row shown with it while not full screen, hidden in full screen
    CHECK_EQ(cfg_store_has(s, CFG_CAP_DESKTOP_WINDOW), plat_window_sizable());
    int ws = cfg_menu_row(s, "window-size");
    CfgRowState st;
    cfg_menu_row_state(s, ws, &st);
    CHECK_EQ(st.shown, plat_window_sizable() ? CFG_SHOWN : CFG_HIDDEN_CAPABILITY);
    CHECK_EQ(cfg_menu_set(s, cfg_menu_row(s, "fullscreen"), "1", why, sizeof why), CFG_SET_DONE);
    cfg_menu_row_state(s, ws, &st);
    CHECK_EQ(st.shown, CFG_HIDDEN_SETTING);
    cfg_main_swap(was);   // the test's store is kept: a module may still hold one of its strings
}

// ---- the watchdog's hang rule: N seconds without a frame once one was presented; not before the first frame, not
// while the settings menu is open, not across a gap between two looks (the computer asleep); --hang 0 never
static void t_hang_rule(Cpu *c) {
    (void)c;
    WatchHang h = {0};
    const uint64_t hang = 10 * S;
    uint64_t t = 1000 * S;
    for (int i = 0; i < 30; i++, t += S) CHECK_EQ(watchdog_hang_step(&h, t, 0, 0, hang), 0);   // the boot: no frame
    CHECK_EQ(watchdog_hang_step(&h, t, 1, 0, hang), 0);   // the first frame arms it
    for (int i = 1; i < 10; i++) CHECK_EQ(watchdog_hang_step(&h, t + i * S, 1, 0, hang), 0);
    CHECK_EQ(watchdog_hang_step(&h, t + 10 * S, 1, 0, hang), 1);   // 10 s without another: a hang
    // a new frame sets the count back
    h = (WatchHang){0};
    t = 2000 * S;
    CHECK_EQ(watchdog_hang_step(&h, t, 5, 0, hang), 0);
    for (int i = 1; i < 10; i++) CHECK_EQ(watchdog_hang_step(&h, t + i * S, 5, 0, hang), 0);
    CHECK_EQ(watchdog_hang_step(&h, t + 10 * S, 6, 0, hang), 0);
    for (int i = 11; i < 20; i++) CHECK_EQ(watchdog_hang_step(&h, t + i * S, 6, 0, hang), 0);
    CHECK_EQ(watchdog_hang_step(&h, t + 20 * S, 6, 0, hang), 1);
    // the settings menu open for a minute in the middle: not counted
    h = (WatchHang){0};
    t = 3000 * S;
    CHECK_EQ(watchdog_hang_step(&h, t, 7, 0, hang), 0);
    for (int i = 1; i <= 5; i++) CHECK_EQ(watchdog_hang_step(&h, t + i * S, 7, 0, hang), 0);
    for (int i = 6; i <= 65; i++) CHECK_EQ(watchdog_hang_step(&h, t + i * S, 7, 1, hang), 0);
    for (int i = 66; i <= 69; i++) CHECK_EQ(watchdog_hang_step(&h, t + i * S, 7, 0, hang), 0);
    CHECK_EQ(watchdog_hang_step(&h, t + 70 * S, 7, 0, hang), 1);   // 5 s before the menu, 5 after
    // the computer asleep for an hour between two looks: not counted
    h = (WatchHang){0};
    t = 4000 * S;
    CHECK_EQ(watchdog_hang_step(&h, t, 9, 0, hang), 0);
    CHECK_EQ(watchdog_hang_step(&h, t + 3 * S, 9, 0, hang), 0);   // 3 s apart: counted (the thread was late)
    CHECK_EQ(watchdog_hang_step(&h, t + 3603 * S, 9, 0, hang), 0);   // an hour apart: not counted
    for (int i = 1; i < 7; i++) CHECK_EQ(watchdog_hang_step(&h, t + (3603 + i) * S, 9, 0, hang), 0);
    CHECK_EQ(watchdog_hang_step(&h, t + 3610 * S, 9, 0, hang), 1);   // 3 + 7 s
    // --hang 0: never
    h = (WatchHang){0};
    CHECK_EQ(watchdog_hang_step(&h, S, 1, 0, 0), 0);
    CHECK_EQ(watchdog_hang_step(&h, 1000 * S, 1, 0, 0), 0);
    for (int i = 2; i < 600; i++) CHECK_EQ(watchdog_hang_step(&h, (1000 + i) * S, 1, 0, 0), 0);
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

#ifdef _WIN32
static void owner_key(void *ctx, PlatKey k) {
    if (k == PLAT_KEY_F8) __atomic_store_n((uint32_t *)ctx, plat_thread_id(), __ATOMIC_RELEASE);
}

// doc: docs/dev/reference/window.md#window-thread
static void t_window_owner(Cpu *c) {
    (void)c;
    char why[256];
    plat_window_focus_on_open(0);
    for (int pass = 0; pass < 2; pass++) {
        PlatWindow *w = plat_window_open("MTF window test", 320, 180, why, sizeof why);
        CHECK(w != NULL);
        if (!w) {
            rt_say("selftest: window-owner: %s", why);
            break;
        }
        int width, height;
        CHECK(plat_window_pump(w));
        CHECK(plat_window_resize(w, 352, 198, 1));
        plat_window_size(w, &width, &height);
        CHECK(width > 0 && height > 0);
        CHECK(!plat_window_resized_by_hand(w, &width, &height));
        uint32_t reporter = 0;
        plat_key_observe(owner_key, &reporter);
        CHECK(plat_window_test_messages(w));
        uint64_t until = plat_now_ns() + 2 * S;
        // No pumping while awaiting the key. The caller can be busy presenting a picture.
        while (!__atomic_load_n(&reporter, __ATOMIC_ACQUIRE) && plat_now_ns() < until) plat_sleep_ns(1000000);
        uint32_t tid = __atomic_load_n(&reporter, __ATOMIC_ACQUIRE);
        CHECK(tid && tid != plat_thread_id());
        while (plat_window_pump(w) && plat_now_ns() < until) plat_sleep_ns(1000000);
        CHECK(!plat_window_pump(w));
        CHECK(!plat_key_down(PLAT_KEY_F8));
        plat_key_observe(NULL, NULL);
        plat_window_close(w);
        PlatWindowState state;
        plat_window_state(&state);
        CHECK(!state.open);
    }
    plat_window_focus_on_open(cfg_bool("window-focus"));
}
#endif

const SelfTest st_app[] = {
#ifdef _WIN32
    {"window-owner", NULL, t_window_owner},
#endif
    {"window-cursor-rule", NULL, t_cursor_rule},
    {"window-awake-rule", NULL, t_awake_rule},
    {"window-appliers", NULL, t_appliers},
    {"window-manifest", NULL, t_manifest},
    {"watchdog-hang-rule", NULL, t_hang_rule},
    {NULL, NULL, NULL},
};
