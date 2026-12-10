// Self-tests of the settings menu (runtime/ui): the CPU drawing against the golden picture, the menu's model, its
// controls, the overlay's mailbox, and the appliers of the settings it makes live. doc: docs/dev/reference/ui.md#how-to-test-it
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "backend/gfx_overlay.h"
#include "base/cfg.h"
#include "base/cfg_menu.h"
#include "base/cfg_store.h"
#include "base/log.h"
#include "base/perf_frames.h"
#include "input/pad.h"
#include "platform/platform.h"
#include "selftest.h"
#include "stb_image.h"
#include "ui/ui_input.h"
#include "ui/ui_main.h"
#include "ui/ui_menu.h"
#include "ui/ui_render.h"
#include "ui/ui_strings.h"
#include "vk/vk_backend.h"
#include "vk/vk_int.h"

// ---- the golden picture: the scene drawn now against docs/images/ui-golden.png, within a tolerance (the float
// rounding of another compiler or CPU moves an edge pixel or two, never the picture)
#define GOLDEN_MAX_OFF 24        // a channel further than this from the golden one makes the pixel "off"
#define GOLDEN_OFF_SHARE 0.002   // at most 0.2% of the pixels off
#define GOLDEN_MEAN 0.6          // and the mean difference per channel at most this

// The file at `rel` in the nearest folder above the executable that has it.
static int project_file(const char *rel, char *out, size_t cap) {
    char d[1024];
    if (!plat_exe_dir(d, sizeof d)) return 0;
    for (int up = 0; up < 6; up++) {
        snprintf(out, cap, "%s/%s", d, rel);
        if (plat_file_exists(out)) return 1;
        char *s = strrchr(d, '/'), *b = strrchr(d, '\\');
        if (b > s) s = b;
        if (!s) break;
        *s = 0;
    }
    return 0;
}

void st_golden_fonts(void) {
    CfgStore *run = cfg_main();   // the project's font set (an earlier test points font-dir at its own fonts)
    cfg_set("font-dir", cfg_store_default(run, cfg_store_find(run, "font-dir")), "self-tests");
}

void st_golden_check(const char *name, const uint8_t *now, uint32_t want_w, uint32_t want_h, const char *rel) {
    char path[1200];
    uint64_t n = 0;
    uint8_t *file = project_file(rel, path, sizeof path) ? plat_file_read(path, &n) : NULL;
    int w = 0, h = 0, comp = 0;
    uint8_t *gold = file ? stbi_load_from_memory(file, (int)n, &w, &h, &comp, 3) : NULL;
    if (!gold) rt_say("selftest: %s: %s cannot be read", name, rel);
    CHECK(gold != NULL);
    CHECK_EQ(w, want_w);
    CHECK_EQ(h, want_h);
    if (now && gold && w == (int)want_w && h == (int)want_h) {
        uint64_t off = 0, sum = 0, px = (uint64_t)w * (uint64_t)h;
        for (uint64_t i = 0; i < px; i++) {
            int worst = 0;
            for (int k = 0; k < 3; k++) {
                int d = abs((int)now[i * 3 + k] - (int)gold[i * 3 + k]);
                sum += (uint64_t)d;
                if (d > worst) worst = d;
            }
            off += worst > GOLDEN_MAX_OFF;
        }
        double mean = (double)sum / (double)(px * 3);
        rt_log("selftest: %s: %llu of %llu pixels off by more than %d, mean difference %.3f", name,
               (unsigned long long)off, (unsigned long long)px, GOLDEN_MAX_OFF, mean);
        CHECK((double)off <= GOLDEN_OFF_SHARE * (double)px);
        CHECK(mean <= GOLDEN_MEAN);
    }
    stbi_image_free(gold);
    free(file);
}

static void t_golden(Cpu *c) {
    (void)c;
    char why[256];
    uint8_t *now = malloc((size_t)UI_GOLDEN_W * UI_GOLDEN_H * 3);
    CHECK(now != NULL);
    if (!now) return;
    st_golden_fonts();
    int drawn = ui_render_golden(now, UI_GOLDEN_W, UI_GOLDEN_H, why, sizeof why);
    if (!drawn) rt_say("selftest: ui-golden: %s (the font set: uv run python tools/fonts/build_fonts.py)", why);
    CHECK(drawn);
    st_golden_check("ui-golden", drawn ? now : NULL, UI_GOLDEN_W, UI_GOLDEN_H, "docs/images/ui-golden.png");
    free(now);
}

// ---- the menu's model on a store of the run's table (no settings file: nothing is written)
static const char *no_env(void *ctx, const char *name) {
    (void)ctx, (void)name;
    return NULL;
}

static CfgStore *fresh_store(void) {
    char *argv[] = {"mtf-recomp"};
    CfgSources src = {1, argv, ".", no_env, NULL};
    return cfg_store_new(&CFG_TABLE, &src);
}

static const char *value_of(CfgStore *s, const char *row) {
    static CfgRowState st;
    cfg_menu_row_state(s, cfg_menu_row(s, row), &st);
    return st.value;
}

static int focused_row(UiMenu *m) {
    int f = m->level[m->depth - 1].focus;
    return f >= 0 && f < m->nitems && m->items[f].kind == UI_IT_ROW ? m->items[f].index : -1;
}

static void act(UiMenu *m, UiActKind k, int arg) {
    ui_menu_act(m, (UiAct){k, arg, 0}, 1);
    ui_menu_refresh(m, 1);
}

static int refuse_taken(void *ctx, const CfgStore *s, const char *key, const char *value, char *why, size_t cap) {
    (void)ctx, (void)s, (void)key;
    if (strcmp(value, "keyboard")) return 1;
    return snprintf(why, cap, "[controller-taken] player1 and player2 both name the controller keyboard"), 0;
}

static void t_menu(Cpu *c) {
    (void)c;
    ui_strings_language("en");
    CfgStore *s = fresh_store();
    UiMenu m = {0};
    ui_menu_init(&m, s);
    int tabs[UI_MAX_TABS];
    CHECK_EQ(m.ntabs, cfg_menu_tabs(s, tabs, UI_MAX_TABS));
    ui_menu_refresh(&m, 1);
    CHECK_EQ(focused_row(&m), cfg_menu_row(s, "fullscreen"));   // the first row of the first tab
    act(&m, UI_ACT_RIGHT, 0);
    CHECK(!strcmp(value_of(s, "fullscreen"), "1"));
    CHECK_EQ(m.changes, 1);
    act(&m, UI_ACT_DEFAULT, 0);                                // X / Backspace: the game's default again
    CHECK(!strcmp(value_of(s, "fullscreen"), "0"));
    act(&m, UI_ACT_DOWN, 0);
    CHECK_EQ(focused_row(&m), cfg_menu_row(s, "present-mode"));
    act(&m, UI_ACT_ACCEPT, 0);                                 // A on a choice row takes the next choice
    CHECK(!strcmp(value_of(s, "present-mode"), "mailbox"));   // the default is fifo; auto comes before it
    CHECK_EQ(ui_menu_restart_count(&m), 0);                     // both live: nothing waits
    act(&m, UI_ACT_RESTORE_TAB, 0);
    CHECK_EQ(m.dialog, UI_DLG_RESTORE);
    CHECK_EQ(m.answer, 1);                                      // Cancel is the safe answer, focused first
    act(&m, UI_ACT_LEFT, 0);
    act(&m, UI_ACT_ACCEPT, 0);
    CHECK_EQ(m.dialog, UI_DLG_NONE);
    CHECK(!strcmp(value_of(s, "present-mode"), "fifo"));
    CHECK(m.note[0] != 0);
    act(&m, UI_ACT_TAB_NEXT, 0);                               // Sound
    CHECK(!strcmp(cfg_store_table(s)->pages[ui_menu_page(&m)].id, "sound"));
    act(&m, UI_ACT_RIGHT, 0);                                  // audio-output: a restart row
    CHECK_EQ(ui_menu_restart_count(&m), 1);
    act(&m, UI_ACT_BACK, 0);
    CHECK_EQ(m.dialog, UI_DLG_RESTART);
    CHECK(!m.want_close);
    act(&m, UI_ACT_ANSWER, 1);                                 // Later
    CHECK(m.want_close && !m.want_restart && m.restart_later);
    ui_menu_opened(&m);
    act(&m, UI_ACT_TAB_PREV, 0);
    act(&m, UI_ACT_TAB_PREV, 0);                               // wraps: Sound -> Graphics -> Advanced
    CHECK(!strcmp(cfg_store_table(s)->pages[ui_menu_page(&m)].id, "advanced"));
    // a link opens its page; Close from there asks about the waiting restart, Restart now says so
    act(&m, UI_ACT_TAB, 2);                                    // Controls: its first row is the Players link
    act(&m, UI_ACT_ACCEPT, 0);
    CHECK_EQ(m.depth, 2);
    CHECK(!strcmp(cfg_store_table(s)->pages[ui_menu_page(&m)].id, "players"));
    // a module's refusal shows the menu's own text for its code
    cfg_store_check(s, "player2", refuse_taken, NULL);
    while (focused_row(&m) != cfg_menu_row(s, "player2") && m.level[1].focus < m.nitems - 1) act(&m, UI_ACT_DOWN, 0);
    CHECK_EQ(focused_row(&m), cfg_menu_row(s, "player2"));
    CHECK(!ui_menu_set(&m, cfg_menu_row(s, "player2"), "keyboard", 1));
    CHECK(!strcmp(m.note, ui_str("ui.refused.controller-taken")));
    act(&m, UI_ACT_CLOSE, 0);
    CHECK_EQ(m.depth, 1);
    CHECK_EQ(m.dialog, UI_DLG_RESTART);
    act(&m, UI_ACT_ACCEPT, 0);                                 // Restart now (focused first)
    CHECK(m.want_close && m.want_restart);
    ui_menu_free(&m);
    cfg_store_free(s);
}

// ---- the controls: what each key, button and click becomes
static int acts_of(UiInput *in, UiMenu *m, UiDevices *d, uint64_t t, UiAct *out) {
    return ui_input_frame(in, m, d, t, out, 16);
}

static void t_input(Cpu *c) {
    (void)c;
    UiMenu m = {0};
    UiInput in = {0};
    UiDevices d = {0};
    UiAct a[16];
    ui_input_reset(&in, &d);
    d.key[PLAT_KEY_ENTER] = 1;
    CHECK_EQ(acts_of(&in, &m, &d, 0, a), 1);
    CHECK_EQ(a[0].kind, UI_ACT_ACCEPT);
    CHECK_EQ(acts_of(&in, &m, &d, 1, a), 0);                    // held: once
    d.key[PLAT_KEY_ENTER] = 0, d.key[PLAT_KEY_ESCAPE] = 1;
    CHECK(acts_of(&in, &m, &d, 2, a) == 1 && a[0].kind == UI_ACT_BACK);
    d.key[PLAT_KEY_ESCAPE] = 0, d.key[PLAT_KEY_F1] = 1;
    CHECK(acts_of(&in, &m, &d, 3, a) == 1 && a[0].kind == UI_ACT_CLOSE);
    d.key[PLAT_KEY_F1] = 0, d.key[PLAT_KEY_LSHIFT] = 1, d.key[PLAT_KEY_TAB] = 1;
    CHECK(acts_of(&in, &m, &d, 4, a) == 1 && a[0].kind == UI_ACT_TAB_PREV);
    d.key[PLAT_KEY_LSHIFT] = d.key[PLAT_KEY_TAB] = 0, d.key[PLAT_KEY_E] = 1;
    CHECK(acts_of(&in, &m, &d, 5, a) == 1 && a[0].kind == UI_ACT_TAB_NEXT);
    d.key[PLAT_KEY_E] = 0, d.key[PLAT_KEY_BACKSPACE] = 1;
    CHECK(acts_of(&in, &m, &d, 6, a) == 1 && a[0].kind == UI_ACT_DEFAULT);
    d.key[PLAT_KEY_BACKSPACE] = 0;
    CHECK_EQ(in.used, UI_USED_KEYBOARD);
    // a held direction: once, then after 380 ms every 90 ms
    d.key[PLAT_KEY_DOWN] = 1;
    CHECK(acts_of(&in, &m, &d, 1000000000ull, a) == 1 && a[0].kind == UI_ACT_DOWN);
    CHECK_EQ(acts_of(&in, &m, &d, 1300000000ull, a), 0);
    CHECK_EQ(acts_of(&in, &m, &d, 1380000000ull, a), 1);
    CHECK_EQ(acts_of(&in, &m, &d, 1400000000ull, a), 0);
    CHECK_EQ(acts_of(&in, &m, &d, 1470000000ull, a), 1);
    d.key[PLAT_KEY_DOWN] = 0;
    acts_of(&in, &m, &d, 1500000000ull, a);
    // a controller: A, B, X, Y, L, R; Plus and Minus together close; the prompts follow it
    d.pad[3] = (UiPad){PAD_A, 0, 0, 1, "xbox"};
    CHECK(acts_of(&in, &m, &d, 2000000000ull, a) == 1 && a[0].kind == UI_ACT_ACCEPT);
    CHECK(in.used == UI_USED_PAD && !strcmp(in.pad_family, "xbox"));
    d.pad[3].buttons = PAD_Y;
    CHECK(acts_of(&in, &m, &d, 2100000000ull, a) == 1 && a[0].kind == UI_ACT_RESTORE_TAB);
    d.pad[3].buttons = PAD_R;
    CHECK(acts_of(&in, &m, &d, 2200000000ull, a) == 1 && a[0].kind == UI_ACT_TAB_NEXT);
    d.pad[3].buttons = PAD_PLUS | PAD_MINUS;
    CHECK(acts_of(&in, &m, &d, 2300000000ull, a) == 1 && a[0].kind == UI_ACT_CLOSE);
    d.pad[3].buttons = 0, d.pad[3].ly = PAD_STICK_MAX;            // the stick past half: up
    CHECK(acts_of(&in, &m, &d, 2400000000ull, a) == 1 && a[0].kind == UI_ACT_UP);
    d.pad[3].ly = 0;
    acts_of(&in, &m, &d, 2500000000ull, a);
    // the key dialog takes the next key as the button's; Esc cancels
    m.dialog = UI_DLG_KEY;
    d.key[PLAT_KEY_G] = 1;
    CHECK(acts_of(&in, &m, &d, 2600000000ull, a) == 1 && a[0].kind == UI_ACT_KEY && a[0].arg == PLAT_KEY_G);
    d.key[PLAT_KEY_G] = 0;
    m.dialog = UI_DLG_NONE;
    // the mouse: virtual units from pixels through the list's mapping; a click on a value's right arrow steps it
    m.hits[0] = (UiHit){100, 100, 400, 46, UI_HIT_ITEM, 5};
    m.hits[1] = (UiHit){460, 100, 30, 46, UI_HIT_RIGHT, 5};
    m.nhits = 2;
    d.scale = 0.5f, d.ox = 10, d.oy = 0;
    d.mouse = (PlatMouse){10 + 470 / 2, 120 / 2, 1, 1, 0};
    CHECK(acts_of(&in, &m, &d, 2700000000ull, a) >= 1);
    CHECK(a[0].kind == UI_ACT_CLICK && a[0].arg == 5 && a[0].arg2 == 1);
    d.mouse.buttons = 0, d.mouse.wheel = -1;
    CHECK(acts_of(&in, &m, &d, 2800000000ull, a) == 1 && a[0].kind == UI_ACT_SCROLL && a[0].arg == -1);
}

// ---- the mailbox: the producer never waits; the consumer takes the newest copy once
static void t_mailbox(Cpu *c) {
    (void)c;
    OvMailbox mb = {0};
    OvVertex v[3] = {{0, 0, 0, 0, 1}, {1, 0, 0, 0, 2}, {0, 1, 0, 0, 3}};
    uint32_t idx[3] = {0, 1, 2};
    OvCmd cmd = {0, 3, {0, 0, 8, 8}, OV_TEX_ATLAS};
    OvList l = {8, 8, v, idx, &cmd, 3, 3, 1, {NULL, NULL}};
    CHECK(ov_mailbox_take(&mb) == NULL);
    ov_mailbox_put(&mb, &l);
    v[0].rgba = 99;                                            // the caller's list may change at once
    l.nv = 2;
    ov_mailbox_put(&mb, &l);                                   // a newer one before the consumer looked
    OvCopy *got = ov_mailbox_take(&mb);
    CHECK(got != NULL && !got->hidden);
    CHECK(got && got->list.nv == 2 && got->list.v[0].rgba == 99);
    CHECK(ov_mailbox_take(&mb) == NULL);                       // nothing new
    ov_mailbox_put(&mb, NULL);
    got = ov_mailbox_take(&mb);
    CHECK(got && got->hidden);
    for (int i = 0; i < 3; i++) ov_mailbox_put(&mb, &l), ov_mailbox_take(&mb);   // each of the three copies grown
    uint64_t allocs = mb.allocs;
    for (int i = 0; i < 100; i++) ov_mailbox_put(&mb, &l), ov_mailbox_take(&mb);
    CHECK_EQ(mb.allocs, allocs);                               // a steady list allocates nothing
    ov_mailbox_free(&mb);
    OvStats st;
    gfx_null_overlay.stats(&st);
    uint32_t w = 1, h = 1;
    CHECK_EQ(gfx_null_overlay.target(&w, &h), 0);
    CHECK_EQ(st.drawn, 0);
}

// ---- the appliers: each live row of the menu reaches its module at once
static void t_appliers(Cpu *c) {
    (void)c;
    CfgStore *s = fresh_store(), *was = cfg_main_swap(s);
    vk_present_settings();
    vk_live_settings();
    ui_settings();
    char why[256];
    int mode, full, remake;
#define SET(row, v) CHECK_EQ(cfg_menu_set(s, cfg_menu_row(s, row), v, why, sizeof why), CFG_SET_DONE)
    SET("present-mode", "auto");
    vk_present_wanted(&mode, &full, &remake);
    CHECK_EQ(mode, VK_PM_AUTO);
    SET("present-mode", "immediate");
    vk_present_wanted(&mode, &full, &remake);
    CHECK(mode == VK_PM_IMMEDIATE && remake == 1);             // the swapchain is made again with the other mode
    SET("present-mode", "mailbox");
    SET("fullscreen", "1");
    vk_present_wanted(&mode, &full, &remake);
    CHECK(full == 1 && mode == VK_PM_MAILBOX);
    SET("vk-mem-trim", "0");
    CHECK_EQ(vk_mem_trim_set(-1), 0);
    SET("vk-indirect-draws", "0");
    CHECK_EQ(vk_indirect_set(-1), 0);
    SET("vk-viewport-fix", "0");
    CHECK_EQ(vk_viewport_fix_set(-1), 0);
    SET("vk-translate", "2");
    CHECK_EQ(g_vkcfg.translate, 2);
    SET("vk-serial", "1");
    CHECK_EQ(g_vkcfg.serial, 1);
    SET("menu-size", "large");
    CHECK_EQ(ui_size_percent(), 125);
    SET("perf-monitor", "breakdown");   // the monitor's level, and its frame ring recording
    CHECK(ui_perf_mode() == UI_PERF_BREAKDOWN && perf_frames_on() == 1);
    SET("perf-position", "bottom-left");
    CHECK_EQ(ui_perf_corner(), UI_PERF_BOTTOM_LEFT);
    // back to the defaults, which the modules then hold again
    CHECK(cfg_menu_restore(s, CFG_RESTORE_ALL, 0) > 0);
    vk_present_wanted(&mode, &full, &remake);
    CHECK(mode == VK_PM_FIFO && full == 0);
    CHECK(vk_mem_trim_set(-1) == 1 && vk_indirect_set(-1) == 1 && vk_viewport_fix_set(-1) == 1);
    CHECK(g_vkcfg.translate == 1 && g_vkcfg.serial == 0 && ui_size_percent() == 100);
    CHECK(ui_perf_mode() == UI_PERF_OFF && ui_perf_corner() == UI_PERF_TOP_RIGHT && perf_frames_on() == 0);
#undef SET
    cfg_main_swap(was);   // the test's store is kept: a module may still hold one of its strings
}

const SelfTest st_ui[] = {
    {"ui-golden", NULL, t_golden},
    {"ui-menu", NULL, t_menu},
    {"ui-input", NULL, t_input},
    {"ui-mailbox", NULL, t_mailbox},
    {"ui-appliers", NULL, t_appliers},
    {NULL, NULL, NULL},
};
