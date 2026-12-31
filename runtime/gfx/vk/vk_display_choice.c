// The display and fullscreen-mode settings: their values, the monitor and the mode they name on this PC, their checks
// and the menu's lists. The present thread applies them (vk_present.c).
// doc: docs/dev/reference/window.md#the-monitor
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "base/cfg_hooks.h"
#include "base/cfg_menu.h"
#include "base/picture_shape.h"
#include "vk_int.h"

enum { MONITORS = 16, MODES = 512, SHOWN = 48, KEEP_NS = 2000000000 };
_Static_assert(SHOWN + 1 <= CFG_CHOICES_MAX, "the menu shows borderless and every mode");

int vk_display_mode_parse(const char *v, PlatMode *out) {
    *out = (PlatMode){0};
    if (!v || !strcmp(v, "borderless")) return 1;
    int used = 0;
    PlatMode m;
    if (sscanf(v, "%4dx%4d@%4d%n", &m.width, &m.height, &m.hz, &used) != 3 || v[used]) return 0;
    if (m.width < VK_WINDOW_MIN_W || m.width > VK_WINDOW_MAX_W || m.height < VK_WINDOW_MIN_H ||
        m.height > VK_WINDOW_MAX_H || m.hz < 24 || m.hz > 1000)
        return 0;
    *out = m;
    return 1;
}

int vk_display_mode_pick(const PlatMode *have, int n, PlatMode want, PlatMode *out) {
    int best = -1, off = 0;
    for (int i = 0; i < n; i++) {
        int d = abs(have[i].hz - want.hz);
        if (have[i].width == want.width && have[i].height == want.height && (best < 0 || d < off)) best = i, off = d;
    }
    if (best >= 0) *out = have[best];
    return best >= 0;
}

static int same_text(const char *a, const char *b) {
    for (; *a && tolower((unsigned char)*a) == tolower((unsigned char)*b); a++, b++) {}
    return !*a && !*b;
}

int vk_display_pick(const PlatMonitor *have, int n, const char *want) {
    if (!want || !*want || !strcmp(want, "auto")) return -1;
    for (int i = 0; i < n; i++)
        if (same_text(have[i].name, want)) return i;
    char *end;
    long number = strtol(want, &end, 10);
    return !*end && number >= 1 && number <= n ? (int)number - 1 : -1;
}

int vk_display_modes_shown(const PlatMode *have, int n, int desk_w, int desk_h, PlatMode *out, int cap) {
    int k = 0;
    for (int i = 0; i < n; i++) {
        PlatMode m = have[i];
        int wide = m.width * 9 >= m.height * 16, desk = m.width == desk_w && m.height == desk_h;
        if ((!wide && !desk) || m.height < 720 || m.hz < 24) continue;
        int at = k < cap ? k++ : cap;   // largest first, then fastest; past cap the last falls off
        while (at > 0 && (out[at - 1].width * out[at - 1].height < m.width * m.height ||
                          (out[at - 1].width == m.width && out[at - 1].height == m.height && out[at - 1].hz < m.hz))) {
            if (at < cap) out[at] = out[at - 1];
            at--;
        }
        if (at < cap) out[at] = m;
    }
    return k;
}

// ---- this PC's monitors and the chosen one's modes, read again at most every two seconds: the menu asks for its
// lists every frame, and one look at a monitor's modes is hundreds of system calls
static struct {
    PlatMutex lock;
    uint64_t at;
    char on[64];   // the monitor the window is on, by id (the present thread)
    PlatMonitor monitor[MONITORS];
    PlatMode mode[SHOWN];
    int nmonitors, nmodes;
} g = {.lock = PLAT_MUTEX_INIT};

static void look_locked(void) {
    uint64_t now = plat_now_ns();
    if (g.at && now - g.at < KEEP_NS) return;
    static PlatMode all[MODES];
    g.nmonitors = plat_monitor_list(g.monitor, MONITORS);
    for (int i = 0; i < g.nmonitors; i++)   // two of the same model: told apart by a number
        for (int k = 0, twins = 1; k < i; k++)
            if (same_text(g.monitor[k].name, g.monitor[i].name)) {
                size_t len = strlen(g.monitor[i].name);
                if (len > sizeof g.monitor[i].name - 6) len = sizeof g.monitor[i].name - 6;
                snprintf(g.monitor[i].name + len, 6, " (%d)", ++twins % 100), k = -1;
            }
    int at = vk_display_pick(g.monitor, g.nmonitors, cfg_str("display"));
    for (int i = 0; at < 0 && i < g.nmonitors; i++)
        if (!strcmp(g.monitor[i].id, g.on)) at = i;
    if (at < 0) at = 0;
    int n = g.nmonitors ? plat_monitor_modes(g.monitor[at].id, all, MODES) : 0;
    g.nmodes = vk_display_modes_shown(all, n, g.monitor[at].width, g.monitor[at].height, g.mode, SHOWN);
    g.at = plat_now_ns();
}

void vk_display_on(const char *id) {
    plat_mutex_lock(&g.lock);
    if (strcmp(g.on, id)) snprintf(g.on, sizeof g.on, "%s", id), g.at = 0;
    plat_mutex_unlock(&g.lock);
}

int vk_display_chosen(const char *want, PlatMonitor *out) {
    plat_mutex_lock(&g.lock);
    g.at = 0;   // a monitor plugged in just now counts
    look_locked();
    int at = vk_display_pick(g.monitor, g.nmonitors, want);
    if (at >= 0) *out = g.monitor[at];
    plat_mutex_unlock(&g.lock);
    return at >= 0;
}

static int list_displays(void *ctx, int i, char *value, size_t vcap, char *name, size_t ncap) {
    (void)ctx;
    plat_mutex_lock(&g.lock);
    look_locked();
    int there = i < g.nmonitors;
    if (there) snprintf(value, vcap, "%s", g.monitor[i].name), snprintf(name, ncap, "%s", g.monitor[i].name);
    plat_mutex_unlock(&g.lock);
    return there;
}

static int list_modes(void *ctx, int i, char *value, size_t vcap, char *name, size_t ncap) {
    (void)ctx;
    plat_mutex_lock(&g.lock);
    look_locked();
    int there = i < g.nmodes;
    if (there) {
        PlatMode m = g.mode[i];
        snprintf(value, vcap, "%dx%d@%d", m.width, m.height, m.hz);
        snprintf(name, ncap, "%d \xc3\x97 %d, %d Hz", m.width, m.height, m.hz);   // U+00D7
    }
    plat_mutex_unlock(&g.lock);
    return there;
}

static int several(void *ctx) {
    (void)ctx;
    plat_mutex_lock(&g.lock);
    look_locked();
    int n = g.nmonitors;
    plat_mutex_unlock(&g.lock);
    return n > 1 && plat_window_sizable();
}

static int has_modes(void *ctx) { return (void)ctx, plat_monitor_modes_supported(); }

static int check_mode(void *ctx, const CfgStore *s, const char *key, const char *value, char *why, size_t cap) {
    (void)ctx, (void)s, (void)key;
    PlatMode m;
    if (vk_display_mode_parse(value, &m)) return 1;
    snprintf(why, cap, "not borderless or a display mode (WxH@Hz, as 1920x1080@120)");
    return 0;
}

// ---- what the settings ask of the present thread
static struct { PlatMutex lock; char display[64]; PlatMode mode; int move; } g_screen = {.lock = PLAT_MUTEX_INIT};

static void on_display(void *ctx, const char *key, const char *value) {
    (void)ctx, (void)key;
    plat_mutex_lock(&g_screen.lock);
    snprintf(g_screen.display, sizeof g_screen.display, "%s", value);
    g_screen.move = strcmp(value, "auto") != 0;   // Automatic leaves the window where it is
    plat_mutex_unlock(&g_screen.lock);
}

static void on_fullscreen_mode(void *ctx, const char *key, const char *value) {
    (void)ctx, (void)key;
    PlatMode m;
    if (!vk_display_mode_parse(value, &m)) return;   // its check refuses such a value before it gets here
    plat_mutex_lock(&g_screen.lock);
    g_screen.mode = m;
    plat_mutex_unlock(&g_screen.lock);
}

// move: whether the window is still to be moved; asking takes the request (the present thread), NULL leaves it.
void vk_display_wanted(char *display, size_t cap, PlatMode *mode, int *move) {
    plat_mutex_lock(&g_screen.lock);
    snprintf(display, cap, "%s", g_screen.display);
    *mode = g_screen.mode;
    if (move) *move = g_screen.move, g_screen.move = 0;
    plat_mutex_unlock(&g_screen.lock);
}

void vk_display_start(void) {
    plat_mutex_lock(&g_screen.lock);
    snprintf(g_screen.display, sizeof g_screen.display, "%s", cfg_str("display"));
    vk_display_mode_parse(cfg_str("fullscreen-mode"), &g_screen.mode);
    g_screen.move = 0;
    PlatMode mode = g_screen.mode;
    plat_mutex_unlock(&g_screen.lock);
    // aspect-ratio = auto: the mode an exclusive full screen asks for, else the monitor's desktop
    PlatMonitor on = {.width = mode.width, .height = mode.height};
    if (!mode.width && !vk_display_chosen(cfg_str("display"), &on) && !plat_monitor_list(&on, 1)) return;
    picture_shape_monitor(on.width, on.height);
}

void vk_display_hooks(void) {
    cfg_watch("display", on_display, NULL);
    cfg_watch("fullscreen-mode", on_fullscreen_mode, NULL);
    cfg_check_provide("fullscreen-mode", check_mode, NULL);
    cfg_list_provide(CFG_LIST_DISPLAYS, list_displays, NULL);
    cfg_list_provide(CFG_LIST_DISPLAY_MODES, list_modes, NULL);
    cfg_capability_provide(CFG_CAP_SEVERAL_DISPLAYS, several, NULL);
    cfg_capability_provide(CFG_CAP_DISPLAY_MODES, has_modes, NULL);
}
