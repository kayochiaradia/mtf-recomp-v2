// The run's window as a player's window on the desktop. doc: docs/dev/reference/window.md
//
// Two rules, each a pure function below, applied by one thread ("desktop") four times a second while the window is
// open:
// - cursor-hide: with the window in front and the settings menu closed, the pointer disappears over the picture as
//   soon as a controller is used, or after DESKTOP_CURSOR_STILL_NS without moving; the window shows it again itself
//   at the first movement (plat_cursor_hide). The menu, drawn for the mouse too, always has it.
// - keep-awake: the display stays on while the window is in front and not minimized. Windows counts neither a gamepad
//   nor a movie as activity and would dim the screen in the middle of a match; the console counts its controllers.
//   The request is made from this thread, which lives for the run (Windows ties it to the thread that makes it,
//   plat_display_awake), and is dropped as soon as the window goes behind another.
// The window's focus at the start is the platform's (window-focus, set by main.c before the window opens); this thread
// only says in the log when the window has it.
#include "desktop.h"

#include <stdio.h>
#include <stdlib.h>

#include "base/cfg.h"
#include "base/cfg_facts.h"
#include "base/cfg_hooks.h"
#include "base/log.h"
#include "input/input.h"
#include "platform/platform.h"
#include "ui/ui_main.h"

#define TICK_NS 250000000ull
#define FACTS_NS 5000000000ull   // the window open this long: the engines' probes have answered
#define LOGGED 12   // pointer and focus changes logged one by one; the rest are counted for the report

// ---- the rules. doc: docs/dev/reference/window.md#the-pointer
int desktop_cursor_rule(int option_on, int focused, int menu_open, uint64_t now_ns, uint64_t moved_ns,
                        uint64_t pad_idle_ns) {
    if (!option_on || !focused || menu_open || now_ns < moved_ns) return 0;
    uint64_t still = now_ns - moved_ns;
    return still >= DESKTOP_CURSOR_STILL_NS || pad_idle_ns < still;
}

// doc: docs/dev/reference/window.md#keep-awake
int desktop_awake_rule(int option_on, int focused, int minimized) { return option_on && focused && !minimized; }

// ---- the settings' copies: written by their appliers (any thread), read by the desktop thread
static int g_cursor_on = 1, g_awake_on = 1;

static void on_cursor(void *ctx, const char *key, const char *value) {
    (void)ctx, (void)key;
    __atomic_store_n(&g_cursor_on, strtol(value, NULL, 0) != 0, __ATOMIC_RELAXED);
}

static void on_awake(void *ctx, const char *key, const char *value) {
    (void)ctx, (void)key;
    __atomic_store_n(&g_awake_on, strtol(value, NULL, 0) != 0, __ATOMIC_RELAXED);
}

static int cap_keep_awake(void *ctx) {
    (void)ctx;
    return plat_display_awake_supported();
}

// doc: docs/dev/reference/window.md#the-size
static int cap_desktop_window(void *ctx) {
    (void)ctx;
    return plat_window_sizable();
}

void desktop_settings(void) {
    cfg_watch("cursor-hide", on_cursor, NULL);
    cfg_watch("keep-awake", on_awake, NULL);
    cfg_capability_provide(CFG_CAP_KEEP_AWAKE, cap_keep_awake, NULL);
    cfg_capability_provide(CFG_CAP_DESKTOP_WINDOW, cap_desktop_window, NULL);
    __atomic_store_n(&g_cursor_on, cfg_bool("cursor-hide"), __ATOMIC_RELAXED);
    __atomic_store_n(&g_awake_on, cfg_bool("keep-awake"), __ATOMIC_RELAXED);
}

void desktop_options(int *cursor_hide, int *keep_awake) {
    *cursor_hide = __atomic_load_n(&g_cursor_on, __ATOMIC_RELAXED);
    *keep_awake = __atomic_load_n(&g_awake_on, __ATOMIC_RELAXED);
}

// ---- the thread's own state (the report reads it at exit, when the thread no longer matters)
static struct {
    int open, focused, hidden, awake, logged, said_unsupported, facts_saved;
    uint64_t opened_ns, open_total, last_ns;
    uint64_t hides_pad, hides_still, shown_moved, shown_rule, focus_taken, focus_lost, awake_ns;
} d;

static void say(const char *what) {
    if (d.logged < LOGGED) rt_log("desktop: %s", what);
    else if (d.logged == LOGGED) rt_log("desktop: further pointer and focus changes are counted for the report");
    d.logged++;
}

static void window_opened(const PlatWindowState *w, uint64_t now) {
    d.open = 1, d.opened_ns = now, d.focused = w->focused;
    rt_log("desktop: the window is open, %s (window-focus %d)",
           w->focused ? "in front with the keyboard focus" : "without the keyboard focus", (int)cfg_bool("window-focus"));
}

static void focus(const PlatWindowState *w) {
    if (w->focused == d.focused) return;
    d.focused = w->focused;
    w->focused ? d.focus_taken++ : d.focus_lost++;
    say(w->focused ? "the window has the keyboard focus" : "the window lost the keyboard focus");
}

static void pointer(const PlatWindowState *w, uint64_t now) {
    if (d.hidden && !w->cursor_hidden) d.shown_moved++, say("pointer shown (the mouse moved)");
    d.hidden = w->cursor_hidden;
    uint64_t moved = w->moved_ns > d.opened_ns ? w->moved_ns : d.opened_ns, idle = input_idle_ns();
    int menu = ui_is_open(), on = __atomic_load_n(&g_cursor_on, __ATOMIC_RELAXED);
    int hide = desktop_cursor_rule(on, w->focused, menu, now, moved, idle);
    if (hide == d.hidden) return;
    plat_cursor_hide(hide);
    d.hidden = hide;
    if (hide && now - moved < DESKTOP_CURSOR_STILL_NS) d.hides_pad++, say("pointer hidden (a controller was used)");
    else if (hide) d.hides_still++, say("pointer hidden (the mouse rested 2.5 s)");
    else d.shown_rule++, say(!on ? "pointer shown (cursor-hide 0)" : menu ? "pointer shown (the settings menu is open)"
                                                                         : "pointer shown (the window lost the focus)");
}

static void awake(const PlatWindowState *w, uint64_t now) {
    int want = desktop_awake_rule(__atomic_load_n(&g_awake_on, __ATOMIC_RELAXED), w->focused, w->minimized);
    if (d.awake && d.last_ns) d.awake_ns += now - d.last_ns;
    if (want == d.awake) return;
    if (!plat_display_awake_supported()) {
        if (want && !d.said_unsupported++)
            rt_log("desktop: the display is not kept awake: not done on this system yet (window.md#keep-awake)");
        return;
    }
    if (!plat_display_awake(want)) {
        rt_say("desktop: the system refused to %s the display", want ? "keep awake" : "release");
        return;
    }
    d.awake = want;
    rt_log(want ? "desktop: display kept awake (the window is in front)"
                : "desktop: display left to the system's idle timers again (%s)",
           !__atomic_load_n(&g_awake_on, __ATOMIC_RELAXED) ? "keep-awake 0"
           : w->minimized                                  ? "the window is minimized"
                                                           : "the window lost the focus");
}

static void tick(uint64_t now) {
    PlatWindowState w;
    plat_window_state(&w);
    if (!w.open) {
        if (d.open) {
            d.open_total += now - d.opened_ns, d.open = 0;
            if (d.awake && plat_display_awake(0)) d.awake = 0;
        }
        d.last_ns = 0;
        return;
    }
    if (!d.open) window_opened(&w, now);
    focus(&w);
    pointer(&w, now);
    awake(&w, now);
    if (!d.facts_saved && now - d.opened_ns >= FACTS_NS) d.facts_saved = 1, cfg_facts_save(cfg_main());
    d.last_ns = now;
}

static void desktop_main(void *arg) {
    (void)arg;
    for (;;) {
        tick(plat_now_ns());
        plat_sleep_ns(TICK_NS);
    }
}

void desktop_start(void) {
    PlatThread *t = plat_thread_start(desktop_main, NULL, 0, "desktop");
    if (!t) {
        rt_say("desktop: no thread: the pointer stays shown and the display is left to the system");
        return;
    }
    plat_thread_detach(t);
}

void desktop_report(void) {
    uint64_t open = d.open_total + (d.open ? plat_now_ns() - d.opened_ns : 0);
    uint32_t n[PLAT_DISPLAY_KINDS];
    char monitors[96] = "monitors that go away are not reported on this system";
    if (plat_window_display_counts(n))
        snprintf(monitors, sizeof monitors, "monitor removed %u times, arrived %u, display changes %u",
                 n[PLAT_DISPLAY_REMOVED], n[PLAT_DISPLAY_ARRIVED], n[PLAT_DISPLAY_CHANGED]);
    rt_log("desktop: the window was open %.1f s; pointer hidden %llu times by a controller and %llu by the mouse "
           "resting (shown again %llu by a movement, %llu by the menu, the focus or the setting); display kept awake "
           "%.1f s%s; the window took the focus %llu times and lost it %llu; %s",
           open / 1e9, (unsigned long long)d.hides_pad, (unsigned long long)d.hides_still,
           (unsigned long long)d.shown_moved, (unsigned long long)d.shown_rule, d.awake_ns / 1e9,
           plat_display_awake_supported() ? "" : " (not done on this system)", (unsigned long long)d.focus_taken,
           (unsigned long long)d.focus_lost, monitors);
}
