// Linux: shared libraries, child processes and the picture's window. doc: docs/dev/reference/vk-present.md#the-window
//
// The window is an X11 window through Xlib (also served by XWayland), opened from libX11.so.6 at run time, so the
// executable needs no X11 library to start (a self-test or an off-screen replay runs without a display). Like the
// Windows one it never grabs the pointer or the keyboard; full screen, when asked, is the window manager's
// _NET_WM_STATE_FULLSCREEN (borderless over its monitor, the display mode unchanged). The desktop's side
// (docs/dev/reference/window.md): mapped without the focus when asked, the pointer hidden over it when asked; the
// display is not kept awake here yet.
#include <X11/Xlib.h>
#include <X11/XKBlib.h>
#include <X11/Xatom.h>
#include <X11/Xutil.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define VK_USE_PLATFORM_XLIB_KHR
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include "platform/platform.h"

// ---- shared libraries
void *plat_lib_open(const char *name) { return dlopen(name, RTLD_NOW | RTLD_LOCAL); }
void *plat_lib_open_system(const char *name) { return plat_lib_open(name); }
void *plat_lib_sym(void *lib, const char *name) { return lib ? dlsym(lib, name) : NULL; }
void plat_lib_close(void *lib) {
    if (lib) dlclose(lib);
}

// ---- child processes
int plat_process_start(const char *const *argv) {
    pid_t pid = fork();
    if (pid < 0) return 0;
    if (pid == 0) {   // a grandchild, so the new run outlives this process without being its child
        setsid();
        if (fork() == 0) {
            execv(argv[0], (char *const *)argv);
            _exit(127);
        }
        _exit(0);
    }
    int st;
    waitpid(pid, &st, 0);
    return 1;
}

int plat_process_run(const char *const *argv, const char *cwd, char *out, size_t cap) {
    if (out && cap) out[0] = 0;
    int fd[2];
    if (pipe(fd)) return -1;
    pid_t pid = fork();
    if (pid < 0) {
        close(fd[0]), close(fd[1]);
        return -1;
    }
    if (pid == 0) {
        dup2(fd[1], 1), dup2(fd[1], 2);
        close(fd[0]), close(fd[1]);
        if (cwd && chdir(cwd)) _exit(127);
        execvp(argv[0], (char *const *)argv);
        _exit(127);
    }
    close(fd[1]);
    size_t have = 0;
    char buf[4096];
    ssize_t n;
    while ((n = read(fd[0], buf, sizeof buf)) > 0) {
        if (!out || cap < 2) continue;
        for (ssize_t i = 0; i < n; i++) {
            if (have == cap - 1) memmove(out, out + 1, --have);
            out[have++] = buf[i];
        }
        out[have] = 0;
    }
    close(fd[0]);
    int st = 0;
    if (waitpid(pid, &st, 0) < 0) return -1;
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

// ---- the window: the few Xlib entry points it uses, from libX11.so.6
#define XLIB_FNS(X)                                                                                                    \
    X(XOpenDisplay) X(XCloseDisplay) X(XCreateSimpleWindow) X(XDestroyWindow) X(XMapWindow) X(XStoreName)              \
    X(XSelectInput) X(XPending) X(XNextEvent) X(XInternAtom) X(XSetWMProtocols) X(XGetWindowAttributes) X(XFlush)      \
    X(XDefaultScreen) X(XRootWindow) X(XDisplayWidth) X(XDisplayHeight) X(XBlackPixel) X(XLookupKeysym)                \
    X(XSendEvent) X(XChangeProperty) X(XCreateBitmapFromData) X(XCreatePixmapCursor) X(XFreePixmap)                    \
    X(XDefineCursor) X(XUndefineCursor) X(XFreeCursor) X(XGetWindowProperty) X(XFree) X(XMoveResizeWindow) X(XPeekEvent) \
    X(XGetAtomName)
static struct {
    void *lib;
#define X(f) __typeof__(f) *f;
    XLIB_FNS(X)
#undef X
} xl;

static int xlib_load(char *why, size_t cap) {
    if (xl.lib) return 1;
    void *lib = plat_lib_open("libX11.so.6");
    if (!lib) {
        snprintf(why, cap, "libX11.so.6 is not installed (no X11 or XWayland display library)");
        return 0;
    }
#define X(f)                                                                                                           \
    if (!(xl.f = (__typeof__(f) *)plat_lib_sym(lib, #f))) {                                                            \
        snprintf(why, cap, "libX11.so.6 has no %s", #f);                                                               \
        return 0;                                                                                                      \
    }
    XLIB_FNS(X)
#undef X
    xl.lib = lib;
    return 1;
}

// ---- the keyboard: the window's own KeyPress / KeyRelease events (no grab).
// doc: docs/dev/reference/input.md#the-keyboard
// An X11 keysym (X11/keysymdef.h) as a PlatKey.
static PlatKey key_of(KeySym s) {
    if (s >= XK_a && s <= XK_z) return (PlatKey)(PLAT_KEY_A + (s - XK_a));
    if (s >= XK_A && s <= XK_Z) return (PlatKey)(PLAT_KEY_A + (s - XK_A));
    if (s >= XK_0 && s <= XK_9) return (PlatKey)(PLAT_KEY_0 + (s - XK_0));
    if (s >= XK_F1 && s <= XK_F12) return (PlatKey)(PLAT_KEY_F1 + (s - XK_F1));
    switch (s) {
    case XK_space: return PLAT_KEY_SPACE;
    case XK_Return: return PLAT_KEY_ENTER;
    case XK_Escape: return PLAT_KEY_ESCAPE;
    case XK_Tab: return PLAT_KEY_TAB;
    case XK_BackSpace: return PLAT_KEY_BACKSPACE;
    case XK_Shift_L: return PLAT_KEY_LSHIFT;
    case XK_Shift_R: return PLAT_KEY_RSHIFT;
    case XK_Control_L: return PLAT_KEY_LCTRL;
    case XK_Control_R: return PLAT_KEY_RCTRL;
    case XK_Alt_L: return PLAT_KEY_LALT;
    case XK_Alt_R: return PLAT_KEY_RALT;
    case XK_Up: return PLAT_KEY_UP;
    case XK_Down: return PLAT_KEY_DOWN;
    case XK_Left: return PLAT_KEY_LEFT;
    case XK_Right: return PLAT_KEY_RIGHT;
    default: return PLAT_KEY_NONE;
    }
}

// ---- the mouse: the window's pointer, button and crossing events (buttons 4 and 5 are the wheel's notches)
// doc: docs/dev/reference/ui.md#input
static int g_mx, g_my, g_minside, g_mwheel;
static unsigned g_mbuttons;
static uint64_t g_moved_ns;   // the pointer's last real movement over the window (plat_now_ns)
static int g_cursor_hide;     // asked: the pointer hidden over the window until it moves (plat_cursor_hide)

void plat_mouse(PlatMouse *out) {
    out->x = __atomic_load_n(&g_mx, __ATOMIC_RELAXED), out->y = __atomic_load_n(&g_my, __ATOMIC_RELAXED);
    out->inside = __atomic_load_n(&g_minside, __ATOMIC_RELAXED);
    out->buttons = __atomic_load_n(&g_mbuttons, __ATOMIC_RELAXED);
    out->wheel = __atomic_exchange_n(&g_mwheel, 0, __ATOMIC_RELAXED);
}

void plat_mouse_set(int x, int y, int inside, unsigned buttons, int wheel) {
    __atomic_store_n(&g_mx, x, __ATOMIC_RELAXED), __atomic_store_n(&g_my, y, __ATOMIC_RELAXED);
    __atomic_store_n(&g_minside, inside, __ATOMIC_RELAXED), __atomic_store_n(&g_mbuttons, buttons, __ATOMIC_RELAXED);
    __atomic_add_fetch(&g_mwheel, wheel, __ATOMIC_RELAXED);
}

static void mouse_event(const XEvent *e) {
    unsigned held = __atomic_load_n(&g_mbuttons, __ATOMIC_RELAXED);
    if (e->type == MotionNotify) {   // a motion event is a real movement: the pointer shows again at once
        __atomic_store_n(&g_moved_ns, plat_now_ns(), __ATOMIC_RELAXED);
        __atomic_store_n(&g_cursor_hide, 0, __ATOMIC_RELAXED);
        plat_mouse_set(e->xmotion.x, e->xmotion.y, 1, held, 0);
    }
    else if (e->type == LeaveNotify) plat_mouse_set(e->xcrossing.x, e->xcrossing.y, 0, 0, 0);
    else if (e->type == EnterNotify) plat_mouse_set(e->xcrossing.x, e->xcrossing.y, 1, held, 0);
    else {   // ButtonPress / ButtonRelease
        unsigned b = e->xbutton.button, bit = b == Button1 ? 1u : b == Button3 ? 2u : 0u;
        int wheel = e->type == ButtonPress ? (b == Button4 ? 1 : b == Button5 ? -1 : 0) : 0;
        held = e->type == ButtonPress ? held | bit : held & ~bit;
        plat_mouse_set(e->xbutton.x, e->xbutton.y, 1, held, wheel);
    }
}

static unsigned long *g_icon;   // _NET_WM_ICON's data: width, height, then ARGB pixels as longs
static int g_icon_n;

void plat_window_icon(const uint8_t *rgba, int size) {
    free(g_icon);
    g_icon_n = 2 + size * size;
    g_icon = malloc(sizeof *g_icon * (size_t)g_icon_n);
    if (!g_icon) return;
    g_icon[0] = g_icon[1] = (unsigned long)size;
    for (int i = 0; i < size * size; i++)
        g_icon[2 + i] = (unsigned long)rgba[4 * i + 3] << 24 | (unsigned long)rgba[4 * i] << 16 |
                        (unsigned long)rgba[4 * i + 1] << 8 | rgba[4 * i + 2];
}

struct PlatWindow {
    Display *dpy;
    Window win;
    Atom wm_delete;
    int closed, focused, w, h, fullscreen;
    int detectable_repeat;
    int cursor_hidden;     // what the pump last applied
    Cursor blank;          // an empty 1x1 cursor, made at the first hide
    int later_w, later_h;  // a size asked for while full screen: given when it leaves (0: none)
    int asked_w, asked_h;  // the size this program asked for last: its ConfigureNotify is not the player's
    int moved;             // a size the player made has not settled yet (plat_window_resized_by_hand)
    uint64_t moved_ns, quiet_ns;   // the last such ConfigureNotify; sizes before quiet_ns are full screen's
};
static int g_windows, g_focused;   // windows open, of them with the focus (atomic: read from any thread)
static int g_focus_on_open;

int plat_input_focused(void) {
    return !__atomic_load_n(&g_windows, __ATOMIC_RELAXED) || __atomic_load_n(&g_focused, __ATOMIC_RELAXED) > 0;
}

void plat_window_focus_on_open(int focus) { __atomic_store_n(&g_focus_on_open, focus != 0, __ATOMIC_RELAXED); }

void plat_window_state(PlatWindowState *out) {
    out->open = __atomic_load_n(&g_windows, __ATOMIC_RELAXED) > 0;
    out->focused = __atomic_load_n(&g_focused, __ATOMIC_RELAXED) > 0;
    out->minimized = 0;   // not followed here (nothing on Linux reads it: the display is not kept awake here)
    out->moved_ns = __atomic_load_n(&g_moved_ns, __ATOMIC_RELAXED);
    out->cursor_hidden = __atomic_load_n(&g_cursor_hide, __ATOMIC_RELAXED);
}

void plat_cursor_hide(int hide) { __atomic_store_n(&g_cursor_hide, hide != 0, __ATOMIC_RELAXED); }

// The window's own cursor: an empty one while hidden, the parent's (the desktop's arrow) otherwise. X11 shows a
// window's cursor only while the pointer is over it, so nothing else on the desktop changes.
// doc: docs/dev/reference/window.md#the-pointer
static void cursor_apply(PlatWindow *w) {
    int hide = __atomic_load_n(&g_cursor_hide, __ATOMIC_RELAXED);
    if (hide == w->cursor_hidden) return;
    if (hide && !w->blank) {
        static const char zero[1] = {0};
        Pixmap p = xl.XCreateBitmapFromData(w->dpy, w->win, zero, 1, 1);
        XColor black = {0};
        w->blank = xl.XCreatePixmapCursor(w->dpy, p, p, &black, &black, 0, 0);
        xl.XFreePixmap(w->dpy, p);
    }
    if (hide) xl.XDefineCursor(w->dpy, w->win, w->blank);
    else xl.XUndefineCursor(w->dpy, w->win);
    xl.XFlush(w->dpy);
    w->cursor_hidden = hide;
}

// ---- the display kept awake: not done on Linux yet (the desktop's inhibitor, org.freedesktop.ScreenSaver.Inhibit over
// D-Bus, would be the way; under gamescope Steam sees the controllers itself). doc: docs/dev/reference/window.md#keep-awake
int plat_display_awake_supported(void) { return 0; }
int plat_display_awake(int on) {
    (void)on;
    return 0;
}

int plat_manifest_in_effect(int *dpi_v2, int *utf8) {   // executables carry no manifest here
    *dpi_v2 = *utf8 = 0;
    return 0;
}

// ---- the size. doc: docs/dev/reference/window.md#the-size
// A window property of `count` longs (CARDINAL or ATOM) read into out; how many were read.
static int prop_longs(Display *d, Window win, const char *name, Atom type, long *out, int count) {
    Atom got;
    int format;
    unsigned long n = 0, after;
    unsigned char *data = NULL;
    if (xl.XGetWindowProperty(d, win, xl.XInternAtom(d, name, False), 0, count, False, type, &got, &format, &n, &after,
                              &data) != Success || !data || format != 32) {
        if (data) xl.XFree(data);
        return 0;
    }
    int k = (int)(n < (unsigned long)count ? n : (unsigned long)count);
    for (int i = 0; i < k; i++) out[i] = ((long *)data)[i];
    xl.XFree(data);
    return k;
}

// ---- the monitors: RandR 1.5's, from libXrandr.so.2 (its header is not needed to build: this is its public struct).
// A change of mode would outlive a crash of the game here (X11 has no "for this process only"), so there is none.
// doc: docs/dev/reference/window.md#the-monitor
typedef struct {
    Atom name;
    Bool primary, automatic;
    int noutput, x, y, width, height, mwidth, mheight;
    XID *outputs;
} RandrMonitor;
typedef RandrMonitor *(*RandrGet)(Display *, Window, Bool, int *);
typedef void (*RandrFree)(RandrMonitor *);
typedef struct { PlatMonitor m; int x, y; } Placed;

static int monitors_of(Display *d, Placed *out, int cap) {
    static void *lib;
    if (!lib && !(lib = plat_lib_open("libXrandr.so.2"))) return 0;
    RandrGet get = (RandrGet)plat_lib_sym(lib, "XRRGetMonitors");
    RandrFree release = (RandrFree)plat_lib_sym(lib, "XRRFreeMonitors");
    int n = 0, k = 0;
    RandrMonitor *all = get && release ? get(d, xl.XRootWindow(d, xl.XDefaultScreen(d)), True, &n) : NULL;
    for (int i = 0; all && i < n && k < cap; i++) {
        char *name = xl.XGetAtomName(d, all[i].name);
        Placed *p = &out[k++];
        *p = (Placed){.m = {.width = all[i].width, .height = all[i].height}, .x = all[i].x, .y = all[i].y};
        snprintf(p->m.id, sizeof p->m.id, "%s", name ? name : "");
        snprintf(p->m.name, sizeof p->m.name, "%s", name ? name : "");
        if (name) xl.XFree(name);
    }
    if (all) release(all);
    return k;
}

int plat_monitor_list(PlatMonitor *out, int cap) {
    char why[128];
    Display *d = xlib_load(why, sizeof why) ? xl.XOpenDisplay(NULL) : NULL;
    Placed all[16];
    int n = d ? monitors_of(d, all, 16) : 0;
    if (d) xl.XCloseDisplay(d);
    if (n > cap) n = cap;
    for (int i = 0; i < n; i++) out[i] = all[i].m;
    return n;
}

int plat_monitor_modes_supported(void) { return 0; }
int plat_monitor_modes(const char *id, PlatMode *out, int cap) { return (void)id, (void)out, (void)cap, 0; }

static char g_open_on[64];   // the monitor windows go on ("": the window manager's choice)
void plat_window_open_on(const char *monitor) { snprintf(g_open_on, sizeof g_open_on, "%s", monitor ? monitor : ""); }

static int monitor_at(Display *d, const char *id, Placed *out) {
    Placed all[16];
    int n = id && id[0] ? monitors_of(d, all, 16) : 0;
    for (int i = 0; i < n; i++)
        if (!strcmp(all[i].m.id, id)) return *out = all[i], 1;
    return 0;
}

// The desktop's work area (EWMH _NET_WORKAREA of the first desktop; else the screen) and the frame the window manager
// puts around w (_NET_FRAME_EXTENTS: left, right, top, bottom; none known before it is mapped).
static void work_of(Display *d, Window w, long area[4], long frame[4]) {
    int scr = xl.XDefaultScreen(d);
    if (prop_longs(d, xl.XRootWindow(d, scr), "_NET_WORKAREA", XA_CARDINAL, area, 4) < 4 || area[2] <= 0 || area[3] <= 0)
        area[0] = area[1] = 0, area[2] = xl.XDisplayWidth(d, scr), area[3] = xl.XDisplayHeight(d, scr);
    Placed on;   // X11 has no work area of one monitor: the chosen one's whole rectangle
    if (monitor_at(d, g_open_on, &on)) area[0] = on.x, area[1] = on.y, area[2] = on.m.width, area[3] = on.m.height;
    frame[0] = frame[1] = frame[2] = frame[3] = 0;
    if (w) prop_longs(d, w, "_NET_FRAME_EXTENTS", XA_CARDINAL, frame, 4);
}

static void fit(int *width, int *height, long aw, long ah) {
    if (*width <= aw && *height <= ah) return;
    double s = (double)aw / *width, t = (double)ah / *height, k = s < t ? s : t;
    *width = (int)(*width * k), *height = (int)(*height * k);
}

int plat_window_work_area(PlatWindow *w, int *width, int *height) {
    char why[128];
    if (!xlib_load(why, sizeof why)) return 0;
    Display *d = w ? w->dpy : xl.XOpenDisplay(NULL);
    if (!d) return 0;
    long area[4], frame[4];
    work_of(d, w ? w->win : 0, area, frame);
    if (!w) xl.XCloseDisplay(d);
    *width = (int)(area[2] - frame[0] - frame[1]), *height = (int)(area[3] - frame[2] - frame[3]);
    return 1;
}

// The window's drawable area made width x height, centred on the work area (made smaller keeping its shape to fit).
static void place(PlatWindow *w, int width, int height) {
    long area[4], frame[4];
    work_of(w->dpy, w->win, area, frame);
    fit(&width, &height, area[2] - frame[0] - frame[1], area[3] - frame[2] - frame[3]);
    w->asked_w = width, w->asked_h = height;
    xl.XMoveResizeWindow(w->dpy, w->win, (int)(area[0] + (area[2] - width - frame[0] - frame[1]) / 2),
                         (int)(area[1] + (area[3] - height - frame[2] - frame[3]) / 2), (unsigned)width,
                         (unsigned)height);
    xl.XFlush(w->dpy);
}

int plat_window_resize(PlatWindow *w, int width, int height, int fixed) {
    (void)fixed;   // X11 has no per-monitor scale to follow: a size is always kept in pixels
    if (!w || width <= 0 || height <= 0) return 0;
    if (w->fullscreen) w->later_w = width, w->later_h = height;
    else place(w, width, height);
    return 1;
}

// The window manager says it is maximised (_NET_WM_STATE holds both maximised atoms).
static int maximised(PlatWindow *w) {
    long st[16];
    int n = prop_longs(w->dpy, w->win, "_NET_WM_STATE", XA_ATOM, st, 16), found = 0;
    Atom h = xl.XInternAtom(w->dpy, "_NET_WM_STATE_MAXIMIZED_HORZ", False);
    Atom v = xl.XInternAtom(w->dpy, "_NET_WM_STATE_MAXIMIZED_VERT", False);
    for (int i = 0; i < n; i++) found |= ((Atom)st[i] == h) | ((Atom)st[i] == v) << 1;
    return found == 3;
}

// X11 has no end of a drag: a size the player made counts once no other ConfigureNotify came for half a second.
int plat_window_resized_by_hand(PlatWindow *w, int *width, int *height) {
    if (!w || !w->moved || plat_now_ns() - w->moved_ns < 500000000ull) return 0;
    w->moved = 0;
    if (w->fullscreen || maximised(w)) return 0;
    *width = w->w, *height = w->h;
    return 1;
}

int plat_window_sizable(void) {   // gamescope (the Steam Deck's Game Mode) sizes every window itself
    const char *gs = getenv("GAMESCOPE_WAYLAND_DISPLAY"), *de = getenv("XDG_CURRENT_DESKTOP");
    return !(gs && *gs) && !(de && strstr(de, "gamescope"));
}

PlatWindow *plat_window_open(const char *title, int w, int h, char *why, size_t cap) {
    if (!xlib_load(why, cap)) return NULL;
    Display *d = xl.XOpenDisplay(NULL);
    if (!d) {
        snprintf(why, cap, "no X11 display (DISPLAY is %s)", getenv("DISPLAY") ? getenv("DISPLAY") : "not set");
        return NULL;
    }
    int scr = xl.XDefaultScreen(d), sw = xl.XDisplayWidth(d, scr), sh = xl.XDisplayHeight(d, scr);
    if (w > sw * 9 / 10 || h > sh * 9 / 10) {   // keep the shape, fit 90 % of the screen
        double k = (double)sw * 0.9 / w < (double)sh * 0.9 / h ? (double)sw * 0.9 / w : (double)sh * 0.9 / h;
        w = (int)(w * k), h = (int)(h * k);
    }
    PlatWindow *pw = calloc(1, sizeof *pw);
    pw->dpy = d, pw->w = w, pw->h = h;
    // Ask only this client to receive repeated presses without synthetic releases (F11 toggles once).
    __typeof__(XkbSetDetectableAutoRepeat) *detect = plat_lib_sym(xl.lib, "XkbSetDetectableAutoRepeat");
    Bool supported = False;
    pw->detectable_repeat = detect && detect(d, True, &supported) && supported;
    pw->win = xl.XCreateSimpleWindow(d, xl.XRootWindow(d, scr), 0, 0, (unsigned)w, (unsigned)h, 0,
                                     xl.XBlackPixel(d, scr), xl.XBlackPixel(d, scr));
    xl.XStoreName(d, pw->win, title);
    xl.XSelectInput(d, pw->win, StructureNotifyMask | FocusChangeMask | KeyPressMask | KeyReleaseMask |
                                    ButtonPressMask | ButtonReleaseMask | PointerMotionMask | EnterWindowMask |
                                    LeaveWindowMask);
    if (g_icon)
        xl.XChangeProperty(d, pw->win, xl.XInternAtom(d, "_NET_WM_ICON", False), XA_CARDINAL, 32, PropModeReplace,
                           (const unsigned char *)g_icon, g_icon_n);
    pw->wm_delete = xl.XInternAtom(d, "WM_DELETE_WINDOW", False);
    xl.XSetWMProtocols(d, pw->win, &pw->wm_delete, 1);
    if (!__atomic_load_n(&g_focus_on_open, __ATOMIC_RELAXED)) {
        // EWMH's _NET_WM_USER_TIME 0: "do not focus this window when it is mapped" (window managers then leave the
        // focus where it is); with the focus asked for, the window manager's usual rule for a new window applies.
        // doc: docs/dev/reference/window.md#the-focus
        long zero = 0;
        xl.XChangeProperty(d, pw->win, xl.XInternAtom(d, "_NET_WM_USER_TIME", False), XA_CARDINAL, 32,
                           PropModeReplace, (const unsigned char *)&zero, 1);
    }
    xl.XMapWindow(d, pw->win);
    pw->asked_w = w, pw->asked_h = h;
    place(pw, w, h);   // centred on the work area
    __atomic_add_fetch(&g_windows, 1, __ATOMIC_RELAXED);
    return pw;
}

int plat_window_pump(PlatWindow *w) {
    while (xl.XPending(w->dpy)) {
        XEvent e;
        xl.XNextEvent(w->dpy, &e);
        if (e.type == ClientMessage && (Atom)e.xclient.data.l[0] == w->wm_delete) w->closed = 1;
        else if (e.type == FocusIn && !w->focused) w->focused = 1, __atomic_add_fetch(&g_focused, 1, __ATOMIC_RELAXED);
        else if (e.type == FocusOut) {
            if (w->focused) w->focused = 0, __atomic_sub_fetch(&g_focused, 1, __ATOMIC_RELAXED);
            plat_keys_release();
        }
        else if (e.type == KeyPress || e.type == KeyRelease) {
            if (!w->detectable_repeat && e.type == KeyRelease && xl.XPending(w->dpy)) {
                XEvent next;
                xl.XPeekEvent(w->dpy, &next);
                if (next.type == KeyPress && next.xkey.keycode == e.xkey.keycode && next.xkey.time == e.xkey.time)
                    continue;   // legacy servers repeat with a release/press pair
            }
            plat_key_set(key_of(xl.XLookupKeysym(&e.xkey, 0)), e.type == KeyPress);
        }
        else if (e.type == ConfigureNotify) {
            int cw = e.xconfigure.width, ch = e.xconfigure.height;
            uint64_t now = plat_now_ns();
            // another size that this program did not ask for, outside full screen and its change: the player's
            if ((cw != w->w || ch != w->h) && (cw != w->asked_w || ch != w->asked_h) && !w->fullscreen &&
                now >= w->quiet_ns)
                w->moved = 1, w->moved_ns = now;
            w->w = cw, w->h = ch;
        }
        else if (e.type == MotionNotify || e.type == ButtonPress || e.type == ButtonRelease || e.type == EnterNotify ||
                 e.type == LeaveNotify)
            mouse_event(&e);
    }
    cursor_apply(w);
    return !w->closed;
}

void plat_window_size(PlatWindow *w, int *width, int *height) { *width = w->w, *height = w->h; }
int plat_window_focused(PlatWindow *w) { return w->focused; }
// Xlib knows its X screen, which can span physical outputs. No per-output scanout query here.
PlatDisplay plat_window_display(PlatWindow *w) { return (void)w, (PlatDisplay){0}; }
uint32_t plat_window_display_events(void) { return 0; }
int plat_window_display_event(uint32_t n, PlatDisplayEvent *out) { return (void)n, (void)out, 0; }
int plat_window_display_counts(uint32_t count[PLAT_DISPLAY_KINDS]) {
    for (int i = 0; i < PLAT_DISPLAY_KINDS; i++) count[i] = 0;
    return 0;
}

const char *plat_window_vk_extension(void) { return VK_KHR_XLIB_SURFACE_EXTENSION_NAME; }

int plat_window_vk_surface(PlatWindow *w, void *instance, void *get_proc, uint64_t *surface, char *why, size_t cap) {
    PFN_vkCreateXlibSurfaceKHR create =
        (PFN_vkCreateXlibSurfaceKHR)((PFN_vkGetInstanceProcAddr)get_proc)((VkInstance)instance, "vkCreateXlibSurfaceKHR");
    VkXlibSurfaceCreateInfoKHR ci = {.sType = VK_STRUCTURE_TYPE_XLIB_SURFACE_CREATE_INFO_KHR, .dpy = w->dpy,
                                     .window = w->win};
    VkSurfaceKHR s = VK_NULL_HANDLE;
    VkResult r = create ? create((VkInstance)instance, &ci, NULL, &s) : VK_ERROR_EXTENSION_NOT_PRESENT;
    if (r != VK_SUCCESS) {
        snprintf(why, cap, "vkCreateXlibSurfaceKHR failed (VkResult %d)", (int)r);
        return 0;
    }
    *surface = (uint64_t)s;
    return 1;
}
int plat_window_fullscreen(PlatWindow *w, int on, PlatMode mode) {
    (void)mode;   // never asked for here: plat_monitor_modes_supported
    if (!w || !!on == w->fullscreen) return 1;
    XEvent e = {0};   // the window manager's _NET_WM_STATE request (EWMH): 1 add, 0 remove
    e.xclient.type = ClientMessage, e.xclient.window = w->win, e.xclient.format = 32;
    e.xclient.message_type = xl.XInternAtom(w->dpy, "_NET_WM_STATE", False);
    e.xclient.data.l[0] = on ? 1 : 0;
    e.xclient.data.l[1] = (long)xl.XInternAtom(w->dpy, "_NET_WM_STATE_FULLSCREEN", False);
    e.xclient.data.l[3] = 1;
    xl.XSendEvent(w->dpy, xl.XRootWindow(w->dpy, xl.XDefaultScreen(w->dpy)), False,
                  SubstructureRedirectMask | SubstructureNotifyMask, &e);
    xl.XFlush(w->dpy);
    w->fullscreen = !!on;
    w->moved = 0, w->quiet_ns = plat_now_ns() + 1000000000ull;   // the sizes of the change are the window manager's
    if (!on && w->later_w) place(w, w->later_w, w->later_h);       // a size chosen meanwhile
    w->later_w = w->later_h = 0;
    return 1;
}

int plat_window_to_monitor(PlatWindow *w, const char *monitor) {
    Placed on;
    if (!w || !monitor_at(w->dpy, monitor, &on)) return 0;
    plat_window_open_on(monitor);
    int full = w->fullscreen;
    if (full) plat_window_fullscreen(w, 0, (PlatMode){0});
    place(w, w->w, w->h);
    if (full) plat_window_fullscreen(w, 1, (PlatMode){0});
    return 1;
}

void plat_window_close(PlatWindow *w) {
    if (!w) return;
    if (w->focused) {
        __atomic_sub_fetch(&g_focused, 1, __ATOMIC_RELAXED);
        plat_keys_release();
    }
    __atomic_sub_fetch(&g_windows, 1, __ATOMIC_RELAXED);
    if (w->blank) xl.XFreeCursor(w->dpy, w->blank);
    xl.XDestroyWindow(w->dpy, w->win);
    xl.XCloseDisplay(w->dpy);
    free(w);
}
