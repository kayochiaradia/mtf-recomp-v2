// Windows: shared libraries, child processes and the picture's window. doc: docs/dev/reference/vk-present.md#the-window
//
// The window is a plain Win32 top-level window: no raw input, no mouse capture or clipping, no full screen and no
// display mode change, so it never takes anything away from other programs; it reports whether it has the keyboard
// focus and the keys pressed in it. Its messages are pumped by the thread that opened it (the Vulkan back end's
// present thread).
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define VK_USE_PLATFORM_WIN32_KHR
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include "platform/platform.h"

// ---- shared libraries
void *plat_lib_open(const char *name) { return (void *)LoadLibraryA(name); }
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

// ---- the keyboard: which keys are down, from the window's own WM_KEYDOWN / WM_KEYUP (and their WM_SYS forms, which
// Alt and F10 produce). No hook and no raw input: a key pressed while another program has the focus never arrives.
// doc: docs/dev/reference/input.md#the-keyboard
static volatile LONG g_keys[PLAT_KEY_COUNT];

int plat_key_down(PlatKey k) { return k > PLAT_KEY_NONE && k < PLAT_KEY_COUNT && InterlockedCompareExchange(&g_keys[k], 0, 0); }
void plat_key_set(PlatKey k, int down) {
    if (k > PLAT_KEY_NONE && k < PLAT_KEY_COUNT) InterlockedExchange(&g_keys[k], down != 0);
}
void plat_keys_release(void) {
    for (int k = 0; k < PLAT_KEY_COUNT; k++) InterlockedExchange(&g_keys[k], 0);
}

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

// ---- the window
struct PlatWindow {
    HWND hwnd;
    volatile LONG closed, focused;
};
static volatile LONG g_windows, g_focused;   // windows open, of them with the focus

int plat_input_focused(void) {
    return !InterlockedCompareExchange(&g_windows, 0, 0) || InterlockedCompareExchange(&g_focused, 0, 0) > 0;
}

static LRESULT CALLBACK wnd_proc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    PlatWindow *w = (PlatWindow *)GetWindowLongPtrW(h, GWLP_USERDATA);
    switch (m) {
    case WM_CLOSE:   // the user asked: reported by plat_window_pump, the owner closes it
        if (w) InterlockedExchange(&w->closed, 1);
        return 0;
    case WM_SETFOCUS:
        if (w && !InterlockedExchange(&w->focused, 1)) InterlockedIncrement(&g_focused);
        break;
    case WM_KILLFOCUS:
        if (w && InterlockedExchange(&w->focused, 0)) InterlockedDecrement(&g_focused);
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
    case WM_ERASEBKGND:   // the swapchain covers it
        return 1;
    default:
        break;
    }
    return DefWindowProcW(h, m, wp, lp);
}

PlatWindow *plat_window_open(const char *title, int w, int h, char *why, size_t cap) {
    HINSTANCE inst = GetModuleHandleW(NULL);
    static ATOM cls;
    if (!cls) {
        WNDCLASSEXW wc = {.cbSize = sizeof wc, .style = CS_HREDRAW | CS_VREDRAW, .lpfnWndProc = wnd_proc,
                          .hInstance = inst, .hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW),
                          .lpszClassName = L"MtfRecompWindow"};
        cls = RegisterClassExW(&wc);
        if (!cls) {
            snprintf(why, cap, "RegisterClassEx failed (error %lu)", GetLastError());
            return NULL;
        }
    }
    RECT work;
    if (!SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0)) work = (RECT){0, 0, 1280, 720};
    DWORD style = WS_OVERLAPPEDWINDOW;
    RECT r = {0, 0, w, h};
    AdjustWindowRect(&r, style, FALSE);
    int fw = r.right - r.left, fh = r.bottom - r.top, ww = work.right - work.left, wh = work.bottom - work.top;
    if (fw > ww || fh > wh) {   // shrink the drawable area, keeping its shape, until the frame fits the work area
        double s = (double)(ww - (fw - w)) / w, t = (double)(wh - (fh - h)) / h;
        double k = s < t ? s : t;
        w = (int)(w * k), h = (int)(h * k);
        r = (RECT){0, 0, w, h};
        AdjustWindowRect(&r, style, FALSE);
        fw = r.right - r.left, fh = r.bottom - r.top;
    }
    PlatWindow *pw = calloc(1, sizeof *pw);
    wchar_t *wt = widen(title);
    pw->hwnd = CreateWindowExW(0, L"MtfRecompWindow", wt, style, work.left + (ww - fw) / 2, work.top + (wh - fh) / 2,
                               fw, fh, NULL, NULL, inst, NULL);
    free(wt);
    if (!pw->hwnd) {
        snprintf(why, cap, "CreateWindowEx failed (error %lu)", GetLastError());
        free(pw);
        return NULL;
    }
    SetWindowLongPtrW(pw->hwnd, GWLP_USERDATA, (LONG_PTR)pw);
    InterlockedIncrement(&g_windows);
    ShowWindow(pw->hwnd, SW_SHOWNOACTIVATE);   // shown without taking the focus from what the user is doing
    return pw;
}

int plat_window_pump(PlatWindow *w) {
    MSG m;
    while (PeekMessageW(&m, w->hwnd, 0, 0, PM_REMOVE)) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    return !InterlockedCompareExchange(&w->closed, 0, 0);
}

void plat_window_size(PlatWindow *w, int *width, int *height) {
    RECT r = {0};
    GetClientRect(w->hwnd, &r);
    *width = r.right - r.left, *height = r.bottom - r.top;
}

int plat_window_focused(PlatWindow *w) { return InterlockedCompareExchange(&w->focused, 0, 0) != 0; }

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

void plat_window_close(PlatWindow *w) {
    if (!w) return;
    SetWindowLongPtrW(w->hwnd, GWLP_USERDATA, 0);
    if (InterlockedExchange(&w->focused, 0)) InterlockedDecrement(&g_focused);
    InterlockedDecrement(&g_windows);
    DestroyWindow(w->hwnd);
    MSG m;
    while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
    free(w);
}
