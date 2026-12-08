// The run's window as a player's window on the desktop (desktop.c): the pointer hidden over the picture while the
// player uses a controller or leaves the mouse alone, the display kept awake while the window is in front.
// doc: docs/dev/reference/window.md
#pragma once
#include <stdint.h>

// The settings' part (cursor-hide, keep-awake: their appliers and copies, the keep-awake capability), before the
// settings file is read, like the other modules' (app/main.c).
void desktop_settings(void);
// The thread that applies the two rules four times a second while the window is open; started by main.c when the run
// shows a window. desktop_report: what it did, for the end-of-run report.
void desktop_start(void);
void desktop_report(void);
// The two rows' values as the thread reads them (their appliers' copies), for the self-tests.
void desktop_options(int *cursor_hide, int *keep_awake);

// ---- the rules, pure (the self-tests check them without a window). Times are plat_now_ns.
#define DESKTOP_CURSOR_STILL_NS 2500000000ull   // the pointer hides after resting this long

// 1: the pointer is hidden over the picture now. The window has the focus and the settings menu is closed, and either
// the mouse has not moved for DESKTOP_CURSOR_STILL_NS or a controller was used since it last moved. moved_ns: its last
// movement, or when the window opened if later; pad_idle_ns: input_idle_ns (UINT64_MAX: no controller used yet).
int desktop_cursor_rule(int option_on, int focused, int menu_open, uint64_t now_ns, uint64_t moved_ns,
                        uint64_t pad_idle_ns);
// 1: the display is kept awake now: keep-awake on, the window has the focus and is not minimized.
int desktop_awake_rule(int option_on, int focused, int minimized);
