// Self-tests of the composition root's own rules (runtime/app): the desktop's pointer and keep-awake rules, what the
// executable's manifest made of the process, the Win32 window owner and the watchdog's hang rule. No game.
// doc: docs/dev/reference/window.md#how-to-test-it, docs/dev/reference/build.md#the-watchdog
#include <stdint.h>

#include "base/picture_shape.h"
#include "override/overrides.h"
#include "app/desktop.h"
#include "app/prepare.h"
#include "app/watchdog.h"
#include "base/cfg.h"
#include "base/cfg_menu.h"
#include "base/cfg_store.h"
#include "base/log.h"
#include "platform/platform.h"
#include "selftest.h"
#include "vk/vk_int.h"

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

static int raised_soon(int want) {   // the window's own thread changes it: at most 2 s
    for (uint64_t until = plat_now_ns() + 2 * S; plat_priority_raised() != want && plat_now_ns() < until;)
        plat_sleep_ns(1000000);
    return plat_priority_raised() == want;
}

// The process above normal only while its window has the focus. doc: docs/dev/reference/threads.md#the-process-priority
static void t_cpu_priority(Cpu *c) {
    (void)c;
    char why[256];
    CHECK(!plat_priority_raised());
    CHECK(plat_priority_policy(PLAT_PRIORITY_ALWAYS) && plat_priority_raised());   // no window needed
    CHECK(plat_priority_policy(PLAT_PRIORITY_FOCUS) && !plat_priority_raised());   // no window: normal
    plat_window_focus_on_open(0);
    PlatWindow *w = plat_window_open("MTF priority test", 320, 180, why, sizeof why);
    CHECK(w != NULL);
    if (w) {
        CHECK(!plat_priority_raised());   // open behind the others
        CHECK(plat_window_test_focus(w, 1) && raised_soon(1));
        CHECK(plat_window_test_focus(w, 0) && raised_soon(0));
        CHECK(plat_window_test_focus(w, 1) && raised_soon(1));
        CHECK(plat_priority_policy(PLAT_PRIORITY_NORMAL) && !plat_priority_raised());
        CHECK(plat_priority_policy(PLAT_PRIORITY_FOCUS) && plat_priority_raised());   // the focus is still there
        plat_window_close(w);
        CHECK(!plat_priority_raised());   // closed with the focus
    }
    plat_priority_policy(PLAT_PRIORITY_NORMAL);
    plat_window_focus_on_open(cfg_bool("window-focus"));
}
#endif

// ---- the progress bar of the graphics made ahead: by time at a start, by count in Setup, 100 only at the end
static void t_prepare_percent(Cpu *c) {
    (void)c;
    VkPreparation p = {.loading = 1};
    CHECK_EQ(prepare_percent(&p, 0), 0);
    p = (VkPreparation){.loading = 1, .listed = 2959, .processed = 2959, .motion_total = 957, .motion_done = 957,
                        .shaders_total = 35045, .shaders_done = 26505, .programs = 50381};
    CHECK_EQ(prepare_percent(&p, 1), 7);    // Setup still has every program to make
    p.shaders_done = p.shaders_total, p.loading = 0, p.programs_done = p.programs;
    CHECK_EQ(prepare_percent(&p, 1), 99);   // over, but not said yet
    p = (VkPreparation){.listed = 2959, .processed = 1500, .motion_total = 957, .motion_done = 458,
                        .shaders_total = 700, .shaders_done = 700};
    CHECK_EQ(prepare_percent(&p, 0), 57);   // the quick translations are over, half of the pipelines are not
    p.processed = p.listed, p.motion_done = p.motion_total;
    CHECK_EQ(prepare_percent(&p, 0), 99);
    p = (VkPreparation){.listed = 10, .processed = 5};   // without the pack or the programs, what there is counts whole
    CHECK_EQ(prepare_percent(&p, 0), 50);
    CHECK_EQ(prepare_percent(&p, 1), 50);
    p = (VkPreparation){0};
    CHECK_EQ(prepare_percent(&p, 0), 0);
}

static void t_prepare_glide(Cpu *c) {
    (void)c;
    float x = 0;
    for (int i = 0; i < 60; i++) {
        float next = prepare_glide(x, 80, 16000000);
        CHECK(next >= x && next <= 80);
        x = next;
    }
    CHECK(x > 79.9f);                               // there within a second
    CHECK(prepare_glide(x, 40, 16000000) == x);     // never back
}

// ---- the monitor and the full-screen mode: what a value names. doc: docs/dev/reference/window.md#the-monitor
static void t_display_choice(Cpu *c) {
    (void)c;
    PlatMode m;
    CHECK(vk_display_mode_parse("borderless", &m) && !m.width && !m.hz);
    CHECK(vk_display_mode_parse("2560x1440@165", &m) && m.width == 2560 && m.height == 1440 && m.hz == 165);
    static const char *const BAD[] = {"", "1920x1080", "1920x1080@", "1920x1080@60 ", "320x200@60", "1920x1080@5", "x@"};
    for (size_t i = 0; i < sizeof BAD / sizeof *BAD; i++) CHECK(!vk_display_mode_parse(BAD[i], &m) && !m.width);
    static const PlatMode have[] = {{640, 480, 60}, {1920, 1080, 60}, {1920, 1080, 120}, {1280, 720, 60},
                                    {3440, 1440, 144}, {3440, 1440, 60}, {2560, 1440, 144}, {1920, 1200, 60}};
    const int n = sizeof have / sizeof *have;
    CHECK(vk_display_mode_pick(have, n, (PlatMode){1920, 1080, 165}, &m) && m.hz == 120);   // the nearest rate
    CHECK(vk_display_mode_pick(have, n, (PlatMode){1920, 1080, 59}, &m) && m.hz == 60);
    CHECK(!vk_display_mode_pick(have, n, (PlatMode){3840, 2160, 60}, &m));                  // never another size
    PlatMode shown[8];   // 16:9 and the desktop's own size, 720 lines or more, largest first, then fastest
    CHECK_EQ(vk_display_modes_shown(have, n, 3440, 1440, shown, 8), 6);
    CHECK(shown[0].width == 3440 && shown[0].hz == 144 && shown[1].hz == 60 && shown[2].width == 2560);
    CHECK(shown[3].hz == 120 && shown[4].hz == 60 && shown[5].height == 720);
    CHECK_EQ(vk_display_modes_shown(have, n, 3440, 1440, shown, 2), 2);
    CHECK(shown[0].width == 3440 && shown[0].hz == 144 && shown[1].width == 3440 && shown[1].hz == 60);
    static const PlatMonitor on[] = {{"a", "LG TV", 0, 0}, {"b", "Dell 27", 0, 0}};
    CHECK_EQ(vk_display_pick(on, 2, "auto"), -1);
    CHECK_EQ(vk_display_pick(on, 2, "dell 27"), 1);
    CHECK_EQ(vk_display_pick(on, 2, "1"), 0);
    CHECK_EQ(vk_display_pick(on, 2, "3"), -1);
    CHECK_EQ(vk_display_pick(on, 2, "Dell"), -1);   // unplugged or renamed: the system's choice
}

// ---- a picture wider than 16:9: its size, and what the game's 2D gets. doc: docs/dev/reference/vi.md#wide-pictures
static uint32_t float_bits(float f) {
    uint32_t v;
    memcpy(&v, &f, 4);
    return v;
}

static void t_wide_picture(Cpu *c) {
    (void)c;
    uint32_t was_w, was_h, w, h;
    picture_shape_wide(&was_w, &was_h);
    CHECK_EQ(picture_shape_width("game", 1440), 2560);
    CHECK_EQ(picture_shape_width("21x9", 1440), 3440);
    CHECK_EQ(picture_shape_width("32x9", 1440), 5120);
    CHECK_EQ(picture_shape_width("anything", 1080), 1920);
    static const struct { int w, h; uint32_t width; } AUTO[] = {
        {0, 0, 2560}, {1920, 1200, 2560}, {1080, 1920, 2560}, {2560, 1440, 2560}, {3440, 1440, 3440},
        {2560, 1080, 3416}, {5120, 1440, 5120}, {7680, 1440, 5120}};   // not known, narrower, 16:9; never past 32:9
    for (size_t i = 0; i < sizeof AUTO / sizeof *AUTO; i++) {
        picture_shape_monitor(AUTO[i].w, AUTO[i].h);
        CHECK_EQ(picture_shape_width("auto", 1440), AUTO[i].width);
    }
    picture_shape_monitor(0, 0);   // nothing reads it again after the start

    picture_shape_output(2560, 1440);   // the game's own shape: every answer is the game's
    CHECK(!picture_shape_wide(&w, &h));
    CHECK_EQ(layer_shape(0x101, 0, 1), 0);
    CHECK_EQ(layer_shape(0x10B, 0, 1), 0);
    CHECK_EQ(layer_rect_bits(1280, LAYER_WIDTH_INT), 1280);
    CHECK_EQ(layer_side(2), 2);
    CHECK_EQ(hud_width(2560), 2560);
    CHECK_EQ(pane_scale_bits(float_bits(10), float_bits(2560), float_bits(1440)), float_bits(10));
    layer_done();

    picture_shape_output(5120, 1440);
    CHECK(picture_shape_wide(&w, &h) && w == 5120 && h == 1440);
    CHECK_EQ(layer_shape(0x101, 0, 2), 1);   // the menus: in the whole picture, though the view is its left half
    CHECK_EQ(layer_rect_bits(2560, LAYER_WIDTH_INT), 5120);
    CHECK_EQ(layer_rect_bits(float_bits(2560), LAYER_WIDTH_FLOAT), float_bits(5120));
    CHECK_EQ(layer_rect_bits(7, LAYER_X), 0);
    CHECK_EQ(layer_side(1), 0);
    layer_done();
    CHECK_EQ(layer_shape(0x10B, 0, 1), 1);   // the notice about the controllers
    CHECK_EQ(layer_rect_bits(2560, LAYER_WIDTH_INT), 5120);
    layer_done();
    CHECK_EQ(layer_shape(0x10C, 0, 1), 1);   // the loading ball
    layer_done();
    CHECK_EQ(layer_shape(0x2A, 0, 1), 0);    // the film's skip panel: edge to edge
    layer_done();
    CHECK_EQ(layer_shape(0x20, 1, 2), 1);    // a layer the game fits itself: its own player's view
    CHECK_EQ(layer_rect_bits(2560, LAYER_WIDTH_INT), 2560);
    CHECK_EQ(layer_side(2), 2);
    layer_done();
    CHECK_EQ(layer_shape(0x102, 0, 4), 0);   // four views: left alone
    CHECK_EQ(layer_shape(0x107, 0, 1), 0);   // the stadium's screens
    CHECK_EQ(layer_shape(0x2D, 0, 1), 0);
    CHECK(picture_shape_banner());           // a banner: only its words are kept in the middle
    layer_done();
    CHECK(!picture_shape_banner());
    CHECK_EQ(hud_width(5120), 2560);
    CHECK_EQ(hud_width(1024), 1024);         // a texture of its own
    CHECK_EQ(pane_scale_bits(float_bits(10), float_bits(5120), float_bits(1440)), float_bits(5));
    CHECK_EQ(pane_scale_bits(float_bits(10), float_bits(512), float_bits(512)), float_bits(10));
    picture_shape_output(was_w, was_h);
}

const SelfTest st_app[] = {
#ifdef _WIN32
    {"window-owner", NULL, t_window_owner},
    {"cpu-priority", NULL, t_cpu_priority},
#endif
    {"display-choice", NULL, t_display_choice},
    {"wide-picture", NULL, t_wide_picture},
    {"window-cursor-rule", NULL, t_cursor_rule},
    {"window-awake-rule", NULL, t_awake_rule},
    {"window-appliers", NULL, t_appliers},
    {"window-manifest", NULL, t_manifest},
    {"watchdog-hang-rule", NULL, t_hang_rule},
    {"prepare-percent", NULL, t_prepare_percent},
    {"prepare-glide", NULL, t_prepare_glide},
    {NULL, NULL, NULL},
};
