// Windows: shared libraries, child processes and the picture's window. doc: docs/dev/reference/vk-present.md#the-window
//
// The window is a plain Win32 top-level window: no raw input, no mouse capture or clipping, no full screen and no
// display mode change, so it never takes anything away from other programs; it only reports whether it has the
// keyboard focus. Its messages are pumped by the thread that opened it (the Vulkan back end's present thread).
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

// ---- the window
struct PlatWindow {
    HWND hwnd;
    volatile LONG closed, focused;
};

static LRESULT CALLBACK wnd_proc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    PlatWindow *w = (PlatWindow *)GetWindowLongPtrW(h, GWLP_USERDATA);
    switch (m) {
    case WM_CLOSE:   // the user asked: reported by plat_window_pump, the owner closes it
        if (w) InterlockedExchange(&w->closed, 1);
        return 0;
    case WM_SETFOCUS:
        if (w) InterlockedExchange(&w->focused, 1);
        break;
    case WM_KILLFOCUS:
        if (w) InterlockedExchange(&w->focused, 0);
        break;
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
    DestroyWindow(w->hwnd);
    MSG m;
    while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
    free(w);
}
