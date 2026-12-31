// Windows: shared libraries, child processes and the picture's window. doc: docs/dev/reference/vk-present.md#the-window
//
// The window is a plain Win32 top-level window: no raw input, no mouse capture or clipping, so it
// never takes anything away from other programs; it reports whether it has the keyboard focus, the keys pressed
// in it and the mouse over it. Full screen is the window without its frame over its monitor (borderless), when asked,
// or that with the monitor in a display mode of its own while the game is in front (exclusive; plat_win32_display.c).
// It shows the program's icon (resource 1, tools/brand). Its messages are pumped by the thread that opened it (the
// dedicated window thread). The desktop's side of it (docs/dev/reference/window.md): it opens in front with
// the focus when asked, hides the pointer over its picture when asked, follows a monitor's scale (the manifest makes
// the process per-monitor DPI aware), and keeps the display awake for the thread that asks.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dbt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define VK_USE_PLATFORM_WIN32_KHR
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include "plat_win32_display.h"
#include "platform/plat_display_events.h"
#include "platform/platform.h"

#ifndef WM_DPICHANGED   // winuser.h names it from WINVER 0x0601 on
#define WM_DPICHANGED 0x02e0
#endif

// ---- shared libraries
void *plat_lib_open(const char *name) { return (void *)LoadLibraryA(name); }
void *plat_lib_open_system(const char *name) { return (void *)LoadLibraryExA(name, NULL, LOAD_LIBRARY_SEARCH_SYSTEM32); }
void *plat_lib_sym(void *lib, const char *name) { return lib ? (void *)(uintptr_t)GetProcAddress((HMODULE)lib, name) : NULL; }
void plat_lib_close(void *lib) {
    if (lib) FreeLibrary((HMODULE)lib);
}

// ---- child processes
static wchar_t *widen(const char *s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    wchar_t *w = malloc(sizeof(wchar_t) * (size_t)(n > 0 ? n : 1));
    if (w && n > 0) MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n);
    else if (w) w[0] = 0;
    return w;
}

// The command line of argv, each argument quoted the way CommandLineToArgvW reads it back.
static char *command_line(const char *const *argv) {
    size_t cap = 16;
    for (int i = 0; argv[i]; i++) cap += 2 * strlen(argv[i]) + 3;
    char *s = malloc(cap), *o = s;
    if (!s) return NULL;
    for (int i = 0; argv[i]; i++) {
        if (i) *o++ = ' ';
        *o++ = '"';
        size_t bs = 0;
        for (const char *p = argv[i]; *p; p++) {
            if (*p == '\\') { bs++; *o++ = '\\'; continue; }
            if (*p == '"') {
                for (size_t k = 0; k < bs + 1; k++) *o++ = '\\';
            }
            bs = 0;
            *o++ = *p;
        }
        for (size_t k = 0; k < bs; k++) *o++ = '\\';
        *o++ = '"';
    }
    *o = 0;
    return s;
}

int plat_process_run(const char *const *argv, const char *cwd, char *out, size_t cap) {
    if (out && cap) out[0] = 0;
    SECURITY_ATTRIBUTES sa = {sizeof sa, NULL, TRUE};
    HANDLE rd, wr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) return -1;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si = {.cb = sizeof si, .dwFlags = STARTF_USESTDHANDLES, .hStdOutput = wr, .hStdError = wr};
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    PROCESS_INFORMATION pi;
    char *cl = command_line(argv);
    wchar_t *wcl = cl ? widen(cl) : NULL, *wcwd = cwd ? widen(cwd) : NULL;
    BOOL ok = wcl && CreateProcessW(NULL, wcl, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, wcwd, &si, &pi);
    free(cl), free(wcl), free(wcwd);
    CloseHandle(wr);
    if (!ok) {
        CloseHandle(rd);
        return -1;
    }
    size_t have = 0;
    char buf[4096];
    DWORD n;
    while (ReadFile(rd, buf, sizeof buf, &n, NULL) && n) {
        if (!out || cap < 2) continue;
        for (DWORD i = 0; i < n; i++) {   // keep the last cap - 1 bytes
            if (have == cap - 1) memmove(out, out + 1, --have);
            out[have++] = buf[i];
        }
        out[have] = 0;
    }
    CloseHandle(rd);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess), CloseHandle(pi.hThread);
    return (int)code;
}

int plat_process_start(const char *const *argv) {
    STARTUPINFOW si = {.cb = sizeof si};
    PROCESS_INFORMATION pi;
    char *cl = command_line(argv);
    wchar_t *wcl = cl ? widen(cl) : NULL, *app = widen(argv[0]);
    BOOL ok = wcl && app && CreateProcessW(app, wcl, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi);
    free(cl), free(wcl), free(app);
    if (ok) CloseHandle(pi.hProcess), CloseHandle(pi.hThread);
    return ok != 0;
}

// ---- the keyboard: which keys are down, from the window's own WM_KEYDOWN / WM_KEYUP (and their WM_SYS forms, which
// Alt and F10 produce). No hook and no raw input: a key pressed while another program has the focus never arrives.
// doc: docs/dev/reference/input.md#the-keyboard
// The virtual-key code of a key message as a PlatKey; Shift, Ctrl and Alt by side (the scan code and the extended
// bit tell the sides apart: Microsoft's "About Keyboard Input", keystroke message flags).
static PlatKey key_of(WPARAM vk, LPARAM lp) {
    if (vk >= 'A' && vk <= 'Z') return (PlatKey)(PLAT_KEY_A + (vk - 'A'));
    if (vk >= '0' && vk <= '9') return (PlatKey)(PLAT_KEY_0 + (vk - '0'));
    if (vk >= VK_F1 && vk <= VK_F12) return (PlatKey)(PLAT_KEY_F1 + (vk - VK_F1));
    int extended = (lp >> 24) & 1;
    switch (vk) {
    case VK_SPACE: return PLAT_KEY_SPACE;
    case VK_RETURN: return PLAT_KEY_ENTER;
    case VK_ESCAPE: return PLAT_KEY_ESCAPE;
    case VK_TAB: return PLAT_KEY_TAB;
    case VK_BACK: return PLAT_KEY_BACKSPACE;
    case VK_UP: return PLAT_KEY_UP;
    case VK_DOWN: return PLAT_KEY_DOWN;
    case VK_LEFT: return PLAT_KEY_LEFT;
    case VK_RIGHT: return PLAT_KEY_RIGHT;
    case VK_SHIFT:
        return MapVirtualKeyW((lp >> 16) & 0xff, MAPVK_VSC_TO_VK_EX) == VK_RSHIFT ? PLAT_KEY_RSHIFT : PLAT_KEY_LSHIFT;
    case VK_CONTROL: return extended ? PLAT_KEY_RCTRL : PLAT_KEY_LCTRL;
    case VK_MENU: return extended ? PLAT_KEY_RALT : PLAT_KEY_LALT;
    default: return PLAT_KEY_NONE;
    }
}

// ---- the mouse: the window's own WM_MOUSEMOVE, button and wheel messages. doc: docs/dev/reference/ui.md#input
static volatile LONG g_mx, g_my, g_minside, g_mbuttons, g_mwheel;
static int g_mwheel_part;   // the window's thread only: what of a notch was turned so far (a precision touchpad's steps)
static volatile LONG64 g_moved_ns;     // the pointer's last real movement over the window (plat_now_ns)
static volatile LONG g_cursor_hide;    // asked: the pointer hidden over the window until it moves (plat_cursor_hide)

void plat_mouse(PlatMouse *out) {
    out->x = InterlockedCompareExchange(&g_mx, 0, 0), out->y = InterlockedCompareExchange(&g_my, 0, 0);
    out->inside = InterlockedCompareExchange(&g_minside, 0, 0);
    out->buttons = (unsigned)InterlockedCompareExchange(&g_mbuttons, 0, 0);
    out->wheel = InterlockedExchange(&g_mwheel, 0);
}

void plat_mouse_set(int x, int y, int inside, unsigned buttons, int wheel) {
    InterlockedExchange(&g_mx, x), InterlockedExchange(&g_my, y), InterlockedExchange(&g_minside, inside);
    InterlockedExchange(&g_mbuttons, (LONG)buttons), InterlockedExchangeAdd(&g_mwheel, wheel);
}

static void mouse_message(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    unsigned b = (wp & MK_LBUTTON ? 1u : 0u) | (wp & MK_RBUTTON ? 2u : 0u);
    if (m == WM_MOUSEWHEEL) {   // its position is the screen's
        POINT p = {(short)LOWORD(lp), (short)HIWORD(lp)};
        ScreenToClient(h, &p);
        g_mwheel_part += GET_WHEEL_DELTA_WPARAM(wp);
        plat_mouse_set(p.x, p.y, 1, b, g_mwheel_part / WHEEL_DELTA);
        g_mwheel_part %= WHEEL_DELTA;
        return;
    }
    if (m == WM_MOUSELEAVE) {
        plat_mouse_set(InterlockedCompareExchange(&g_mx, 0, 0), InterlockedCompareExchange(&g_my, 0, 0), 0, 0, 0);
        return;
    }
    int x = (short)LOWORD(lp), y = (short)HIWORD(lp), inside = InterlockedCompareExchange(&g_minside, 0, 0) != 0;
    if (!inside) {   // entering: ask for the leave message
        TRACKMOUSEEVENT t = {sizeof t, TME_LEAVE, h, 0};
        TrackMouseEvent(&t);
    }
    // Windows also sends WM_MOUSEMOVE when nothing moved (a window appearing under the pointer, a cursor change): only
    // a new position counts as the player moving the mouse. doc: docs/dev/reference/window.md#the-pointer
    if (m == WM_MOUSEMOVE && (!inside || x != InterlockedCompareExchange(&g_mx, 0, 0) ||
                              y != InterlockedCompareExchange(&g_my, 0, 0))) {
        InterlockedExchange64(&g_moved_ns, (LONG64)plat_now_ns());
        if (InterlockedExchange(&g_cursor_hide, 0)) SetCursor(LoadCursorW(NULL, (LPCWSTR)IDC_ARROW));
    }
    plat_mouse_set(x, y, 1, b, 0);
}

// ---- the monitors that go away and come back. doc: docs/dev/reference/window.md#monitors-that-come-and-go
static PlatDisplayLog g_displays = {.lock = PLAT_MUTEX_INIT};
static volatile LONG g_displays_told;   // a window was registered for them
// GUID_DEVINTERFACE_MONITOR (ntddvdeo.h), written out: no import library holds it here
static const GUID MONITOR_INTERFACE = {0xe6f07b5f, 0xee97, 0x4a90, {0xb0, 0x76, 0x33, 0xf5, 0x7b, 0xf4, 0xea, 0xa7}};

uint32_t plat_window_display_events(void) { return __atomic_load_n(&g_displays.total, __ATOMIC_ACQUIRE); }
int plat_window_display_event(uint32_t n, PlatDisplayEvent *out) { return plat_display_nth(&g_displays, n, out); }
int plat_window_display_counts(uint32_t count[PLAT_DISPLAY_KINDS]) {
    for (int i = 0; i < PLAT_DISPLAY_KINDS; i++) count[i] = __atomic_load_n(&g_displays.count[i], __ATOMIC_RELAXED);
    return InterlockedCompareExchange(&g_displays_told, 0, 0) != 0;
}

static HDEVNOTIFY monitors_follow(HWND h) {
    DEV_BROADCAST_DEVICEINTERFACE_W f = {.dbcc_size = sizeof f, .dbcc_devicetype = DBT_DEVTYP_DEVICEINTERFACE,
                                         .dbcc_classguid = MONITOR_INTERFACE};
    HDEVNOTIFY n = RegisterDeviceNotificationW(h, &f, DEVICE_NOTIFY_WINDOW_HANDLE);
    if (n) InterlockedExchange(&g_displays_told, 1);
    return n;
}

static void monitor_message(WPARAM event, LPARAM lp) {
    if (event != DBT_DEVICEREMOVECOMPLETE && event != DBT_DEVICEARRIVAL) return;   // the others carry no device
    const DEV_BROADCAST_DEVICEINTERFACE_W *d = (const DEV_BROADCAST_DEVICEINTERFACE_W *)lp;
    if (!d || d->dbcc_devicetype != DBT_DEVTYP_DEVICEINTERFACE ||
        memcmp(&d->dbcc_classguid, &MONITOR_INTERFACE, sizeof(GUID)))
        return;
    PlatDisplayKind kind = event == DBT_DEVICEARRIVAL ? PLAT_DISPLAY_ARRIVED : PLAT_DISPLAY_REMOVED;
    plat_display_note(&g_displays, (PlatDisplayEvent){.ns = plat_now_ns(), .kind = kind});
}

// ---- the window
struct PlatWindow {
    HWND hwnd;
    HDEVNOTIFY monitors;         // the registration for monitor messages (NULL: refused)
    PlatThread *owner;
    HANDLE stop;
    volatile LONG display_dirty, cursor_pending;
    volatile LONG64 hand;        // latest completed drag, width and height published together
    // The presenter owns the display cache. The window thread owns placement, DPI and drag state.
    HMONITOR display_monitor;
    PlatDisplay display;
    uint64_t display_checked;
    volatile LONG closed, focused;
    int fullscreen;
    PlatMode mode;               // exclusive full screen's (width 0: borderless)
    WCHAR mode_device[CCHDEVICENAME];   // the monitor in that mode now ("": none, or the game is behind)
    const char *to_monitor;      // plat_window_to_monitor's argument, for the length of its message
    volatile LONG cursor_hidden;
    WINDOWPLACEMENT placement;   // the framed window's, while full screen
    int fixed;                   // the size is the player's: kept in pixels across a change of scale (plat_window_resize)
    int later_w, later_h;        // a size asked for while full screen: given when it leaves (0: none)
    int drag_w, drag_h;          // the drawable area when a move or size loop began
};
static HICON g_icon, g_icon_small;
static volatile LONG g_windows, g_focused;   // windows open, of them with the focus
static volatile LONG g_focus_on_open, g_minimized;

int plat_input_focused(void) {
    return !InterlockedCompareExchange(&g_windows, 0, 0) || InterlockedCompareExchange(&g_focused, 0, 0) > 0;
}

// ---- the process's priority, by the focus. doc: docs/dev/reference/threads.md#the-process-priority
static volatile LONG g_priority;   // PlatPriority
static SRWLOCK g_priority_lock = SRWLOCK_INIT;   // the state read and the class set as one: the last caller sets the newest

static int priority_apply(void) {
    int ok = 1;
    AcquireSRWLockExclusive(&g_priority_lock);
    LONG when = InterlockedCompareExchange(&g_priority, 0, 0);
    int up = when == PLAT_PRIORITY_ALWAYS ||
             (when == PLAT_PRIORITY_FOCUS && InterlockedCompareExchange(&g_focused, 0, 0) > 0);
    DWORD want = up ? ABOVE_NORMAL_PRIORITY_CLASS : NORMAL_PRIORITY_CLASS, now = GetPriorityClass(GetCurrentProcess());
    // another class (high, idle) is the player's choice, in Task Manager or a shortcut: left as it is
    if (now != want && (now == NORMAL_PRIORITY_CLASS || now == ABOVE_NORMAL_PRIORITY_CLASS))
        ok = SetPriorityClass(GetCurrentProcess(), want) != 0;
    ReleaseSRWLockExclusive(&g_priority_lock);
    return ok;
}

int plat_priority_policy(PlatPriority when) {
    InterlockedExchange(&g_priority, (LONG)when);
    return priority_apply();
}

int plat_priority_raised(void) { return GetPriorityClass(GetCurrentProcess()) == ABOVE_NORMAL_PRIORITY_CLASS; }

// The window's focus came or went; counted once however often the system says so.
static int focus_note(PlatWindow *w, int focused) {
    if (InterlockedExchange(&w->focused, focused) == focused) return 0;
    if (focused) InterlockedIncrement(&g_focused);
    else InterlockedDecrement(&g_focused);
    priority_apply();
    return 1;
}

void plat_window_focus_on_open(int focus) { InterlockedExchange(&g_focus_on_open, focus != 0); }

void plat_window_state(PlatWindowState *out) {
    out->open = InterlockedCompareExchange(&g_windows, 0, 0) > 0;
    out->focused = InterlockedCompareExchange(&g_focused, 0, 0) > 0;
    out->minimized = InterlockedCompareExchange(&g_minimized, 0, 0) != 0;
    out->moved_ns = (uint64_t)InterlockedCompareExchange64(&g_moved_ns, 0, 0);
    out->cursor_hidden = InterlockedCompareExchange(&g_cursor_hide, 0, 0) != 0;
}

void plat_cursor_hide(int hide) { InterlockedExchange(&g_cursor_hide, hide != 0); }

// The pointer shape over the drawable area: none while hidden, else the class's arrow. Only while the pointer is over
// this window: the cursor is shared, and setting it with the pointer over another program would change theirs.
static void cursor_apply(PlatWindow *w) {
    int hide = InterlockedCompareExchange(&g_cursor_hide, 0, 0) != 0;
    if (InterlockedExchange(&w->cursor_hidden, hide) == hide) return;
    if (InterlockedCompareExchange(&g_minside, 0, 0)) SetCursor(hide ? NULL : LoadCursorW(NULL, (LPCWSTR)IDC_ARROW));
}

// ---- the size. doc: docs/dev/reference/window.md#the-size
static void client_size(HWND h, int *width, int *height) {
    RECT r = {0};
    GetClientRect(h, &r);
    *width = r.right - r.left, *height = r.bottom - r.top;
}

// The frame's extra size around a drawable area at dpi: the framed window's (full screen has none, but a size is
// always a framed window's).
static void frame_extra(UINT dpi, int *fw, int *fh) {
    RECT r = {0, 0, 1000, 1000};
    if (!dpi || !AdjustWindowRectExForDpi(&r, WS_OVERLAPPEDWINDOW, FALSE, 0, dpi))
        AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    *fw = r.right - r.left - 1000, *fh = r.bottom - r.top - 1000;
}

static char g_open_on[64];   // the opening thread's, read by the window's thread while that one waits for it
void plat_window_open_on(const char *monitor) { snprintf(g_open_on, sizeof g_open_on, "%s", monitor ? monitor : ""); }

// The work area of h's monitor (NULL: the one a window opens on) and the frame's extra size there.
static int work_of(HWND h, RECT *work, int *fw, int *fh) {
    HMONITOR mon = h ? MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST) : win32_monitor(g_open_on);
    if (!mon) mon = MonitorFromPoint((POINT){0, 0}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi = {.cbSize = sizeof mi};
    if (!GetMonitorInfoW(mon, &mi)) return 0;
    *work = mi.rcWork;
    frame_extra(h ? GetDpiForWindow(h) : GetDpiForSystem(), fw, fh);
    return 1;
}

// width x height made smaller, its shape kept, until it fits aw x ah.
static void fit(int *width, int *height, int aw, int ah) {
    if (*width <= aw && *height <= ah) return;
    double s = (double)aw / *width, t = (double)ah / *height, k = s < t ? s : t;
    *width = (int)(*width * k), *height = (int)(*height * k);
}

// The framed window's drawable area made width x height, centred on its monitor's work area.
static int place(HWND h, int width, int height) {
    RECT work;
    int fw, fh;
    if (!work_of(h, &work, &fw, &fh)) return 0;
    int ww = work.right - work.left, wh = work.bottom - work.top;
    fit(&width, &height, ww - fw, wh - fh);
    if (IsZoomed(h)) ShowWindow(h, SW_RESTORE);   // a chosen size is a framed window's, not a maximised one
    return SetWindowPos(h, NULL, work.left + (ww - width - fw) / 2, work.top + (wh - height - fh) / 2, width + fw,
                        height + fh, SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_NOACTIVATE) != 0;
}

int plat_window_work_area(PlatWindow *w, int *width, int *height) {
    RECT work;
    int fw, fh;
    if (!work_of(w ? w->hwnd : NULL, &work, &fw, &fh)) return 0;
    *width = work.right - work.left - fw, *height = work.bottom - work.top - fh;
    return 1;
}

static int resize_on_owner(PlatWindow *w, int width, int height, int fixed) {
    if (!w || width <= 0 || height <= 0) return 0;
    w->fixed = fixed;
    if (w->fullscreen) {   // given when it leaves full screen
        w->later_w = width, w->later_h = height;
        return 1;
    }
    return place(w->hwnd, width, height);
}

int plat_window_resized_by_hand(PlatWindow *w, int *width, int *height) {
    uint64_t size = w ? (uint64_t)InterlockedExchange64(&w->hand, 0) : 0;
    if (!size) return 0;
    *width = (int)(size >> 32), *height = (int)(uint32_t)size;
    return 1;
}

int plat_window_sizable(void) { return 1; }

// Only explicit settings changes need the new dimensions before returning. No pointers cross the message queue.
enum { WIN_AUTO = WM_APP + 1, WIN_FIXED, WIN_FULLSCREEN, WIN_CURSOR, WIN_MONITOR, WIN_COVER };
static int fullscreen_on_owner(PlatWindow *w, int on, PlatMode mode);
static int to_monitor_on_owner(PlatWindow *w, const char *monitor);
static void app_active(PlatWindow *w, int active);
static int cover(PlatWindow *w);
int plat_window_resize(PlatWindow *w, int width, int height, int fixed) {
    return w && SendMessageW(w->hwnd, fixed ? WIN_FIXED : WIN_AUTO, width, height) != 0;
}
int plat_window_fullscreen(PlatWindow *w, int on, PlatMode mode) {
    LPARAM packed = (LPARAM)mode.width << 32 | (LPARAM)mode.height << 16 | mode.hz;
    return w && SendMessageW(w->hwnd, WIN_FULLSCREEN, !!on, packed) != 0;
}
int plat_window_to_monitor(PlatWindow *w, const char *monitor) {
    if (!w) return 0;
    w->to_monitor = monitor;
    return SendMessageW(w->hwnd, WIN_MONITOR, 0, 0) != 0;
}

static LRESULT CALLBACK wnd_proc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    PlatWindow *w = (PlatWindow *)GetWindowLongPtrW(h, GWLP_USERDATA);
    switch (m) {
    case WIN_FIXED:
    case WIN_AUTO: return w && resize_on_owner(w, (int)wp, (int)lp, m == WIN_FIXED);
    case WIN_FULLSCREEN:
        return w && fullscreen_on_owner(w, !!wp, (PlatMode){(int)(lp >> 32), (int)(lp >> 16 & 0xffff), (int)(lp & 0xffff)});
    case WIN_MONITOR: return w && to_monitor_on_owner(w, w->to_monitor);
    case WIN_COVER:
        if (w && w->fullscreen && !IsIconic(h)) cover(w);
        return 0;
    case WM_ACTIVATEAPP:
        if (w) app_active(w, wp != 0);
        break;
    case WIN_CURSOR:
        if (w) {
            InterlockedExchange(&w->cursor_pending, 0);
            cursor_apply(w);
        }
        return 0;
    case WM_WINDOWPOSCHANGED:
        if (w) InterlockedOr(&w->display_dirty, 2);
        break;
    case WM_DEVICECHANGE:
        monitor_message(wp, lp);
        break;
    case WM_DISPLAYCHANGE:
        plat_display_note(&g_displays, (PlatDisplayEvent){.ns = plat_now_ns(), .kind = PLAT_DISPLAY_CHANGED,
                                                          .width = LOWORD(lp), .height = HIWORD(lp)});
        if (w) InterlockedOr(&w->display_dirty, 1);
        if (w && w->fullscreen) PostMessageW(h, WIN_COVER, 0, 0);   // the monitor has another size now
        break;
    case WM_CLOSE:   // the user asked: reported by plat_window_pump, the owner closes it
        if (w) InterlockedExchange(&w->closed, 1);
        return 0;
    case WM_SETCURSOR:   // over the drawable area: no pointer while it is hidden (the frame keeps the system's)
        if (LOWORD(lp) == HTCLIENT && InterlockedCompareExchange(&g_cursor_hide, 0, 0)) {
            SetCursor(NULL);
            if (w) InterlockedExchange(&w->cursor_hidden, 1);
            return TRUE;
        }
        break;
    case WM_DPICHANGED:   // moved to a monitor of another scale: the size Windows proposes keeps it as large to the eye
        if (w && !w->fullscreen) {   // a size the player chose keeps its pixels: only the frame follows the scale
            const RECT *r = (const RECT *)lp;
            int cw, ch, fw, fh;
            client_size(h, &cw, &ch);
            frame_extra(HIWORD(wp), &fw, &fh);
            int pw = w->fixed ? cw + fw : r->right - r->left, ph = w->fixed ? ch + fh : r->bottom - r->top;
            SetWindowPos(h, NULL, r->left, r->top, pw, ph, SWP_NOZORDER | SWP_NOACTIVATE);
        }
        return 0;
    case WM_ENTERSIZEMOVE:   // the player drags the window or its frame
        if (w) client_size(h, &w->drag_w, &w->drag_h);
        break;
    case WM_EXITSIZEMOVE:   // the drag ended: another size is the player's (not a move, not maximised)
        if (w && !w->fullscreen && !IsZoomed(h) && !IsIconic(h)) {
            int cw, ch;
            client_size(h, &cw, &ch);
            if (cw > 0 && ch > 0 && (cw != w->drag_w || ch != w->drag_h)) {
                w->fixed = 1;
                InterlockedExchange64(&w->hand, ((LONG64)cw << 32) | ch);
            }
        }
        break;
    case WM_SIZE:   // minimized to the taskbar, or shown again
        if (wp == SIZE_MINIMIZED || wp == SIZE_RESTORED || wp == SIZE_MAXIMIZED)
            InterlockedExchange(&g_minimized, wp == SIZE_MINIMIZED);
        break;
    case WM_SETFOCUS:
        if (w) focus_note(w, 1);
        break;
    case WM_KILLFOCUS:
        if (w) focus_note(w, 0);
        plat_keys_release();   // the key-up of a key held while the focus left goes to the other program
        break;
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
    case WM_KEYUP:
    case WM_SYSKEYUP: {
        PlatKey k = key_of(wp, lp);
        if (k == PLAT_KEY_NONE) break;
        plat_key_set(k, m == WM_KEYDOWN || m == WM_SYSKEYDOWN);
        if (wp == VK_MENU || wp == VK_F10) return 0;   // Alt and F10 alone would open the window menu and hold keys
        break;
    }
    case WM_MOUSEMOVE:
    case WM_LBUTTONDOWN:
    case WM_LBUTTONUP:
    case WM_RBUTTONDOWN:
    case WM_RBUTTONUP:
    case WM_MOUSEWHEEL:
    case WM_MOUSELEAVE:
        mouse_message(h, m, wp, lp);
        if (w) cursor_apply(w);
        return 0;
    case WM_ERASEBKGND:   // the swapchain covers it
        return 1;
    default:
        break;
    }
    return DefWindowProcW(h, m, wp, lp);
}

static PlatWindow *open_on_owner(const char *title, int w, int h, char *why, size_t cap) {
    HINSTANCE inst = GetModuleHandleW(NULL);
    static ATOM cls;
    if (!cls) {
        // the program's icon (resource 1, linked in by tools/build/build.py; none: the system's default)
        g_icon = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXICON),
                                   GetSystemMetrics(SM_CYICON), 0);
        g_icon_small = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON),
                                         GetSystemMetrics(SM_CYSMICON), 0);
        WNDCLASSEXW wc = {.cbSize = sizeof wc, .style = CS_HREDRAW | CS_VREDRAW, .lpfnWndProc = wnd_proc,
                          .hInstance = inst, .hIcon = g_icon, .hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW),
                          .lpszClassName = L"MtfRecompWindow", .hIconSm = g_icon_small};
        cls = RegisterClassExW(&wc);
        if (!cls) {
            snprintf(why, cap, "RegisterClassEx failed (error %lu)", GetLastError());
            return NULL;
        }
    }
    PlatWindow *pw = calloc(1, sizeof *pw);
    if (!pw || !(pw->stop = CreateEventW(NULL, TRUE, FALSE, NULL))) {
        snprintf(why, cap, "cannot allocate window or stop event");
        free(pw);
        return NULL;
    }
    wchar_t *wt = widen(title);
    // made hidden, then sized and centred on the work area of the monitor it landed on, at that monitor's scale (a
    // frame's size depends on it); larger than that area, made smaller keeping its shape
    pw->hwnd = CreateWindowExW(0, L"MtfRecompWindow", wt, WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, w, h, NULL,
                               NULL, inst, NULL);
    free(wt);
    if (!pw->hwnd) {
        snprintf(why, cap, "CreateWindowEx failed (error %lu)", GetLastError());
        CloseHandle(pw->stop);
        free(pw);
        return NULL;
    }
    SetWindowLongPtrW(pw->hwnd, GWLP_USERDATA, (LONG_PTR)pw);
    pw->monitors = monitors_follow(pw->hwnd);
    HMONITOR on = win32_monitor(g_open_on);
    MONITORINFO mi = {.cbSize = sizeof mi};
    if (on && GetMonitorInfoW(on, &mi))
        SetWindowPos(pw->hwnd, NULL, mi.rcWork.left, mi.rcWork.top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    place(pw->hwnd, w, h);
    InterlockedIncrement(&g_windows);
    // doc: docs/dev/reference/window.md#the-focus
    if (InterlockedCompareExchange(&g_focus_on_open, 0, 0)) {
        // In front with the keyboard focus, as any program the player starts: the gamepads count only for the window
        // with the focus (plat_input_focused), so a player holding a controller needs no click. Windows grants this
        // to a program started by the one in front; otherwise it flashes the taskbar button (SetForegroundWindow).
        ShowWindow(pw->hwnd, SW_SHOWNORMAL);
        SetForegroundWindow(pw->hwnd);
    } else {
        ShowWindow(pw->hwnd, SW_SHOWNOACTIVATE);   // shown without taking the focus from what the user is doing
    }
    return pw;
}

int plat_window_pump(PlatWindow *w) {
    if (InterlockedCompareExchange(&g_cursor_hide, 0, 0) != InterlockedCompareExchange(&w->cursor_hidden, 0, 0) &&
        !InterlockedExchange(&w->cursor_pending, 1) && !PostMessageW(w->hwnd, WIN_CURSOR, 0, 0))
        InterlockedExchange(&w->cursor_pending, 0);
    return !InterlockedCompareExchange(&w->closed, 0, 0);
}

void plat_window_size(PlatWindow *w, int *width, int *height) {
    RECT r = {0};
    GetClientRect(w->hwnd, &r);
    *width = r.right - r.left, *height = r.bottom - r.top;
}

int plat_window_focused(PlatWindow *w) { return InterlockedCompareExchange(&w->focused, 0, 0) != 0; }

// Match the window's GDI source to an active path. A cloned source can feed several
// physical targets, so no individual target's rate describes the entire source there.
static uint32_t path_refresh(const WCHAR *device) {
    UINT32 np = 0, nm = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &np, &nm) != ERROR_SUCCESS || !np || !nm) return 0;
    DISPLAYCONFIG_PATH_INFO *paths = calloc(np, sizeof *paths);
    DISPLAYCONFIG_MODE_INFO *modes = calloc(nm, sizeof *modes);
    uint32_t mhz = 0;
    if (paths && modes && QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &np, paths, &nm, modes, NULL) == ERROR_SUCCESS) {
        int matched = 0;
        for (UINT32 i = 0; i < np; i++) {
            DISPLAYCONFIG_SOURCE_DEVICE_NAME source = {0};
            source.header = (DISPLAYCONFIG_DEVICE_INFO_HEADER){DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME,
                sizeof source, paths[i].sourceInfo.adapterId, paths[i].sourceInfo.id};
            if (DisplayConfigGetDeviceInfo(&source.header) || wcscmp(source.viewGdiDeviceName, device)) continue;
            if (matched++) { mhz = 0; break; }
            DISPLAYCONFIG_RATIONAL hz = paths[i].targetInfo.refreshRate;
            UINT32 idx = paths[i].targetInfo.modeInfoIdx;
            if (idx < nm && modes[idx].infoType == DISPLAYCONFIG_MODE_INFO_TYPE_TARGET) {
                DISPLAYCONFIG_RATIONAL signal = modes[idx].targetMode.targetVideoSignalInfo.vSyncFreq;
                if (signal.Numerator && signal.Denominator) hz = signal;
            }
            if (hz.Denominator) mhz = (uint32_t)(((uint64_t)hz.Numerator * 1000 + hz.Denominator / 2) / hz.Denominator);
        }
    }
    free(modes);
    free(paths);
    return mhz;
}

// doc: docs/dev/reference/vk-present.md#variable-refresh
PlatDisplay plat_window_display(PlatWindow *w) {
    if (!w) return (PlatDisplay){0};
    uint64_t now = plat_now_ns();
    // Refresh-only changes need not resize the window or invalidate a Vulkan swapchain.
    LONG dirty = InterlockedExchange(&w->display_dirty, 0);
    int current = !(dirty & 1) && w->display_checked && now - w->display_checked < 5000000000ull;
    if (current && !dirty) return w->display;
    HMONITOR mon = MonitorFromWindow(w->hwnd, MONITOR_DEFAULTTONEAREST);
    if (current && mon == w->display_monitor) return w->display;
    w->display_monitor = mon;
    w->display_checked = now;
    w->display = (PlatDisplay){0};
    MONITORINFOEXW mi = {.cbSize = sizeof mi};
    if (GetMonitorInfoW(mon, (MONITORINFO *)&mi)) {
        WideCharToMultiByte(CP_UTF8, 0, mi.szDevice, -1, w->display.name, sizeof w->display.name, NULL, NULL);
        w->display.refresh_mhz = path_refresh(mi.szDevice);
        DEVMODEW dm = {.dmSize = sizeof dm};
        if (!w->display.refresh_mhz && EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm) &&
            dm.dmDisplayFrequency > 1) w->display.refresh_mhz = dm.dmDisplayFrequency * 1000;
    }
    return w->display;
}

const char *plat_window_vk_extension(void) { return VK_KHR_WIN32_SURFACE_EXTENSION_NAME; }

int plat_window_vk_surface(PlatWindow *w, void *instance, void *get_proc, uint64_t *surface, char *why, size_t cap) {
    PFN_vkCreateWin32SurfaceKHR create =
        (PFN_vkCreateWin32SurfaceKHR)((PFN_vkGetInstanceProcAddr)get_proc)((VkInstance)instance, "vkCreateWin32SurfaceKHR");
    VkWin32SurfaceCreateInfoKHR ci = {.sType = VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR,
                                      .hinstance = GetModuleHandleW(NULL), .hwnd = w->hwnd};
    VkSurfaceKHR s = VK_NULL_HANDLE;
    VkResult r = create ? create((VkInstance)instance, &ci, NULL, &s) : VK_ERROR_EXTENSION_NOT_PRESENT;
    if (r != VK_SUCCESS) {
        snprintf(why, cap, "vkCreateWin32SurfaceKHR failed (VkResult %d)", (int)r);
        return 0;
    }
    *surface = (uint64_t)s;
    return 1;
}

// ---- full screen (the window's thread). doc: docs/dev/reference/window.md#the-full-screen-mode
static void mode_release(PlatWindow *w) {
    if (!w->mode_device[0]) return;
    WCHAR device[CCHDEVICENAME];
    wcscpy(device, w->mode_device);
    w->mode_device[0] = 0;   // first: the reset sends this window its messages before it returns
    win32_mode_reset(device);
}

// The frameless window over its whole monitor, that one in the mode asked for. 0 when it refused the mode.
static int cover(PlatWindow *w) {
    HMONITOR mon = MonitorFromWindow(w->hwnd, MONITOR_DEFAULTTONEAREST);
    int ok = 1;
    if (w->mode.width && !w->mode_device[0] && !(ok = win32_mode_set(mon, w->mode, w->mode_device)))
        w->mode = (PlatMode){0};
    MONITORINFO mi = {.cbSize = sizeof mi};   // after the change: its size is the mode's
    if (!GetMonitorInfoW(mon, &mi)) return 0;
    const RECT *r = &mi.rcMonitor;
    SetWindowPos(w->hwnd, HWND_TOP, r->left, r->top, r->right - r->left, r->bottom - r->top,
                 SWP_NOOWNERZORDER | SWP_FRAMECHANGED | SWP_NOACTIVATE);
    return ok;
}

// Another program came to the front, or the game came back: in exclusive full screen the desktop gets its own mode
// and the window goes to the taskbar until the player returns.
static void app_active(PlatWindow *w, int active) {
    if (!w->fullscreen || !w->mode.width) return;
    if (!active && w->mode_device[0]) {
        mode_release(w);
        ShowWindow(w->hwnd, SW_SHOWMINNOACTIVE);
    } else if (active && !w->mode_device[0]) {
        if (IsIconic(w->hwnd)) ShowWindow(w->hwnd, SW_RESTORE);
        PostMessageW(w->hwnd, WIN_COVER, 0, 0);   // once the activation is over
    }
}

static int fullscreen_on_owner(PlatWindow *w, int on, PlatMode mode) {
    if (!on) mode = (PlatMode){0};
    if (!!on == w->fullscreen && !memcmp(&mode, &w->mode, sizeof mode)) return 1;
    mode_release(w);
    w->mode = mode;
    if (on && w->fullscreen) return cover(w);   // another mode
    if (on) {
        w->placement.length = sizeof w->placement;
        if (!GetWindowPlacement(w->hwnd, &w->placement)) return 0;
        SetWindowLongPtrW(w->hwnd, GWL_STYLE, (GetWindowLongPtrW(w->hwnd, GWL_STYLE) & ~WS_OVERLAPPEDWINDOW) | WS_POPUP);
        w->fullscreen = 1;
        return cover(w);
    } else {
        SetWindowLongPtrW(w->hwnd, GWL_STYLE, (GetWindowLongPtrW(w->hwnd, GWL_STYLE) & ~WS_POPUP) | WS_OVERLAPPEDWINDOW);
        SetWindowPlacement(w->hwnd, &w->placement);
        SetWindowPos(w->hwnd, NULL, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED | SWP_NOACTIVATE);
        if (w->later_w) place(w->hwnd, w->later_w, w->later_h);   // a size chosen meanwhile
        w->later_w = w->later_h = 0;
    }
    w->fullscreen = 0;
    return 1;
}

static int to_monitor_on_owner(PlatWindow *w, const char *monitor) {
    HMONITOR to = win32_monitor(monitor);
    if (!to) return 0;
    if (to == MonitorFromWindow(w->hwnd, MONITOR_DEFAULTTONEAREST)) return 1;
    PlatMode mode = w->mode;
    int full = w->fullscreen, width, height;
    if (full) fullscreen_on_owner(w, 0, mode);
    if (IsZoomed(w->hwnd)) ShowWindow(w->hwnd, SW_RESTORE);
    client_size(w->hwnd, &width, &height);
    MONITORINFO mi = {.cbSize = sizeof mi};
    if (!GetMonitorInfoW(to, &mi)) return 0;
    SetWindowPos(w->hwnd, NULL, mi.rcWork.left, mi.rcWork.top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    place(w->hwnd, width, height);
    if (full) fullscreen_on_owner(w, 1, mode);
    return 1;
}

void plat_window_icon(const uint8_t *rgba, int size) { (void)rgba, (void)size; }

// ---- the display kept awake: the thread's execution state (SetThreadExecutionState), which Windows drops when the
// thread ends. doc: docs/dev/reference/window.md#keep-awake
int plat_display_awake_supported(void) { return 1; }
int plat_display_awake(int on) {
    return SetThreadExecutionState(on ? ES_CONTINUOUS | ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED : ES_CONTINUOUS) != 0;
}

// ---- what the manifest (tools/brand/mtf-recomp.manifest, linked as resource 24/1) made of the process: the user32
// calls looked up by name, as they exist from Windows 10 1607 on (before that the answer is "not aware").
// doc: docs/dev/reference/window.md#the-manifest
int plat_manifest_in_effect(int *dpi_v2, int *utf8) {
    typedef HANDLE(WINAPI * GetCtx)(void);
    typedef BOOL(WINAPI * SameCtx)(HANDLE, HANDLE);
    HMODULE u = GetModuleHandleW(L"user32.dll");
    GetCtx get = u ? (GetCtx)(void *)GetProcAddress(u, "GetThreadDpiAwarenessContext") : NULL;
    SameCtx same = u ? (SameCtx)(void *)GetProcAddress(u, "AreDpiAwarenessContextsEqual") : NULL;
    *dpi_v2 = get && same && same(get(), (HANDLE)(intptr_t)-4);   // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2
    *utf8 = GetACP() == CP_UTF8;
    return 1;
}

typedef struct {
    const char *title;
    int width, height;
    char *why;
    size_t cap;
    PlatMutex lock;
    PlatCond ready;
    int done;
    PlatWindow *window;
} WindowStart;

// A single PeekMessageW took 410 ms on a device change even with no queued messages.
// Keep all dispatch on the HWND owner. The presenter never holds a lock needed by this thread.
// doc: docs/dev/reference/window.md#window-thread
static void window_main(void *arg) {
    WindowStart *start = arg;
    PlatWindow *w = open_on_owner(start->title, start->width, start->height, start->why, start->cap);
    plat_mutex_lock(&start->lock);
    start->window = w;
    start->done = 1;
    plat_cond_signal(&start->ready);
    plat_mutex_unlock(&start->lock);   // last use of the caller's stack
    if (!w) return;

    for (;;) {
        DWORD wake = MsgWaitForMultipleObjectsEx(1, &w->stop, INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        if (wake == WAIT_OBJECT_0) break;
        if (wake == WAIT_FAILED) {
            InterlockedExchange(&w->closed, 1);
            WaitForSingleObject(w->stop, INFINITE);
            break;
        }
        MSG m;
        if (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) {
            if (m.message == WM_QUIT) InterlockedExchange(&w->closed, 1);
            else {
                TranslateMessage(&m);
                DispatchMessageW(&m);
            }
        }
    }
    mode_release(w);
    SetWindowLongPtrW(w->hwnd, GWLP_USERDATA, 0);
    if (focus_note(w, 0)) plat_keys_release();
    InterlockedDecrement(&g_windows);
    if (w->monitors) UnregisterDeviceNotification(w->monitors);
    DestroyWindow(w->hwnd);
}

PlatWindow *plat_window_open(const char *title, int width, int height, char *why, size_t cap) {
    WindowStart start = {.title = title, .width = width, .height = height, .why = why, .cap = cap};
    PlatThread *owner = plat_thread_start(window_main, &start, 0, "window");
    if (!owner) {
        snprintf(why, cap, "cannot start the window thread");
        return NULL;
    }
    plat_mutex_lock(&start.lock);
    while (!start.done) plat_cond_wait(&start.ready, &start.lock);
    plat_mutex_unlock(&start.lock);
    if (start.window) start.window->owner = owner;
    else plat_thread_join(owner);
    return start.window;
}

void plat_window_close(PlatWindow *w) {
    if (!w) return;
    PostMessageW(w->hwnd, WM_CANCELMODE, 0, 0);   // let a system menu or a resize loop return
    SetEvent(w->stop);
    plat_thread_join(w->owner);
    CloseHandle(w->stop);
    free(w);
}

int plat_window_test_focus(PlatWindow *w, int focused) {
    return PostMessageW(w->hwnd, focused ? WM_SETFOCUS : WM_KILLFOCUS, 0, 0) != 0;
}

int plat_window_test_messages(PlatWindow *w) {
    // Only the test window receives these events. No system input or foreground changes.
    return PostMessageW(w->hwnd, WM_KEYDOWN, VK_F8, 1) &&
           PostMessageW(w->hwnd, WM_KILLFOCUS, 0, 0) && PostMessageW(w->hwnd, WM_CLOSE, 0, 0);
}
