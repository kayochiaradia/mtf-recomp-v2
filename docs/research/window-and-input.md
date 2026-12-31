# Window dispatch and controller sampling

Read on 2026-12-17. These are observations from the named revisions. No code was imported.

| Project and licence | What was checked |
|---|---|
| Local MarioTennisFeverRecomp, MIT, `cf470a7a753d3ee1b8ea165717ed3923d40baa3d` | `runtime/gfx/backend/gfx_window_win.c` separates the Windows message loop from rendering. |
| [Longshot](https://git.magicbean.dev/MagicBeanDev/Longshot), GPL-3.0, `8fd3b3beab772a38d0dd5c660281a3ad2a9e9951` | `host/nn_hid.c` checks foreground and key state, applies stick dead zones in pairs and allows background gamepads by policy. `host/pad_sdl.c` polls on a separate thread at 4 ms intervals and tracks device removal. |
| [mkw-recomp](https://github.com/adriadam10/mkw-recomp), MIT, `97364a250b653bbfb0e747d75cedef3d0c3b2346` | `runtime/input/input.c` separates SDL polling and bounds the wait for a fresh snapshot at 4 ms. `runtime/input/input_sdl.c` handles scancodes and focus. `runtime/gfx/nvn/host/gfx_window_sdl.c` ignores F11 repeat. |
| [totk-pc-recomp](https://github.com/valentderah/totk-pc-recomp), MIT, `1657c6b4409dbc9d5a3d56029886d6d8e216c72e` | `runtime/input_win.c` gates key state on focus. `runtime/input.c` tracks focus changes for mouse input and guards menu exit until release. `runtime/gfx_window_sdl.c` filters F11 repeat. |

At the MKW revision above, `input_pad_swap` and `pads_trade` in `runtime/input/input.c` change the
current order under a lock, stop both rumble channels and update sensor ownership. Our menu uses
a two-step selection for occupied or empty places. Here the npad layer owns the swap and
rechecks the selection after hot-plug. The local controller applet retains control of split pairs.

The disconnect paths in the same files clear device-specific state. Longshot releases vibration
and motion state. MKW resets pad layout and labels. TOTK also resets motion bias. Here we found
the menu could keep the previous device's direction and shortcut state after removal. The input
filter now receives a neutral sample when a slot goes away.

Here the window receives keys locally. With a pad open SDL polls every 2 ms and the 4 ms HID sampler
can read the latest pad state without waiting for device discovery. We retain observed button and
trigger presses until one sample and invalidate old readings across a focus change. The game remains
foreground-only with a window. The keyboard layout, player assignment and stick calibration are unchanged.
The test machine listed only the keyboard. Pad edge and reconnect tests use simulated readings.

## Windows comparison

2026-12-17, working tree on `05e3664`, Windows 11, i9-11900K, RTX 5080, NVIDIA 621.47.
Free Play, Academy clay, 2560 x 1440, SMAA High, FIFO, 164.55 Hz, automatic low latency.
Two pairs of sequential 126 s runs with the same scripted input, copied save, config and warm cache,
physical pad polling disabled. All had the Windows owner thread. The second pair reversed the order
after the focus and idle timer changes, before the menu disconnect fix. Timings come from the frame
tables. The entry interval starts 0.4 s before the viewport warning and ends 11.5 s after it.
Play covers the next 30 s.

| Queue | Entry p99 / max (ms) | Play FPS | Play p99 / max (ms) | Drops in whole run |
|---|---:|---:|---:|---:|
| Shared | 87.57 / 117.86 | 59.878 | 17.53 / 69.93 | 52 |
| Separate | 96.88 / 126.80 | 59.993 | 17.13 / 18.08 | 4 |
| Separate, repeat | 96.32 / 120.87 | 59.994 | 17.51 / 25.79 | 4 |
| Shared, repeat | 88.84 / 140.21 | 59.990 | 17.20 / 20.47 | 4 |

The advantage in the first play interval did not repeat. The first shared run included a replay
queue lock wait of 368.54 ms. All four built 4069 of 4071 listed pipelines ahead of use and skipped
two local entries with the [synthetic test shader keys](../dev/reference/vk-pipelines.md).
No draw waited on a prewarm worker. No pipelines were created during the measured entry or play
intervals. The entry spikes still need investigation.
The shared queue stays the default. Other hardware and refresh rates were not tested.

Before moving dispatch, temporary instrumentation in the same scene found one 410.629 ms
`PeekMessageW` call with no queued event returned. The window callback spent 0.002 ms handling
`WM_DEVICECHANGE`. A 364.71 ms replay submission overlapped this call. The durations cannot be added
and the message alone does not establish the cause. The owner thread removes that dispatch from
the presenter. It cannot guarantee a short presentation call.

## Controller checks

Same machine, date and base revision. With isolated settings, Vulkan validation, a window initially
1024 × 768, automatic focus disabled and the keyboard as player one, post key messages only to the
test window. Repeat F10, F11 and F1 before release, return to windowed mode and close the menu with
fresh presses, then request close. Each shortcut acted once per press in both queue modes. The menu
reported one open and one close. No Vulkan validation messages appeared.

With no gamepads listed, compare the CPU account at exit. The shared and separate queue runs had
5970 and 6027 idle SDL wake-ups before the change, 255 and 285 after it. The account covered 14.6 to
15.7 seconds from process start. Other checks ran concurrently, so use these counts only for the
idle timer. The worker stopped within 3 ms of the request in all four runs.

A temporary no-game test linked the same runtime objects against the project's SDL 3.4.22 DLL.
After an idle start, attach a virtual gamepad, hold a face button and left trigger, release both
between manual HID samples, then disconnect with a button held. Repeat three times. The first
connected sample arrived after 14.48, 35.38 and 36.61 ms respectively. The button and trigger
appeared for one sample, the left stick retained its current position and each reconnect was neutral.
All 53 checks passed. This exercises SDL discovery and polling. Physical transport, sensor calibration
and vibration still require hardware.

With the menu filter regression test linked against the previous runtime, 8 of 14 checks failed.
All passed after clearing a departing slot, including a split pair moving to a lower free slot.
In the game, open the menu with Plus and Minus, disconnect without releasing either, close with F1,
then reconnect holding the same shortcut. It opened again and B closed it. The log counted two
opens, two closes, no settings changes and zero validation messages.

On Ubuntu 24.04 under WSL, a temporary X11 test put events into the test client's own queue.
The server accepted detectable repeat. Both that path and the forced legacy release/press pair
path generated one F11 action per hold. A subsequent short tap gave one more action and appeared
in exactly one keyboard sample.

## Linux test follow-up

The same Longshot revision uses a process mapping walk in `host/code_warm.c` and checks page
residency separately. The MKW revision above uses the host page size for `mincore` in
`runtime/platform/linux_mem.c`. On WSL Ubuntu 24.04, `mem-account` exposed a discrepancy between
our single-range query and the full walk. A range now uses the same access rule as the full
walk and counts residency within accessible pages, including partially committed reservations.
