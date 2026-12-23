// What the window (plat_win32_window.c) uses of the monitors. doc: docs/dev/reference/window.md#the-monitor
#pragma once
#include <windows.h>

#include "platform/platform.h"

HMONITOR win32_monitor(const char *id);   // the monitor with a PlatMonitor's id, NULL when it is not there (or id is "")
// The monitor put in a mode for this process only: 1, with its device for the reset; 0 when it refuses.
int win32_mode_set(HMONITOR mon, PlatMode mode, WCHAR device[CCHDEVICENAME]);
void win32_mode_reset(const WCHAR *device);   // back to the desktop's own mode
