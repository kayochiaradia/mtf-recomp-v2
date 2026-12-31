// The settings menu over the game (see ui_main.h). doc: docs/dev/reference/ui.md#how-it-works
//
// While closed the menu's thread waits on a condition: nothing runs per frame (the present path reads one atomic,
// vk_overlay.c). F1 (the window's key observer) and Plus with Minus on a controller (the controllers' filter, hid's
// thread) wake it. While open it reads the devices, acts, draws the menu into a draw list and hands an immutable copy
// to the overlay about 60 times a second; the controllers are held from the game, and the game is told it lost the
// focus as the console's HOME tells it (applet.c), unless a LAN or online session is active.
//
// The performance monitor (perf-monitor.md) is drawn by the same thread on the same list: alone while the menu is
// closed (the thread then wakes 30 times a second for the graph, 4 for the texts), its head alone at the top right
// while the menu is open.
// Hidden, it costs nothing here: the thread waits as before. F10 cycles it through the perf-monitor setting.
// The controller applet draws on this same list, below the menu.
#include "ui_main.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "backend/gfx_overlay.h"
#include "base/cfg.h"
#include "base/cfg_hooks.h"
#include "base/log.h"
#include "base/perf_frames.h"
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
#include "ui_perf.h"
#include "ui_perf_source.h"
#include "ui_strings.h"
#include "ui_view.h"

#define FRAME_NS 16666667ull
#define PERF_GRAPH_NS 33333333ull    // the graph moves 30 times a second
#define PERF_TEXTS_NS 250000000ull   // the texts change 4 times a second (ui_perf_model.c)
#define PERF_LOG_NS 10000000000ull   // what the monitor shows, in the log every 10 s while shown

static struct {
    PlatMutex lock;              // the requests below
    PlatCond cond;
    int want_open, want_fullscreen, want_cycle, perf_changed, want_applet, stop;
    int open;                    // atomic: the menu is open (the filter holds the controllers)
    PlatMutex pads_lock;         // the controllers' last samples (the filter writes them on hid's thread)
    UiPad pads[UI_PADS];
    uint8_t combo[UI_PADS];      // Plus and Minus were both held at the slot's last sample
    uint32_t guard;              // under pads_lock: slots held after the menu closed, until released
    int zoom;                 // atomic: the menu size, thousandths (ui.md#the-frame)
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
    // the performance monitor: its settings (atomic), then the menu thread's own state
    int perf_mode, perf_corner;
    UiPerfModel perf;
    int perf_ready, perf_last, shown;   // its model's buffers; the mode last drawn; a list is shown now
    uint64_t perf_next, perf_since, perf_logged;
    uint64_t perf_shows, perf_shown_ns, perf_lists, perf_lines, perf_busy_ns, perf_waits, perf_waits_hidden;
} g = {.lock = PLAT_MUTEX_INIT, .pads_lock = PLAT_MUTEX_INIT, .zoom = 1000};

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
    ui_fonts_prefer(ui_strings_face());
}

static void on_size(void *ctx, const char *key, const char *value) {
    (void)ctx, (void)key;
    int k = !strcmp(value, "small") ? 867 : !strcmp(value, "large") ? 1333 : 1000;   // ui.md#the-frame
    __atomic_store_n(&g.zoom, k, __ATOMIC_RELAXED);
}

int ui_size_percent(void) { return (__atomic_load_n(&g.zoom, __ATOMIC_RELAXED) + 5) / 10; }

// The monitor's settings: its copy, the frame ring on or off, and its thread woken to show or hide it at once.
// doc: docs/dev/reference/perf-monitor.md#options
static void on_perf_mode(void *ctx, const char *key, const char *value) {
    (void)ctx, (void)key;
    UiPerfMode m = ui_perf_mode_of(value);
    __atomic_store_n(&g.perf_mode, (int)m, __ATOMIC_RELAXED);
    perf_frames_enable(m != UI_PERF_OFF);
    frame_parts_enable(m >= UI_PERF_BREAKDOWN);
    if (g.started) wake(&g.perf_changed);
}

static void on_perf_corner(void *ctx, const char *key, const char *value) {
    (void)ctx, (void)key;
    __atomic_store_n(&g.perf_corner, (int)ui_perf_corner_of(value), __ATOMIC_RELAXED);
    if (g.started) wake(&g.perf_changed);
}

UiPerfMode ui_perf_mode(void) { return (UiPerfMode)__atomic_load_n(&g.perf_mode, __ATOMIC_RELAXED); }
UiPerfCorner ui_perf_corner(void) { return (UiPerfCorner)__atomic_load_n(&g.perf_corner, __ATOMIC_RELAXED); }

void ui_settings(void) {
    cfg_watch("menu-language", on_language, NULL);
    cfg_watch("menu-size", on_size, NULL);
    cfg_watch("perf-monitor", on_perf_mode, NULL);
    cfg_watch("perf-position", on_perf_corner, NULL);
    on_size(NULL, "menu-size", cfg_str("menu-size"));
    on_perf_mode(NULL, "perf-monitor", cfg_str("perf-monitor"));
    on_perf_corner(NULL, "perf-position", cfg_str("perf-position"));
}   // the language is resolved at ui_start: "auto" asks the console's, which is fixed once asked (system_settings.c)

// ---- the controllers' hold (input's lock held, including on removal)
// doc: docs/dev/reference/ui.md#the-menus-hold
static int navigating(const UiPad *p) {
    const int32_t q = PAD_STICK_MAX / 2;
    return p->connected && (p->buttons || p->lx > q || p->lx < -q || p->ly > q || p->ly < -q);
}

static int filter(void *ctx, const InputSample *s) {
    (void)ctx;
    if (s->slot < 0 || s->slot >= UI_PADS) return 0;
    const uint64_t both = PAD_PLUS | PAD_MINUS;
    int combo = (s->buttons & both) == both;
    uint32_t bit = 1u << s->slot;
    plat_mutex_lock(&g.pads_lock);
    int open = ui_is_open();
    g.pads[s->slot] = (UiPad){s->buttons, s->lx, s->ly, s->connected, s->family};
    int was = g.combo[s->slot];
    g.combo[s->slot] = (uint8_t)combo;
    if (!navigating(&g.pads[s->slot])) g.guard &= ~bit;
    int held = (g.guard & bit) != 0;
    plat_mutex_unlock(&g.pads_lock);
    if (!open && combo && !was) ui_request_open();
    return open || held || combo;   // hide the shortcut while the menu thread wakes
}

// The controller applet's view changed (its thread): this thread draws it.
static void on_applet(void *ctx) {
    (void)ctx;
    wake(&g.want_applet);
}

static void on_key(void *ctx, PlatKey k) {   // called during input dispatch, only wake the UI
    (void)ctx;
    if (k == PLAT_KEY_F1) ui_request_open();
    else if (k == PLAT_KEY_F11) wake(&g.want_fullscreen);
    else if (k == PLAT_KEY_F10) wake(&g.want_cycle);   // perf-monitor.md#options: MK8DX's key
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

// ---- the performance monitor (the menu's thread). doc: docs/dev/reference/perf-monitor.md#how-it-works
static float zoom(void) { return (float)__atomic_load_n(&g.zoom, __ATOMIC_RELAXED) / 1000.0f; }

// The mode now, and what a change of it means: shown again (its model starts empty), hidden (its time counted).
static UiPerfMode monitor_mode(uint64_t now) {
    UiPerfMode m = g.perf_ready ? ui_perf_mode() : UI_PERF_OFF;
    if (m == (UiPerfMode)g.perf_last) return m;
    if (g.perf_last == UI_PERF_OFF) ui_perf_model_reset(&g.perf), g.perf_since = now, g.perf_shows++;
    if (m == UI_PERF_OFF) g.perf_shown_ns += now - g.perf_since;
    g.perf_last = (int)m, g.perf_logged = 0;
    return m;
}

// What the monitor shows, in the log: its first numbers after a change (once a frame came, or 3 s without one), then
// every 10 s while shown: the proof runs read it (docs/tested/settings.md).
static void monitor_log(UiPerfMode m, uint64_t now) {
    const UiPerfStats *s = &g.perf.s;
    if (g.perf_logged ? now - g.perf_logged < PERF_LOG_NS : !s->shown && now - g.perf_since < 3000000000ull) return;
    g.perf_logged = now;
    char graph[96] = "", more[960] = "";
    int over = ui_is_open();
    if (m >= UI_PERF_GRAPH && !over) {
        int with = 0;
        for (int i = 0; i < s->ncols; i++) with += s->cols[i].ms > 0;
        snprintf(graph, sizeof graph, "; graph %d of %d columns with a frame, top %.1f ms", with, s->ncols, s->top_ms);
    }
    if (m >= UI_PERF_BREAKDOWN && !over)
        snprintf(more, sizeof more, "; GPU %.2f ms, pipelines built %u, draws left out %u in 4 s; the frame: game %.2f, "
                 "renderer %.2f, waits for its threads %.2f, the render thread %.2f, the GPU %.2f, pacing %.2f ms; render "
                 "thread: %.2f, a picture slot %.2f, idle %.2f ms; to the display %.2f ms; DLSS 5 %.2f ms of the GPU; frame thread %.2f ms, %.2f cores",
                 s->gpu_ms, s->pipelines_built, s->left_out, s->part_ms[FRAME_GAME], s->part_ms[FRAME_RENDERER],
                 s->part_ms[FRAME_WAIT_THREADS], s->part_ms[FRAME_WAIT_RENDER], s->part_ms[FRAME_WAIT_GPU],
                 s->part_ms[FRAME_PACING], s->replay_ms[REPLAY_WORK], s->replay_ms[REPLAY_SLOT],
                 s->replay_ms[REPLAY_IDLE], s->shown_ms, s->neural_ms, s->thread_ms, s->cores);
    if (m == UI_PERF_DEV && !over)
        snprintf(more + strlen(more), sizeof more - strlen(more), "; VRAM %s, RAM %s, CPU %s, textures %s, draws %s, "
                 "dispatches %s, passes %s, skipped draw/compute %s, uploads %s, pipelines %s, write-backs %s, slot waits %s, submits %s; %s, %s", s->dev[0],
                 s->dev[UI_PERF_DEV_RAM], s->dev[UI_PERF_DEV_CPU], s->dev[1], s->dev[2], s->dev[3], s->dev[4],
                 s->dev[5], s->dev[6], s->dev[7], s->dev[UI_PERF_DEV_WRITES],
                 s->dev[UI_PERF_DEV_SLOTS], s->dev[UI_PERF_DEV_SUBMITS], s->render[0], s->render[1]);
    rt_log("ui: performance monitor %s at %s%s: %d FPS (%.1f measured), %.2f ms, 1%% low %.2f ms%s%s",
           ui_perf_mode_name(m), ui_perf_corner_name(over ? UI_PERF_TOP_RIGHT : ui_perf_corner()),
           over ? " (its head under the menu's banner)" : "", s->rate, s->fps, s->have_ms ? s->frame_ms : -1.0f,
           s->low_ms, graph, more);
}

// The footer's names: the processor's and the GPU's without their marks (ui_perf_hardware_name), made once.
static void monitor_stats(void) {
    static char cpu[64], gpu[160];
    UiPerfStats *s = &g.perf.s;
    if (!cpu[0] && g.menu.about.cpu[0]) ui_perf_hardware_name(cpu, sizeof cpu, g.menu.about.cpu, 1);
    if (!gpu[0] && g.menu.about.gpu[0]) ui_perf_hardware_name(gpu, sizeof gpu, g.menu.about.gpu, 0);
    s->version = g.menu.about.version, s->cpu = cpu, s->gpu = gpu, s->driver = g.menu.about.driver;
}

// The monitor alone on the list while the menu is closed, or nothing when it is hidden.
static void monitor_frame(void) {
    uint64_t now = plat_now_ns();
    UiPerfMode m = monitor_mode(now);
    if (m == UI_PERF_OFF) {
        if (g.shown) gfx_overlay()->show(NULL), g.shown = 0;
        return;
    }
    g.perf_next = now + (m >= UI_PERF_GRAPH ? PERF_GRAPH_NS : PERF_TEXTS_NS);
    uint32_t w = 0, h = 0;
    if (!gfx_overlay()->target(&w, &h)) return;   // no picture yet (or the window is minimised)
    ui_perf_model_update(&g.perf, ui_perf_source(), m, now);
    monitor_stats();
    if (!g.perf.s.shown) {   // no rate yet (or no frame for half a second): nothing drawn, as Longshot's
        if (g.shown) gfx_overlay()->show(NULL), g.shown = 0;
        monitor_log(m, now);
        return;
    }
    ui_list_begin(&g.list, w, h, zoom());
    ui_list_textures(&g.list, ui_atlas(), ui_image_sheet());
    ui_perf_draw(&g.list, &g.perf.s, m, ui_perf_corner(), 0);
    OvList v = ui_list_view(&g.list);
    gfx_overlay()->show(&v);
    g.shown = 1, g.perf_lists++;
    g.perf_busy_ns += plat_now_ns() - now;
    monitor_log(m, now);
}

// F10: the next mode, set through the menu's interface (saved and applied as a change of the row would be).
static void cycle_monitor(void) {
    int row = cfg_menu_row(g.menu.store, "perf-monitor");
    UiPerfMode was = ui_perf_mode(), next = (UiPerfMode)((was + 1) % UI_PERF_MODES);
    rt_log("ui: F10: performance monitor %s -> %s", ui_perf_mode_name(was), ui_perf_mode_name(next));
    if (row >= 0) ui_menu_set(&g.menu, row, ui_perf_mode_name(next), plat_now_ns());
}

static void menu_close(void) {
    uint32_t held = 0;
    plat_mutex_lock(&g.pads_lock);
    for (int i = 0; i < UI_PADS; i++)
        if (navigating(&g.pads[i])) held |= 1u << i;
    g.guard = held;
    __atomic_store_n(&g.open, 0, __ATOMIC_RELEASE);
    plat_mutex_unlock(&g.pads_lock);
    if (!applet_controller_active()) monitor_frame();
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
static void prompts(UiViewOptions *o, uint64_t now) {
    *o = (UiViewOptions){.pointer = g.input.used == UI_USED_MOUSE, .now_ns = now};
    const PlatMouse *ms = &g.input.last.mouse;
    o->mx = ms->inside ? ui_from_px_x(&g.list, (float)ms->x) : -1e6f;
    o->my = ui_from_px_y(&g.list, (float)ms->y);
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
    ui_list_begin(&g.list, w, h, zoom());
    ui_list_textures(&g.list, ui_atlas(), ui_image_sheet());
    if (av.active) {
        UiAppletPrompts ap;
        applet_prompts(&ap);
        ui_applet_draw(&g.list, &av, &ap);
        g.applet_shown = 1, g.applet_frames++;
    }
    if (menu) {
        UiViewOptions o;
        prompts(&o, now);
        ui_view_draw(&g.list, &g.menu, &o);
        g.frames++;
    }
    UiPerfMode pm = monitor_mode(now);
    if (menu && pm != UI_PERF_OFF) {   // its head under the menu's header at the top right (the frame time at most)
        ui_perf_model_update(&g.perf, ui_perf_source(), pm < UI_PERF_FRAMETIME ? pm : UI_PERF_FRAMETIME, now);
        monitor_stats();
        ui_perf_draw(&g.list, &g.perf.s, pm, ui_perf_corner(), 1);
        g.perf_lines++;
        monitor_log(pm, now);
    }
    OvList v = ui_list_view(&g.list);
    gfx_overlay()->show(&v);
    g.shown = 1, g.lists++;
}

// A request, or the menu open (the caller holds g.lock).
static int requested(void) {
    return g.stop || g.want_open || g.want_fullscreen || g.want_cycle || g.perf_changed || g.want_applet || ui_is_open()
        || applet_controller_active();
}

static void thread_main(void *arg) {
    (void)arg;
    __atomic_store_n(&g.tid, plat_thread_id(), __ATOMIC_RELEASE);
    for (;;) {
        plat_mutex_lock(&g.lock);
        while (!requested()) {
            if (ui_perf_mode() == UI_PERF_OFF || !g.perf_ready) {   // the monitor hidden: wait as without it
                plat_cond_wait(&g.cond, &g.lock);
                if (!requested() && ui_perf_mode() == UI_PERF_OFF) g.perf_waits_hidden++;   // woke for nothing
                continue;
            }
            uint64_t now = plat_now_ns();
            if (now >= g.perf_next) break;   // the monitor's next picture
            g.perf_waits++;
            plat_cond_wait_ns(&g.cond, &g.lock, g.perf_next - now);
        }
        int stop = g.stop, open = g.want_open, fs = g.want_fullscreen, cycle = g.want_cycle, moved = g.perf_changed;
        g.want_open = g.want_fullscreen = g.want_cycle = g.perf_changed = g.want_applet = 0;
        plat_mutex_unlock(&g.lock);
        if (stop) break;
        if (fs) toggle_fullscreen();
        if (cycle) cycle_monitor();
        if (open && !ui_is_open()) menu_open();
        if (ui_is_open() || applet_controller_active()) {
            uint64_t t0 = plat_now_ns();
            frame();
            uint64_t spent = plat_now_ns() - t0;
            if (spent < FRAME_NS) plat_sleep_ns(FRAME_NS - spent);
            continue;
        }
        if (g.applet_shown || cycle || moved || plat_now_ns() >= g.perf_next) monitor_frame();
        g.applet_shown = 0;
    }
}

// The app draws only during boot, before handing the overlay and font atlas to the menu thread.
// doc: docs/dev/reference/ui.md#the-view
int ui_preparing(const GfxOverlay *overlay, float percent) {
    if (!ui_fonts_ready()) {
        char why[256];
        if (!ui_fonts_open(why, sizeof why)) {
            rt_say("ui: cannot show graphics preparation: %s", why);
            return 0;
        }
        ui_strings_language(cfg_str("menu-language"));
        ui_fonts_prefer(ui_strings_face());
    }
    uint32_t w, h;
    if (!overlay->target(&w, &h) || !w || !h) w = 1920, h = 1080;
    UiList list = {0};
    ui_list_begin(&list, w, h, 1.0f);
    ui_list_textures(&list, ui_atlas(), ui_image_sheet());
    ui_view_preparing(&list, percent);
    OvList v = ui_list_view(&list);
    overlay->show(&v);
    ui_list_free(&list);
    return 1;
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
    ui_fonts_prefer(ui_strings_face());
    g.start = *s;
    ui_menu_init(&g.menu, cfg_main());
    g.menu.about = s->about;
    if (!(g.perf_ready = ui_perf_model_init(&g.perf))) rt_say("ui: the performance monitor is off: out of memory");
    input_filter_set(filter, NULL);
    plat_key_observe(on_key, NULL);
    if (!applet_controller_observe(on_applet, NULL)) rt_say("ui: the controller applet's screen has no observer slot");
    g.thread = plat_thread_start(thread_main, NULL, 1 << 20, "settings menu");
    if (!g.thread) {
        rt_say("ui: the settings menu's thread did not start");
        return 0;
    }
    g.started = 1;
    rt_log("ui: the settings menu is ready (F1, or Plus and Minus together on a controller); the performance monitor "
           "%s at %s (F10 cycles it)", ui_perf_mode_name(ui_perf_mode()), ui_perf_corner_name(ui_perf_corner()));
    return 1;
}

// The monitor's end-of-run line: how long it was shown and what that cost, and what hidden cost (perf-monitor.md#what-it-costs).
static void monitor_report(int joined) {
    uint64_t recorded = 0, hidden = 0;
    perf_frames_counts(&recorded, &hidden);
    // the menu's thread has ended (joined), or this is it ("restart now"): its fields are this thread's to read
    if (g.perf_last != UI_PERF_OFF) g.perf_shown_ns += plat_now_ns() - g.perf_since;
    rt_log("ui: performance monitor: shown %llu times, %.1f s in all; %llu pictures of it alone (the menu thread's "
           "work %.3f ms each, wall clock) and %llu heads over the open menu; %llu frames recorded while shown; %llu "
           "presents while hidden, each one flag read and nothing recorded; its thread waited %llu times for its next "
           "picture while shown and woke %llu times for nothing while hidden",
           (unsigned long long)g.perf_shows, g.perf_shown_ns / 1e9, (unsigned long long)g.perf_lists,
           g.perf_lists ? g.perf_busy_ns / 1e6 / (double)g.perf_lists : 0.0, (unsigned long long)g.perf_lines,
           (unsigned long long)recorded, (unsigned long long)hidden, (unsigned long long)g.perf_waits,
           (unsigned long long)g.perf_waits_hidden);
    if (joined) ui_perf_model_free(&g.perf), g.perf_ready = 0;   // the menu's own thread may still be drawing
}

// From the menu's own thread (its "restart now" ends the run) the thread is told to stop but not waited for.
void ui_stop(void) {
    if (!g.started) return;
    g.started = 0;
    int joined = 0;
    if (g.thread) {
        wake(&g.stop);
        if (plat_thread_id() != __atomic_load_n(&g.tid, __ATOMIC_ACQUIRE)) plat_thread_join(g.thread), joined = 1;
        g.thread = NULL;
    }
    monitor_report(joined);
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
