// Windows: the monitors by the name their maker gave them, the display modes each lists, and the change of mode of
// exclusive full screen. doc: docs/dev/reference/window.md#the-monitor
//
// A change is made with CDS_FULLSCREEN: Windows itself puts the desktop's mode back when the process ends, however it
// ends, and never saves it as the desktop's.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "plat_win32_display.h"

// The friendly name of the monitor fed by a GDI device ("\\.\DISPLAY1"); "" where it gives none (a laptop's panel).
static void maker_name(const WCHAR *device, char *out, int cap) {
    UINT32 np = 0, nm = 0;
    out[0] = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &np, &nm) != ERROR_SUCCESS || !np || !nm) return;
    DISPLAYCONFIG_PATH_INFO *paths = calloc(np, sizeof *paths);
    DISPLAYCONFIG_MODE_INFO *modes = calloc(nm, sizeof *modes);
    if (paths && modes && QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &np, paths, &nm, modes, NULL) == ERROR_SUCCESS)
        for (UINT32 i = 0; i < np && !out[0]; i++) {
            DISPLAYCONFIG_SOURCE_DEVICE_NAME source = {.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME,
                sizeof source, paths[i].sourceInfo.adapterId, paths[i].sourceInfo.id}};
            if (DisplayConfigGetDeviceInfo(&source.header) || wcscmp(source.viewGdiDeviceName, device)) continue;
            DISPLAYCONFIG_TARGET_DEVICE_NAME target = {.header = {DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME,
                sizeof target, paths[i].targetInfo.adapterId, paths[i].targetInfo.id}};
            if (!DisplayConfigGetDeviceInfo(&target.header))
                WideCharToMultiByte(CP_UTF8, 0, target.monitorFriendlyDeviceName, -1, out, cap, NULL, NULL);
        }
    free(modes);
    free(paths);
}

typedef struct { PlatMonitor *out; int n, cap; } Found;

static BOOL CALLBACK found(HMONITOR mon, HDC dc, RECT *r, LPARAM lp) {
    (void)dc, (void)r;
    Found *f = (Found *)lp;
    MONITORINFOEXW mi = {.cbSize = sizeof mi};
    if (f->n >= f->cap || !GetMonitorInfoW(mon, (MONITORINFO *)&mi)) return f->n < f->cap;
    PlatMonitor *m = &f->out[f->n++];
    const RECT *at = &mi.rcMonitor;
    *m = (PlatMonitor){.width = at->right - at->left, .height = at->bottom - at->top};
    WideCharToMultiByte(CP_UTF8, 0, mi.szDevice, -1, m->id, sizeof m->id, NULL, NULL);
    maker_name(mi.szDevice, m->name, sizeof m->name);
    if (!m->name[0]) snprintf(m->name, sizeof m->name, "Display %d", f->n);
    return TRUE;
}

int plat_monitor_list(PlatMonitor *out, int cap) {
    Found f = {out, 0, cap};
    EnumDisplayMonitors(NULL, NULL, found, (LPARAM)&f);
    return f.n;
}

static int wide_id(const char *id, WCHAR *out) {
    return id && id[0] && MultiByteToWideChar(CP_UTF8, 0, id, -1, out, CCHDEVICENAME) > 0;
}

int plat_monitor_modes_supported(void) { return 1; }

int plat_monitor_modes(const char *id, PlatMode *out, int cap) {
    WCHAR dev[CCHDEVICENAME];
    int n = 0, named = wide_id(id, dev);
    DEVMODEW m = {.dmSize = sizeof m};
    for (DWORD i = 0; n < cap && EnumDisplaySettingsW(named ? dev : NULL, i, &m); i++) {
        if (m.dmBitsPerPel != 32 || (m.dmDisplayFlags & DM_INTERLACED) || m.dmDisplayFrequency <= 1) continue;
        PlatMode p = {(int)m.dmPelsWidth, (int)m.dmPelsHeight, (int)m.dmDisplayFrequency};
        int seen = 0;   // the list repeats a mode for each way of scaling it
        for (int k = 0; k < n && !seen; k++) seen = !memcmp(&out[k], &p, sizeof p);
        if (!seen) out[n++] = p;
    }
    return n;
}

typedef struct { const WCHAR *device; HMONITOR mon; } Wanted;

static BOOL CALLBACK same(HMONITOR mon, HDC dc, RECT *r, LPARAM lp) {
    (void)dc, (void)r;
    Wanted *w = (Wanted *)lp;
    MONITORINFOEXW mi = {.cbSize = sizeof mi};
    if (GetMonitorInfoW(mon, (MONITORINFO *)&mi) && !wcscmp(mi.szDevice, w->device)) w->mon = mon;
    return !w->mon;
}

HMONITOR win32_monitor(const char *id) {
    WCHAR dev[CCHDEVICENAME];
    Wanted w = {dev, NULL};
    if (wide_id(id, dev)) EnumDisplayMonitors(NULL, NULL, same, (LPARAM)&w);
    return w.mon;
}

int win32_mode_set(HMONITOR mon, PlatMode mode, WCHAR device[CCHDEVICENAME]) {
    MONITORINFOEXW mi = {.cbSize = sizeof mi};
    if (!GetMonitorInfoW(mon, (MONITORINFO *)&mi)) return 0;
    DEVMODEW m = {.dmSize = sizeof m, .dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY | DM_BITSPERPEL,
                  .dmBitsPerPel = 32, .dmPelsWidth = (DWORD)mode.width, .dmPelsHeight = (DWORD)mode.height,
                  .dmDisplayFrequency = (DWORD)mode.hz};
    if (ChangeDisplaySettingsExW(mi.szDevice, &m, NULL, CDS_FULLSCREEN, NULL) != DISP_CHANGE_SUCCESSFUL) return 0;
    wcscpy(device, mi.szDevice);
    return 1;
}

void win32_mode_reset(const WCHAR *device) { ChangeDisplaySettingsExW(device, NULL, NULL, CDS_FULLSCREEN, NULL); }
