// The settings menu over the game (see ui_main.h). doc: docs/dev/reference/ui.md#how-it-works
//
// While closed the menu's thread waits on a condition: nothing runs per frame (the present path reads one atomic,
// vk_overlay.c). F1 (the window's key observer) and Plus with Minus on a controller (the controllers' filter, hid's
// thread) wake it. While open it reads the devices, acts, draws the menu into a draw list and hands an immutable copy
// to the overlay about 60 times a second; the controllers are held from the game, and the game is told it lost the
// focus as the console's HOME tells it (applet.c), unless a LAN or online session is active. The same thread draws the
// controller applet's screen while the applet is in front (it wakes the thread at each change), under the menu when
// both are up: the overlay has one producer.
#include "ui_main.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "backend/gfx_overlay.h"
#include "base/cfg.h"
#include "base/cfg_hooks.h"
#include "base/log.h"
#include "input/input.h"
#include "input/pad.h"
#include "input/pad_map.h"
#include "platform/platform.h"
#include "services/applet_controller.h"
#include "services/pl_buttons.h"
#include "services/services.h"
#include "ui_applet.h"
#include "ui_font.h"
#include "ui_image.h"
#include "ui_input.h"
#include "ui_strings.h"
#include "ui_view.h"

#define FRAME_NS 16666667ull

static struct {
    PlatMutex lock;              // the requests below
    PlatCond cond;
    int want_open, want_fullscreen, want_applet, stop;
    int open;                    // atomic: the menu is open (the filter holds the controllers)
    PlatMutex pads_lock;         // the controllers' last samples (the filter writes them on hid's thread)
    UiPad pads[UI_PADS];
    uint8_t combo[UI_PADS];      // Plus and Minus were both held at the slot's last sample
    uint32_t guard;              // atomic: slots held from the game after the menu closed, until they are let go
    int zoom_pct;                // atomic: the menu size (menu-size: 85, 100, 125)
    PlatThread *thread;
    UiStart start;
    UiMenu menu;
    UiList list;
    UiInput input;
    int paused;                  // the game was told it lost the focus
    int applet_shown;            // the controller applet's screen is on the overlay
    uint32_t tid;                // the menu thread's id: "restart now" ends the run from it
    int started;
    uint64_t opens, frames, lists, applet_frames;
} g = {.lock = PLAT_MUTEX_INIT, .pads_lock = PLAT_MUTEX_INIT, .zoom_pct = 100};

int ui_is_open(void) { return __atomic_load_n(&g.open, __ATOMIC_ACQUIRE); }

static void wake(int *flag) {
    plat_mutex_lock(&g.lock);
    *flag = 1;
    plat_cond_signal(&g.cond);
    plat_mutex_unlock(&g.lock);
}

void ui_request_open(void) {
    if (!ui_is_open()) wake(&g.want_open);
}

// ---- the menu's own settings
static void on_language(void *ctx, const char *key, const char *value) {
    (void)ctx, (void)key;
    if (!g.started) return;   // the settings file's value: ui_start reads it
    rt_log("ui: menu language %s (menu-language=%s)", ui_strings_language(value), value);
    ui_fonts_language(ui_strings_code());
}

static void on_size(void *ctx, const char *key, const char *value) {
    (void)ctx, (void)key;
    int pct = !strcmp(value, "small") ? 85 : !strcmp(value, "large") ? 125 : 100;
    __atomic_store_n(&g.zoom_pct, pct, __ATOMIC_RELAXED);
}

int ui_size_percent(void) { return __atomic_load_n(&g.zoom_pct, __ATOMIC_RELAXED); }

void ui_settings(void) {
    cfg_watch("menu-language", on_language, NULL);
    cfg_watch("menu-size", on_size, NULL);
    on_size(NULL, "menu-size", cfg_str("menu-size"));
}   // the language is resolved at ui_start: "auto" asks the console's, which is fixed once asked (system_settings.c)

// ---- the controllers' hold (hid's sampling thread, input's lock held: record and decide only)
static int filter(void *ctx, const InputSample *s) {
    (void)ctx;
    if (s->slot < 0 || s->slot >= UI_PADS) return 0;
    const uint64_t both = PAD_PLUS | PAD_MINUS;
    int combo = (s->buttons & both) == both, open = ui_is_open();
    plat_mutex_lock(&g.pads_lock);
    g.pads[s->slot] = (UiPad){s->buttons, s->lx, s->ly, s->connected, s->family};
    int was = g.combo[s->slot];
    g.combo[s->slot] = (uint8_t)combo;
    plat_mutex_unlock(&g.pads_lock);
    if (!open && combo && !was) ui_request_open();
    if (open) return 1;
    uint32_t bit = 1u << s->slot;
    if (!(__atomic_load_n(&g.guard, __ATOMIC_RELAXED) & bit)) return 0;
    if (s->buttons) return 1;   // still held from the menu: the game does not see the press that closed it
    __atomic_and_fetch(&g.guard, ~bit, __ATOMIC_RELAXED);
    return 0;
}

// The controller applet's view changed (its thread): this thread draws it.
static void on_applet(void *ctx) {
    (void)ctx;
    wake(&g.want_applet);
}

static void on_key(void *ctx, PlatKey k) {   // the window's pump (present thread): must not block for long
    (void)ctx;
    if (k == PLAT_KEY_F1) ui_request_open();
    else if (k == PLAT_KEY_F11) wake(&g.want_fullscreen);
}

// ---- open, close
static void devices(UiDevices *d) {
    memset(d, 0, sizeof *d);
    plat_mutex_lock(&g.pads_lock);
    memcpy(d->pad, g.pads, sizeof d->pad);
    plat_mutex_unlock(&g.pads_lock);
    for (int k = 1; k < PLAT_KEY_COUNT; k++) d->key[k] = (uint8_t)plat_key_down((PlatKey)k);
    plat_mouse(&d->mouse);
    d->scale = g.list.scale, d->ox = g.list.ox, d->oy = g.list.oy;
}

static void menu_open(void) {
    g.opens++;
    ui_menu_opened(&g.menu);
    g.paused = !services_net_session_active();
    if (g.paused) applet_focus_menu(1);   // Background: what HOME gives the application
    __atomic_store_n(&g.open, 1, __ATOMIC_RELEASE);
    UiDevices d;
    devices(&d);
    ui_input_reset(&g.input, &d);
    rt_log("ui: the menu opened%s", g.paused ? "; the game was told it lost the focus (message 15, focus 3)"
                                             : " without taking the game's focus (a LAN or online session is active)");
}

static void restart(void) {
    char exe[1024];
    const char *argv[128];
    int n = 0;
    if (!plat_exe_path(exe, sizeof exe)) snprintf(exe, sizeof exe, "%s", g.start.argv[0]);
    argv[n++] = exe;
    for (int i = 1; i < g.start.argc && n < 127; i++) argv[n++] = g.start.argv[i];
    argv[n] = NULL;
    if (!plat_process_start(argv)) {
        rt_say("ui: restart: the new run did not start; this one goes on");
        return;
    }
    rt_say("ui: restart: a new run started with the same arguments; this one ends");
    if (g.start.exit_run) g.start.exit_run();
}

static void menu_close(void) {
    uint32_t held = 0;
    plat_mutex_lock(&g.pads_lock);
    for (int i = 0; i < UI_PADS; i++)
        if (g.pads[i].connected && g.pads[i].buttons) held |= 1u << i;
    plat_mutex_unlock(&g.pads_lock);
    __atomic_store_n(&g.guard, held, __ATOMIC_RELAXED);
    __atomic_store_n(&g.open, 0, __ATOMIC_RELEASE);
    if (!applet_controller_active()) gfx_overlay()->show(NULL);   // else the applet's screen is drawn next
    if (g.paused) applet_focus_menu(0);   // the focus HOME took comes back
    rt_log("ui: the menu closed%s (%u settings changed through it so far)", g.paused ? "; the game has the focus again"
                                                                                  : "", g.menu.changes);
    g.paused = 0;
    if (g.menu.want_restart) restart();
}

static void toggle_fullscreen(void) {
    int row = cfg_menu_row(g.menu.store, "fullscreen");
    CfgRowState st;
    cfg_menu_row_state(g.menu.store, row, &st);
    ui_menu_set(&g.menu, row, strcmp(st.value, "0") ? "0" : "1", plat_now_ns());
}

// ---- a frame: the controller applet's screen while it is in front, the menu over it while open
static void prompts(UiViewOptions *o) {
    o->paused = g.paused;
    o->position = !strcmp(cfg_str("face-buttons"), "position");
    o->family = g.input.used == UI_USED_PAD ? pl_buttons_family_of(g.input.pad_family) : "keyboard";
}

// The first key of the keyboard map's target (its name: "A", "B"); NULL for none.
static const char *first_key(const KeyMap *km, const char *target) {
    for (int t = 0; t < MAP_TARGETS; t++)
        if (!strcmp(pad_map_target_name(t), target))
            return km->keys[t][0] != PLAT_KEY_NONE ? pad_map_key_name(km->keys[t][0]) : NULL;
    return NULL;
}

// The applet's prompts follow player 1's controller (the keyboard: its keys for A and B in the keyboard map).
static void applet_prompts(UiAppletPrompts *p) {
    InputLook look;
    input_player1_look(&look);
    p->family = pl_buttons_family_of(look.family);
    p->position = look.face == INPUT_FACE_POSITION;
    p->key_a = p->key_b = NULL;
    if (strcmp(p->family, "keyboard")) return;
    KeyMap km;
    char why[128];
    pad_map_keyboard(cfg_str("keyboard-map"), &km, why, sizeof why);   // the defaults when it does not parse
    p->key_a = first_key(&km, "A"), p->key_b = first_key(&km, "B");
}

static void frame(void) {
    uint64_t now = plat_now_ns();
    int menu = ui_is_open();
    if (menu) {
        UiDevices d;
        devices(&d);
        UiAct acts[32];
        int n = ui_input_frame(&g.input, &g.menu, &d, now, acts, 32);
        for (int i = 0; i < n && !g.menu.want_close; i++) ui_menu_act(&g.menu, acts[i], now);
        if (g.menu.want_close) {
            menu_close();
            return;
        }
        ui_menu_refresh(&g.menu, now);
    }
    ControllerAppletView av;
    applet_controller_view(&av);
    uint32_t w = 0, h = 0;
    if (!gfx_overlay()->target(&w, &h)) return;   // no picture yet (or the window is minimised)
    ui_list_begin(&g.list, w, h, (float)__atomic_load_n(&g.zoom_pct, __ATOMIC_RELAXED) / 100.0f);
    ui_list_textures(&g.list, ui_atlas(), ui_image_sheet());
    if (av.active) {
        UiAppletPrompts ap;
        applet_prompts(&ap);
        ui_applet_draw(&g.list, &av, &ap);
        g.applet_shown = 1, g.applet_frames++;
    }
    if (menu) {
        UiViewOptions o;
        prompts(&o);
        ui_view_draw(&g.list, &g.menu, &o);
        g.frames++;
    }
    OvList v = ui_list_view(&g.list);
    gfx_overlay()->show(&v);
    g.lists++;
}

static void thread_main(void *arg) {
    (void)arg;
    __atomic_store_n(&g.tid, plat_thread_id(), __ATOMIC_RELEASE);
    for (;;) {
        plat_mutex_lock(&g.lock);
        while (!g.stop && !g.want_open && !g.want_fullscreen && !g.want_applet && !ui_is_open() &&
               !applet_controller_active())
            plat_cond_wait(&g.cond, &g.lock);
        int stop = g.stop, open = g.want_open, fs = g.want_fullscreen;
        g.want_open = g.want_fullscreen = g.want_applet = 0;
        plat_mutex_unlock(&g.lock);
        if (stop) break;
        if (fs) toggle_fullscreen();
        if (open && !ui_is_open()) menu_open();
        if (!ui_is_open() && !applet_controller_active()) {
            if (g.applet_shown) gfx_overlay()->show(NULL), g.applet_shown = 0;   // the applet is gone
            continue;
        }
        uint64_t t0 = plat_now_ns();
        frame();
        uint64_t spent = plat_now_ns() - t0;
        if (spent < FRAME_NS) plat_sleep_ns(FRAME_NS - spent);
    }
}

int ui_start(const UiStart *s) {
    char why[256];
    if (gfx_overlay() == &gfx_null_overlay) {
        rt_log("ui: no overlay to draw on (null graphics or no window): the settings menu is off");
        return 0;
    }
    if (!ui_fonts_open(why, sizeof why)) {
        rt_say("ui: the settings menu is off: %s", why);
        return 0;
    }
    rt_log("ui: menu language %s (menu-language=%s)", ui_strings_language(cfg_str("menu-language")),
           cfg_str("menu-language"));
    ui_fonts_language(ui_strings_code());
    g.start = *s;
    ui_menu_init(&g.menu, cfg_main());
    g.menu.about = s->about;
    input_filter_set(filter, NULL);
    plat_key_observe(on_key, NULL);
    if (!applet_controller_observe(on_applet, NULL)) rt_say("ui: the controller applet's screen has no observer slot");
    g.thread = plat_thread_start(thread_main, NULL, 1 << 20, "settings menu");
    if (!g.thread) {
        rt_say("ui: the settings menu's thread did not start");
        return 0;
    }
    g.started = 1;
    rt_log("ui: the settings menu is ready (F1, or Plus and Minus together on a controller)");
    return 1;
}

// From the menu's own thread (its "restart now" ends the run) the thread is told to stop but not waited for.
void ui_stop(void) {
    if (!g.started) return;
    g.started = 0;
    if (g.thread) {
        wake(&g.stop);
        if (plat_thread_id() != __atomic_load_n(&g.tid, __ATOMIC_ACQUIRE)) plat_thread_join(g.thread);
        g.thread = NULL;
    }
    uint64_t glyphs = 0, resets = 0;
    ui_font_counts(&glyphs, &resets);
    rt_log("ui: the menu opened %llu times; %llu menu frames and %llu controller-applet frames drawn, %llu lists "
           "handed over, none while neither was up (its thread waits); %llu glyphs rasterised, %llu atlas restarts; "
           "%llu draw-list growths", (unsigned long long)g.opens, (unsigned long long)g.frames,
           (unsigned long long)g.applet_frames, (unsigned long long)g.lists, (unsigned long long)glyphs,
           (unsigned long long)resets, (unsigned long long)g.list.allocs);
    input_filter_set(NULL, NULL);
    plat_key_observe(NULL, NULL);
}
