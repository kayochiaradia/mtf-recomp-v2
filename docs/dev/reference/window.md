# The window on the desktop

The game's window as a player's window (plano-10, PC adaptations D1, D3, D4, D5): it opens in front so a controller
works at once, the mouse pointer gets out of the way, the display does not go to sleep in the middle of a match, and
the executable tells Windows it draws at the monitor's own scale. The window itself (its size, the picture's blit, full
screen) is `vk-present.md#the-window`; closing it asks the game to close first (`#closing`); the controllers are
`input.md`.

| Option | Default | Menu | What it does |
|---|---|---|---|
| `window-focus` | `1` | none (command line, `MTF_WINDOW_FOCUS`) | the window opens in front with the keyboard focus; `0` behind what has the focus (automated runs) |
| `cursor-hide` | `1` | Graphics, Window, "Hide mouse pointer" | the pointer hides over the picture when a controller is used or the mouse rests 2.5 s |
| `keep-awake` | `1` | Graphics, Window, "Keep screen awake" (Windows only) | the display does not dim or sleep while the window is in front |

`cursor-hide` and `keep-awake` apply at once (their appliers, `runtime/app/desktop.c`); `window-focus` is read when the
window opens. How each effect was proven: `../../tested/settings.md#the-window-on-the-desktop`.

## The focus

The gamepads count only for the window that has the keyboard focus (`plat_input_focused`, `input.md`): a window that
opens behind the program the player started it from takes no controller input until it is clicked. On the console the
game is in front from its first frame. So by default the window opens as any program the player starts: shown
normally and brought to the front (`plat_window_focus_on_open(1)`, then on Windows `ShowWindow(SW_SHOWNORMAL)` and
`SetForegroundWindow`).

Windows decides whether that is allowed (its foreground lock): a program started by the one in front (Explorer,
Steam, a launcher, a terminal) may take the front; one started by a program in the background may not, and Windows
flashes its taskbar button instead. Nothing forces it (no attached input queues, no simulated keys).

Automated runs must never take the owner's keyboard: the gate, `tools/gfx/hw_measure.py`, `tools/build/nro_setup.py`
and every route's `Run:` line pass `--window-focus 0`, which shows the window without activating it
(`SW_SHOWNOACTIVATE`, the only behaviour before plano-10). The same in the environment: `MTF_WINDOW_FOCUS=0`.

On Linux (X11) `--window-focus 0` sets `_NET_WM_USER_TIME` to 0 before the window is mapped, which tells an EWMH window
manager not to focus it; with `1` the window manager's own rule for a new window applies. Under gamescope (Steam Deck's
game mode) the compositor gives the game the focus itself.

The log says where the window ended up: `desktop: the window is open, in front with the keyboard focus (window-focus
1)` or `... without the keyboard focus (window-focus 0)`, then each change (`desktop: the window has the keyboard
focus`, `... lost the keyboard focus`; the first twelve changes of the pointer and the focus, then counted).

## The pointer

`desktop_cursor_rule` (pure, `runtime/app/desktop.c`), applied four times a second by the thread `desktop`: the pointer
is hidden over the picture when the window has the focus, the settings menu is closed (the menu is drawn for the mouse
too) and either

- a controller was used since the mouse last moved (a button held or a stick tilted past a quarter on any connected
  controller, the keyboard's Pro Controller included: `input_idle_ns`, measured on hid's sampling thread before the
  menu's hold), or
- the mouse has not moved for 2.5 s (`DESKTOP_CURSOR_STILL_NS`), counted from when the window opened at the latest.

It shows again at the first movement: the window's own message handler (`WM_MOUSEMOVE` with a new position on
Windows, `MotionNotify` on X11) clears the hide at once, before the rule's next look. Windows also sends `WM_MOUSEMOVE`
when nothing moved (a window appearing under the pointer, a cursor change): those do not count.

How it is hidden: on Windows the window answers `WM_SETCURSOR` over its drawable area with no cursor (`SetCursor(NULL)`;
the frame keeps the system's), and the pump applies a change while the pointer is over the window only, since the
cursor is shared with the program under it. On X11 the window gets an empty 1x1 cursor (`XDefineCursor`), which X shows
only over that window. Nothing hides the pointer anywhere else, captures it or clips it (`ShowCursor` is never called).

The log: `desktop: pointer hidden (a controller was used)`, `(the mouse rested 2.5 s)`, `desktop: pointer shown (the
mouse moved)`, `(the settings menu is open)`, `(the window lost the focus)`, `(cursor-hide 0)`; at the end of the run
the counts (`desktop: the window was open ... s; pointer hidden N times by a controller and M by the mouse
resting ...`).

## Keep awake

Windows counts the mouse and the keyboard as activity, not a gamepad and not a picture that moves: a match played with
a controller has the display dimmed and turned off by the power plan's timers. The console counts its controllers.
With `keep-awake` on (the default), while the window has the focus and is not minimized (`desktop_awake_rule`), the
thread `desktop` asks Windows to keep the display and the computer on
(`SetThreadExecutionState(ES_CONTINUOUS | ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED)`) and gives the request back
(`ES_CONTINUOUS` alone) as soon as the window goes behind another program, is minimized, or the row is turned off. The
request belongs to that thread, which lives for the run; Windows drops it when the process ends, so nothing stays held
after a crash. `powercfg /requests` (as administrator) lists it under DISPLAY and SYSTEM while it holds; without
rights, `CallNtPowerInformation(SystemExecutionState)` has bit 0x2 set while any program keeps the display on.

The log: `desktop: display kept awake (the window is in front)`, `desktop: display left to the system's idle timers
again (the window lost the focus | the window is minimized | keep-awake 0)`, and the seconds held at the end.

Linux: not done yet. The way is the desktop's inhibitor (`org.freedesktop.ScreenSaver.Inhibit` over D-Bus); under
gamescope it must stay off (the session keeps itself awake). There the capability `keep-awake` is false, so the row is
not shown, and the log says once `desktop: the display is not kept awake: not done on this system yet`.

## The manifest

`tools/brand/mtf-recomp.manifest` (versioned) is linked into `mtf-recomp.exe` and `mtf-recomp-selftest.exe` as resource
24/1: `tools/brand/make_icon.py` copies it beside the icon into `build/brand` and names it in `mtf-recomp.rc`
(`1 24 "mtf-recomp.manifest"`), which `tools/build/build.py` compiles with the toolchain's windres. It declares:

- per-monitor DPI awareness, v2 (`PerMonitorV2, PerMonitor`; `true/pm` for older readers): the window's sizes and the
  swapchain are the monitor's real pixels. Without it, on a display at 125 or 150 % Windows draws the window at 100 %
  and stretches it (a blurred picture, virtual sizes in the log). Moving the window to a monitor of another scale sends
  `WM_DPICHANGED`; the window takes the size Windows proposes (not in full screen, which follows the monitor anyway).
- the UTF-8 code page (`activeCodePage`, Windows 10 1903 and later): a folder whose name has letters outside ASCII (the
  user's name, a save folder) reaches the C library and the "A" calls as the runtime's UTF-8 strings say.
- `asInvoker`: run as the user who started it, never asking for administrator rights.

The log says what Windows made of it: `host: the manifest made the process per-monitor DPI aware (v2), its code page
UTF-8`. Linux executables carry no manifest.

## Closing

Closing the window (its close button, Alt+F4) asks the game to close, as the console's HOME menu does when the player
closes the software, instead of cutting it off (plano-10 D9). The game locks its exit early in its boot
(`ISelfController` 1 `LockExit`, from `nn::oe::EnterExitRequestHandlingSection`) and keeps it locked: on the console a
close then comes to it as message 4 (ExitRequest), and the game answers by finishing what it does and unlocking
(`UnlockExit`). Here:

1. The present thread sees the window closed and hands it to the back end's thread `vk-close`
   (`vk-backend.md#the-end-of-a-run`: the end of the run must not be on one of the back end's own threads), which
   starts the thread `close-wait` and returns.
2. `applet_exit_request` (`runtime/sdk/services/applet.c`) queues message 4 and signals the message event, as the
   focus messages are (`services.md`): `appletOE: exit requested (message 4 queued)`.
3. `applet_exit_wait` waits for the unlock: `appletOE: exit unlocked (the answer to message 4)`.
4. `save_commit_wait` (`runtime/sdk/fs/save_store.c`) waits for a save commit under way to end.
5. The run ends (exit code 0, `the window was closed`).

Steps 3 and 4 have 3 s together. The log says which way it went:

| Line | When |
|---|---|
| `close: the game answered the close request (UnlockExit) after N ms` | the unlock came |
| `close: the game did not answer the close request within 3 s: the run ends anyway` | it did not (a stuck game, a scene that does not read its messages) |
| `close: the game was not asked (its exit not locked, or no message could be queued)` | closed before the game locked it (its first 1.4 s, before the window appears: not met from the window), or its message queue full or not open (the line before says which) |
| `close: no save commit under way` / `a save commit under way ended after N ms` | the commit's wait |
| `close: a save commit is still under way after N ms: the run ends anyway ...` | the 3 s ran out during one; the save keeps its last whole commit (`saves.md`) |

A second close (the button pressed again during the wait) does nothing more. `--seconds`, `--frames`, the watchdog and
a fatal error end the run without asking (`build.md#the-watchdog`).

## How to test it

Self-tests (`runtime/tests/test_app.c`, no window, no game):

- `window-cursor-rule`: `desktop_cursor_rule` at 2 s and 2.5 s still, a controller used after and before the mouse
  moved, the option off, the window behind, the menu open;
- `window-awake-rule`: `desktop_awake_rule` with the option, the focus and the minimized window;
- `window-appliers`: the menu's change of each row, and Restore, reach the copies the thread reads; `settings-next-start`
  finds them changed at the next start;
- `window-manifest`: on Windows, the self-test executable itself runs per-monitor DPI aware (v2) with code page 65001
  (`plat_manifest_in_effect`); elsewhere there is nothing to check;
- closing (`runtime/tests/test_services.c`, `services-application`): the close request with the exit not locked asks
  nothing; locked, the wait gives up after its time (50 ms); the request queues message 4, which `ReceiveMessage`
  gives; an `UnlockExit` from another thread 100 ms later ends the wait then, not at its 3 s;
- `saves-commit-wait` (`runtime/tests/test_saves.c`): the same for a save commit under way.

In the game: `../../tested/settings.md#the-window-on-the-desktop` (the run with the focus taken is short and said
beforehand: it takes the keyboard from whoever uses the PC) and `../../tested/settings.md#closing-the-window`.

## Known problems

- The pointer hidden by a controller was not seen on screen (the run that pressed one had no mouse connected, so no
  pointer to hide); hidden after 2.5 s at rest and shown again at a movement were
  (`../../tested/settings.md#the-window-on-the-desktop`).
- Windows' foreground lock can refuse the focus at the start (above): the taskbar button flashes and a controller
  waits for a click. Not seen in the runs (started from a terminal in front).
- Linux: the display is not kept awake (above); the X11 parts (the focus hint, the blank pointer) were only checked by
  the compiler (clang in WSL's Ubuntu 24.04, `-fsyntax-only -Wall -Wextra`, no warning), not run.
- Closing: the game answers message 4 on its own message thread (thread 0x74) in under a millisecond; a save commit
  under way at the close was not met in a run, only in the self-test.

## Files

`runtime/app/desktop.c`, `desktop.h` (the rules, their thread, the two rows' appliers and the `keep-awake` capability);
`runtime/platform/platform.h` (`plat_window_focus_on_open`, `plat_window_state`, `plat_cursor_hide`,
`plat_display_awake`, `plat_manifest_in_effect`), `win32/plat_win32_window.c`, `linux/plat_linux_window.c`;
`runtime/input/npad.c` (`npad_idle_ns`, behind `input_idle_ns`); `tools/brand/mtf-recomp.manifest`, `make_icon.py`;
`tools/build/build.py` (`brand`, `icon_resource`); `runtime/tests/test_app.c`. Closing: `runtime/app/main.c`
(`on_window_closed`, `close_wait`), `runtime/sdk/services/applet.c` (`applet_exit_request`, `applet_exit_wait`),
`runtime/sdk/fs/save_store.c` (`save_commit_wait`).
