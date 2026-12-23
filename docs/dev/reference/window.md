# The window on the desktop

The game's window as a player's window (plano-10, PC adaptations D1, D3, D4, D5): it opens in front so a controller
works at once, the mouse pointer gets out of the way, the display does not go to sleep in the middle of a match, and
the executable tells Windows it draws at the monitor's own scale. The window itself (its size, the picture's blit, full
screen) is `vk-present.md#the-window`; closing it asks the game to close first (`#closing`); the controllers are
`input.md`.

| Option | Default | Menu | What it does |
|---|---|---|---|
| `window-focus` | `1` | none (command line, `MTF_WINDOW_FOCUS`) | the window opens in front with the keyboard focus; `0` behind what has the focus (automated runs) |
| `cursor-hide` | `1` | Display, While you play, "Hide mouse pointer" | the pointer hides over the picture when a controller is used or the mouse rests 2.5 s |
| `keep-awake` | `1` | Display, While you play, "Keep screen awake" (Windows only) | the display does not dim or sleep while the window is in front |
| `display` | `auto` | Display, Window, "Monitor" (with more than one) | the monitor the window opens on (`#the-monitor`) |
| `fullscreen-mode` | `borderless` | Display, Window, "Full-screen mode" (in full screen, Windows) | the desktop's mode, or one of the monitor's (`#the-full-screen-mode`) |
| `window-size` | `auto` | Display, Window, "Window size" (not in full screen, not under gamescope) | the window's drawable area: the picture's size made smaller to fit the screen, or a size in pixels (`#the-size`) |

`cursor-hide` and `keep-awake` apply at once (their appliers, `runtime/app/desktop.c`); `window-size` too (its applier,
`runtime/gfx/vk/vk_present.c`, on the present thread); `window-focus` is read when the window opens. How each effect was proven: `../../tested/settings.md#the-window-on-the-desktop`.

## Window thread

On Windows the presenter starts a thread named `window` and waits for its creation result. That thread owns
the HWND, dispatches input and close events and sleeps on a stop event and the message queue. The presenter
reads the close flag. It still owns the Vulkan surface and swapchain. Explicit size and full-screen requests
use synchronous window messages carrying scalar values. Cursor requests are coalesced and posted. During
shutdown the caller cancels a modal drag, signals the event and joins the owner before freeing its state.
X11 continues to dispatch on the presenter.

Moving and changing displays invalidate the monitor check. A move within a monitor can reuse its display
information. A periodic check after five seconds covers missed notifications. The window owner isolates
message dispatch from the frame loop. A driver call can still delay presentation, as seen in the
[Windows comparison](../../research/window-and-input.md).

`window-owner` posts key, focus and close messages to two successive test windows on Windows. It checks
delivery without pumping on the caller, key release and that a requested resize does not count as a drag.

## The size

(plano-23 stage 2.) `window-size` is `auto` or `WxH`, from 640x360 to 7680x4320, in physical pixels (the process is
per-monitor DPI aware, `#the-manifest`). The menu offers Automatic, 1280 x 720, 1600 x 900, 1920 x 1080,
2560 x 1440 and 3840 x 2160; the list `window-size-now` adds the size the window has when it is none of those (a
drag's, "1700 x 956"). `vk_window_size.c` checks a value (the menu's, the launcher's, the file's: anything else is
refused with the range) and works out the drawable area (`vk_window_size_want`, pure):

- Automatic: the picture's size (the game's 2560 x 1440, or Resolution's), made smaller keeping its shape where the
  work area is smaller: 2405 x 1353 on a 2560 x 1440 monitor with the taskbar (plano-10 D3). As before this setting.
- A size: that size, made smaller keeping its shape where the work area of the window's monitor is smaller (3840 x
  2160 on that monitor gives 2405 x 1353 too). It does not change how sharp the game is drawn: that is Resolution.

The window opens at that area, centred on the work area of the monitor it opens on (`plat_window_open`, then
`plat_window_resize`; `plat_window_work_area` is the work area less the frame at that monitor's scale,
`AdjustWindowRectExForDpi`: no longer the primary monitor's `SPI_GETWORKAREA` and the system's scale). A change from
the menu or the launcher reaches the present thread (the applier sets the request; `window_size`, before the next
picture) and the window takes the new size at once, centred on the monitor it is on; a window already that size is
left where it is. In full screen the row is hidden and a new value is the size the window gets back when it leaves
full screen. Maximised, a chosen size restores the window first (Windows).

A drag of the window's frame stays free (black bars around the picture). When the drag ends with another size
(Windows: `WM_EXITSIZEMOVE`; X11: no `ConfigureNotify` for half a second; not maximised, not full screen), the present
thread saves it as `window-size = "WxH"` through the menu's interface (`vk_present_window_dragged`, `cfg_menu_set`):
the next start opens at that size and the row shows it. A drag below 640 x 360 is not saved (logged).

Moved to a monitor of another scale (`WM_DPICHANGED`), a size the player chose or dragged keeps its pixels (only the
frame follows the scale); Automatic takes Windows' proposal, which keeps it as large to the eye.

The capability `desktop-window` (`desktop.c`, `plat_window_sizable`) is 0 under gamescope (the Steam Deck's Game Mode:
`GAMESCOPE_WAYLAND_DISPLAY` set, or `XDG_CURRENT_DESKTOP` naming it), which sizes every window itself: the row is
hidden there. The window's place is not remembered.

## The monitor

`display` is `auto` (the system's choice) or a monitor by the name its maker gave it, as the menu lists it; a number
counts the monitors from 1 (`--display 2`). The name is saved, not the number, because Windows numbers the monitors
again when one is plugged in; two of the same model get a number in the system's order. A name that is not there now is
taken as `auto`. The window opens on that monitor and a change in the menu moves it there, in full screen too. The row
shows with more than one monitor on (the capability `several-displays`).

`vk_display_choice.c` holds the values, the checks and the menu's lists. It looks at the monitors at most every two
seconds, because the menu asks each frame and one monitor's modes are hundreds of system calls. The platform side is
`plat_monitor_list`, `plat_monitor_modes`, `plat_window_open_on` and `plat_window_to_monitor`. On Linux the monitors are
RandR 1.5's (`libXrandr.so.2`, opened when used). The launcher offers what the game's last run found
(`settings.md#the-facts-file`).

## Monitors that come and go

A monitor can drop off the PC for a moment (its link lost, its power saving) and come back. The graphics driver can
hold `vkQueueSubmit2` and `vkQueuePresentKHR` meanwhile, so the game shows one frame of hundreds of milliseconds. On
Windows the window's thread registers for the monitors' device messages (`RegisterDeviceNotificationW`,
`GUID_DEVINTERFACE_MONITOR`) and keeps the last 64 events with the time each message was handled
(`runtime/platform/plat_display_events.h`): `WM_DEVICECHANGE` for a removal and an arrival, `WM_DISPLAYCHANGE` for
another display mode, which also comes when the player or exclusive full screen changes it. The present thread logs
them at its next pass:

- `desktop: monitor removed at 1000.500 ms`
- `desktop: monitor arrived at 3000.000 ms`
- `desktop: display change 2560x1440 at 3250.000 ms`

The time is the event's, on the clock of `shown_ms` in `<log>-vk-frames.tsv`; the line's own time in brackets is when
the present thread got to it, which can be later. Windows can deliver a message late too, so the driver's wait can
begin before the time of the removal. The last `desktop:` line of the run has the counts, of every monitor of the PC,
not only the game's. Linux reports none, and that line says so. `tools/gfx/frame_stats.py` marks the frames around a
removal (`vk-present.md#frame-statistics`).

## The full-screen mode

`fullscreen-mode` is `borderless` (the default: the desktop's mode, the window over it) or `WxH@Hz`, one of the
monitor's modes: exclusive full screen. The menu lists the 16:9 modes and the desktop's own size, from 720 lines up. The
rate nearest to the one asked is taken; a size the monitor does not list, or a mode it refuses, gives borderless and a
line in the log.

The mode is set with `CDS_FULLSCREEN` (`plat_win32_display.c`), which Windows undoes when the process ends, even killed.
While another program is in front the desktop has its own mode and the game is in the taskbar (`app_active`); it takes
the mode again when the player comes back. The mode change is what is exclusive here: whether the driver then shows the
pictures without the compositor is its own choice (`VK_EXT_full_screen_exclusive` is not used).

Windows only (the capability `display-modes`). An X11 mode change lasts after the program that made it, so a crash
would leave the desktop in it, and Wayland has none.

Checked on 2026-12-22 (Windows 11, RTX 5080, NVIDIA 621.47, one ASUS VG32VQ1B at 2560 x 1440, 165 Hz): 2560 x 1440 at
120 and 1920 x 1080 at 144 taken, the desktop's mode back when minimized, closed and killed, the game's again on
return. Not tested: two monitors, AMD, Intel, and the Linux monitor choice (it only compiles).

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
- `present-display-events` (`runtime/tests/test_present.c`): the monitors' events kept, counted and dropped in order,
  and their log lines (not the Windows messages themselves);
- `window-awake-rule`: `desktop_awake_rule` with the option, the focus and the minimized window;
- `display-choice`: the mode and monitor values, the nearest rate, the menu's modes and their order.
- `window-appliers`: the menu's change of each row, and Restore, reach the copies the thread reads; `settings-next-start`
  finds them changed at the next start; the `desktop-window` capability is the platform's answer, the `window-size`
  row shown with it and hidden in full screen;
- `present-window-size` (`runtime/tests/test_present.c`): the setting's values (auto, sizes in range, 14 bad texts) and
  the drawable area each asks for (Automatic the picture's size, 2405 x 1353 in the owner's work area; each listed size
  its own, 4K made 3733 x 2100 where 2100 lines fit; a 1280 x 720 laptop's area; a bad value Automatic's);
- `ui-appliers` (`runtime/tests/test_ui.c`): a size set through the menu reaches the present thread's request; a bad
  one refused with the range; a drag of 1700 x 956 saved and listed by the row, one of 320 x 200 not saved; in full
  screen the row hidden and a size kept for leaving it; Restore gives Automatic;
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
- Linux: the display is not kept awake (above); the X11 parts (the focus hint, the blank pointer, the window's size:
  `_NET_WORKAREA`, `_NET_FRAME_EXTENTS`, the settled `ConfigureNotify`) were only checked by the compiler (clang in
  WSL's Ubuntu 24.04), not run with a display. `_NET_WORKAREA` spans every monitor: with two, a size is centred on the
  whole desktop's work area, not on the window's monitor.
- The window size was not tried in a game run when this was written (no game run in plano-23 stage 2): the menu's
  change, a drag saved and its next start, a monitor of another scale, the full-screen case are proven by the
  self-tests' models only.
- Closing: the game answers message 4 on its own message thread (thread 0x74) in under a millisecond; a save commit
  under way at the close was not met in a run, only in the self-test.

## Files

`runtime/app/desktop.c`, `desktop.h` (the rules, their thread, the two rows' appliers, the `keep-awake` and
`desktop-window` capabilities); `runtime/platform/platform.h` (`plat_window_focus_on_open`, `plat_window_state`,
`plat_cursor_hide`, `plat_display_awake`, `plat_manifest_in_effect`, `plat_window_work_area`, `plat_window_resize`,
`plat_window_resized_by_hand`, `plat_window_sizable`, `plat_window_display_events`), `plat_display_events.h`,
`win32/plat_win32_window.c`, `linux/plat_linux_window.c`; the
monitors: `win32/plat_win32_display.c/.h`, `runtime/gfx/vk/vk_display_choice.c`; the
size: `runtime/gfx/vk/vk_window_size.c` (its values, check and list) and `vk_present.c` (its applier, `window_size`, the
drag's save);
`runtime/input/npad.c` (`npad_idle_ns`, behind `input_idle_ns`); `tools/brand/mtf-recomp.manifest`, `make_icon.py`;
`tools/build/build.py` (`brand`, `icon_resource`); `runtime/tests/test_app.c`. Closing: `runtime/app/main.c`
(`on_window_closed`, `close_wait`), `runtime/sdk/services/applet.c` (`applet_exit_request`, `applet_exit_wait`),
`runtime/sdk/fs/save_store.c` (`save_commit_wait`).
