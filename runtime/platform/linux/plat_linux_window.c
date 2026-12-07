// Linux: shared libraries, child processes and the picture's window. doc: docs/dev/reference/vk-present.md#the-window
//
// The window is an X11 window through Xlib (also served by XWayland), opened from libX11.so.6 at run time, so the
// executable needs no X11 library to start (a self-test or an off-screen replay runs without a display). Like the
// Windows one it never grabs the pointer or the keyboard and never goes full screen.
#include <X11/Xlib.h>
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
void *plat_lib_sym(void *lib, const char *name) { return lib ? dlsym(lib, name) : NULL; }
void plat_lib_close(void *lib) {
    if (lib) dlclose(lib);
}

// ---- child processes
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
    X(XDefaultScreen) X(XRootWindow) X(XDisplayWidth) X(XDisplayHeight) X(XBlackPixel) X(XLookupKeysym)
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

// ---- the keyboard: which keys are down, from the window's own KeyPress / KeyRelease events (no grab). X11 repeats a
// held key as a release and a press at the same time; the key reads up for that moment only.
// doc: docs/dev/reference/input.md#the-keyboard
static volatile int g_keys[PLAT_KEY_COUNT];

int plat_key_down(PlatKey k) { return k > PLAT_KEY_NONE && k < PLAT_KEY_COUNT && __atomic_load_n(&g_keys[k], __ATOMIC_RELAXED); }
void plat_key_set(PlatKey k, int down) {
    if (k > PLAT_KEY_NONE && k < PLAT_KEY_COUNT) __atomic_store_n(&g_keys[k], down != 0, __ATOMIC_RELAXED);
}
void plat_keys_release(void) {
    for (int k = 0; k < PLAT_KEY_COUNT; k++) __atomic_store_n(&g_keys[k], 0, __ATOMIC_RELAXED);
}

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

struct PlatWindow {
    Display *dpy;
    Window win;
    Atom wm_delete;
    int closed, focused, w, h;
};
static int g_windows, g_focused;   // windows open, of them with the focus (atomic: read from any thread)

int plat_input_focused(void) {
    return !__atomic_load_n(&g_windows, __ATOMIC_RELAXED) || __atomic_load_n(&g_focused, __ATOMIC_RELAXED) > 0;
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
    pw->win = xl.XCreateSimpleWindow(d, xl.XRootWindow(d, scr), 0, 0, (unsigned)w, (unsigned)h, 0,
                                     xl.XBlackPixel(d, scr), xl.XBlackPixel(d, scr));
    xl.XStoreName(d, pw->win, title);
    xl.XSelectInput(d, pw->win, StructureNotifyMask | FocusChangeMask | KeyPressMask | KeyReleaseMask);
    pw->wm_delete = xl.XInternAtom(d, "WM_DELETE_WINDOW", False);
    xl.XSetWMProtocols(d, pw->win, &pw->wm_delete, 1);
    xl.XMapWindow(d, pw->win);
    xl.XFlush(d);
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
        else if (e.type == KeyPress || e.type == KeyRelease)
            plat_key_set(key_of(xl.XLookupKeysym(&e.xkey, 0)), e.type == KeyPress);
        else if (e.type == ConfigureNotify) w->w = e.xconfigure.width, w->h = e.xconfigure.height;
    }
    return !w->closed;
}

void plat_window_size(PlatWindow *w, int *width, int *height) { *width = w->w, *height = w->h; }
int plat_window_focused(PlatWindow *w) { return w->focused; }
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
void plat_window_close(PlatWindow *w) {
    if (!w) return;
    if (w->focused) __atomic_sub_fetch(&g_focused, 1, __ATOMIC_RELAXED);
    __atomic_sub_fetch(&g_windows, 1, __ATOMIC_RELAXED);
    xl.XDestroyWindow(w->dpy, w->win);
    xl.XCloseDisplay(w->dpy);
    free(w);
}
