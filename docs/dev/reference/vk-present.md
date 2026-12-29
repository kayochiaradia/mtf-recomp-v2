# Vulkan presenting: the window, screenshots, frame statistics

## What it is

(Phase 5c.) How the Vulkan back end shows the game's frames: the presented texture taken in stream order, shown in
a window using its presentation policy, saved as PNG screenshots on request, and measured frame by frame
(`runtime/gfx/vk/vk_present.c`, `vk_gputime.c`, `tools/gfx/frame_stats.py`).

## How it works

### The frame

`nvnQueuePresentTexture` becomes a job of its own (`vk-backend.md#threads`). The replay thread records in it a copy
of the presented texture (its crop) into one of four frame images the back end owns: the game may draw into its
window texture again as soon as the next present replaced it, so the picture must be taken in stream order. Raw
bytes are copied (an sRGB texture's stored values are what the console's display scans out); formats other than
8-bit RGBA/BGRA are converted by a blit. With all four frame images waiting to be shown the replay thread waits for
one (counted at the end: "waited for a free frame image N times").

The replay thread reserves a frame image and attaches it to its job. A missing view or an empty crop
leaves the job without an image. After publishing the completed timeline value and releasing the job
lock, the completion thread timestamps the reserved image with that publication time and signals
the presenter. This replaces a wake at submission followed by a separate timeline wait. Only replay
waits for a free image, on its own condition variable. A release signals it only if it is waiting.
Shutdown drains both reserved and completed images before freeing them. Overlay repeats skip pending
images so a repeat cannot take a new picture's place in the queue.

On fixed or unknown displays, off and own pacing wait until the front end's
`display_ns` before screenshots and window presentation. During a timed driver session the presenter
acquires an image, waits for the measured host slot outside the queue lock, then records the transfer
and overlay for the selected picture.
[Wait ownership and phase](latency.md#which-wait-paces-a-frame).

`vk_present_transfer` compares aspect ratios before integer division, so a single uncovered column
still counts as a bar. A full-size destination rectangle needs neither a clear nor the barrier ordering
the clear before the transfer. A partial rectangle retains both. An unscaled transfer between identical
formats uses a raw image copy, including when centered between bars. Changing RGBA to BGRA still needs
a blit, with nearest filtering at native size and linear filtering when scaled. The picture and overlay
still use the same acquisition semaphore, final fence and presentation layout. The swapchain transfer
counts include repeats. `present-window-size` checks native size, conversion, scaling, bars and a 1×1 window.

What a picture needs, for `slot-phase = follow`'s target: for each paced frame (a display time other than 0) the time
from the game's present call (its job's enqueue, on the game's thread inside `nvnQueuePresentTexture`) to the moment
the completion thread published that job as done. The image carries that timestamp until release, even
when presentation runs behind. The last 64 costs are kept. Their 95th percentile, once
16 are known, is `GfxBackend.present_cost` (`vk_present_cost`), read by the front end at each present. In the frame
table it is `present_to_done_ms`. Measured in the main menu (2026-12-10, `fixed`, from the analyst's run V-1's
tables): p50 1.53, p90 4.57, p95 6.39 ms.

While the overlay shows something (the settings menu or the performance monitor) and the game's next frame is
overdue, half a period past when it was due (the last picture shown plus its interval's periods), the present thread
shows the last picture again with the newest list over it, then again every period while none comes (`reshow`), so
the menu stays live when the game is paused or slow. Before 2026-12-10 it did so whenever its 10 ms poll found no
new frame: with the performance monitor on, a picture went to the screen again between two frames of a game at its
pace (2,617 times in 9,599 frames in the owner's session of that day), one more present queued ahead of the next frame
under FIFO (`docs/dev/symptoms.md`). Measured with the owner's settings (performance monitor at Dev, full screen,
pt-BR; main menu, 80 s, the monitor off; 2026-12-10): 342 pictures shown again in 4,525 frames with the build before
the change, present thread CPU 0.80 ms a frame; after it 9 in 4,676 (`fixed`) and 8 in 4,628 (`follow`), 0.15 and
0.51 ms a frame.

### The window

`--vk-present-queue 1` (`MTF_VK_PRESENT_QUEUE`, default 0) requests a second queue in the graphics
family for window presentation when available. Device creation retries with one queue if refused.
The display blit still submits to queue 0. A binary semaphore per swapchain image orders the flip
on queue 1. Only the presenter uses queue 1. On the shared path the graphics lock also covers
`vkQueuePresentKHR`. The presenter takes that lock for device idle in both modes.
See the [timings and limits](../../research/window-and-input.md) before changing the default.

The presenter requests the window on the first frame (`plat_window_open`). On Windows a dedicated
[window thread](window.md#window-thread) owns it. It is titled "mtf-recomp (Vulkan)", at the size
`window-size` asks for (Automatic: the picture's size, made smaller to fit the screen; or a size the player chose,
changed at once from the menu and saved when the player drags the frame: `window.md#the-size`); it can be resized and
keeps the picture's aspect ratio (black bars, a linear blit when scaled). Never
exclusive full screen; it does not capture the mouse or grab the keyboard (the pad comes from `input.md`). It opens in
front with the focus unless `--window-focus 0`, hides the pointer over the picture and keeps the display awake while
in front: `window.md`. A swapchain out of date
is made again. Closing the window ends the run (logged "the window was closed"; `app/main.c` first asks the game to
close and waits for its answer and for a save commit under way, 3 s at most: `window.md#closing`; the back end hands the close to a thread of its own, `vk-close`, so that the end of the run writes the pipeline cache: `vk-backend.md#the-end-of-a-run`). `--window 0` draws off-screen (for screenshots and replays). The settings menu is drawn over the picture after
the blit (`ui.md#the-vulkan-overlay`): the swapchain's images are also colour attachments for it.

### Present mode

`present-mode` chooses how a picture handed to the swapchain reaches the monitor (`vk_present_mode.c`
`vk_present_mode_pick`, from the modes the surface offers, at each swapchain):

| Setting | Vulkan mode | Falls back to |
|---|---|---|
| `auto` (fixed or unknown display) | MAILBOX: the newest picture at each refresh, no tearing, no queue | FIFO_RELAXED (a picture that missed its refresh shown at once), else FIFO |
| `fifo` (default) | FIFO (V-Sync): each picture waits for the monitor's next refresh in a queue | (every surface has it) |
| `mailbox` | MAILBOX | as `auto` |
| `immediate` | IMMEDIATE: at once, may tear | as `auto` |

A mode the surface does not offer is said on the console and in the log (`vk present: present-mode immediate: this
surface does not offer IMMEDIATE (it offers FIFO, MAILBOX): MAILBOX instead`). Each swapchain's line names the mode,
the setting and why: `vk present: swapchain 2405x1353, 3 images, MAILBOX, BGRA8 (present-mode auto: auto: the newest
picture at each refresh, no tearing, no queue; the surface offers FIFO, FIFO_RELAXED, MAILBOX, IMMEDIATE)`.

On fixed or unknown displays all four present modes use the selected display clock (`#the-frame`): the game's own clock
paces the pictures, so mailbox and immediate show them no more often than FIFO, and mailbox renders nothing it throws
away (why the other projects default to mailbox, and why this one does not: `docs/research/present-modes.md`). A capture replay keeps its recorded deadlines. Only an explicit `immediate` request clears them. The setting is live: its applier
(`on_present_mode`) sets the present thread's copy and asks for the swapchain to be made again, which the present
thread does before the next picture (`vk-backend.md#settings-applied-at-once`). The old setting `vsync` is read as
`present-mode` (`1` as `fifo`, `0` as `mailbox`: what it gave), from the command line, the environment and
`settings.toml`, which the next save rewrites with the new name (`settings.md#old-names`). On a Steam Deck under
gamescope choose `fifo`: v2 does not detect the Deck (`docs/research/present-modes.md#the-steam-deck-under-gamescope`).
Measured: `#measured` and `docs/tested/settings.md`.

### Variable refresh

**Display → Sync → Display with VRR** declares whether the window's output is running with variable
refresh. The saved choice applies to the window even after a move. Automatic resolves again for the new output.
A manual choice tells the presenter how to schedule pictures. The driver and compositor control scanout.

| VRR setting | Detected | Effective | Automatic mode or unavailable explicit mode |
|---|---|---|---|
| Auto (default) | Unknown or fixed | Unknown or fixed, respectively | MAILBOX → FIFO_RELAXED → FIFO |
| Auto | Active | On | FIFO |
| Yes (`on`) | Any | On | FIFO |
| No (`off`) | Any | Off | MAILBOX → FIFO_RELAXED → FIFO |

An offered explicit FIFO, MAILBOX or IMMEDIATE always wins. A FIFO-only surface always uses FIFO.

| Picture | Fixed / unknown | VRR on |
|---|---|---|
| Live game, off / own pacing, FIFO | Console slot | Hand off when ready |
| Live game, off / own pacing, explicit MAILBOX or IMMEDIATE | Console slot | Console slot |
| Current, timed provider display slot | Provider grid, newest completed picture at its slot | Hand off when ready in the selected mode |
| Provider already paced the step at input | Hand off when ready | Hand off when ready |
| Stale session | Off / own pacing rule | Off / own pacing rule |
| Capture replay | Recorded deadline (zero for unpaced replay) | Same recorded deadline |

The game targets 60 distinct pictures/s and paces itself. The NVN texture-release schedule and present intervals
still pace a producer that runs ahead. Only the host copy handed to Vulkan uses the table above. Within the
panel's range, a variable scanout can follow the handoff. Below the floor, repetition depends on the output's
low-framerate compensation. Above the ceiling, the selected mode can queue, replace or tear. Frame generation
(`vk-framegen.md`) picks a factor whose rate fits the display, so there is no below-maximum frame limiter.

**Windows.** The presenter uses `MonitorFromWindow` and the GDI source name to match the active display
path. It reads the target signal's rational vertical frequency, then the path refresh if the signal is missing.
If the path cannot be identified uniquely, `EnumDisplaySettingsW` supplies the integer desktop mode when available.
A move to another monitor or `WM_DISPLAYCHANGE` refreshes the cached answer. A five-second recheck catches
refresh-only changes without a window event. These are configured rates. The DXGI tearing feature describes system
presentation support, the Output6 descriptor identifies the output and its colour characteristics, and CCD's boost
flag describes desktop dynamic refresh. None of these queries confirms active G-SYNC/FreeSync for this window or
its active range. Automatic therefore resolves to **unknown**. [Variable refresh rate displays](https://learn.microsoft.com/en-us/windows/win32/direct3ddxgi/variable-refresh-rate-displays),
[DXGI_OUTPUT_DESC1](https://learn.microsoft.com/en-us/windows/win32/api/dxgi1_6/ns-dxgi1_6-dxgi_output_desc1),
[QueryDisplayConfig](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-querydisplayconfig),
[DISPLAYCONFIG_PATH_INFO](https://learn.microsoft.com/en-us/windows/win32/api/wingdi/ns-wingdi-displayconfig_path_info),
[DISPLAYCONFIG_PATH_TARGET_INFO](https://learn.microsoft.com/en-us/windows/win32/api/wingdi/ns-wingdi-displayconfig_path_target_info).

**Linux.** The Xlib window can run on X11, XWayland or inside gamescope. This backend has no per-output query
for the physical connector, rate, range or active VRR. All four remain unknown. Sway controls adaptive sync per output.
Gamescope distinguishes output capability and compositor policy, and nested sessions also depend on their host.
[Sway output manual](https://github.com/swaywm/sway/blob/master/sway/sway-output.5.scd),
[gamescope control protocol](https://github.com/ValveSoftware/gamescope/blob/master/protocol/gamescope-control.xml).

What `on` changes with the default settings (`present-mode fifo`, `low-latency off`): the present mode stays FIFO,
and the one difference is that the console slot wait (`wait_console`) is skipped, so a finished picture goes to
FIFO at once. Nothing else differs. With an explicit `mailbox` or `immediate` and low latency off, `on` changes
nothing. With `low-latency auto` with a timed Reflex picture the provider grid is skipped in every mode. Skipping the slot wait passes the
GPU completion jitter of each picture on to the display, which a variable display shows as it arrives; the slot wait
evened that out on a fixed grid. Whether that is better on a real panel is the open measurement in
[tested settings](../../tested/settings.md#variable-refresh).

| `present-mode` | `low-latency` | `vrr` off or unknown | `vrr` on |
|---|---|---|---|
| `fifo` (default) | off / own pacing | FIFO, console slot wait | FIFO, no slot wait |
| `fifo` | auto (timed Reflex picture) | FIFO, provider grid | FIFO, no grid |
| `auto` | off | MAILBOX, FIFO_RELAXED or FIFO; console slot wait | FIFO, no slot wait |
| `auto` | auto (timed Reflex picture) | as above, provider grid | FIFO, no grid |
| `mailbox` / `immediate` | off | that mode, console slot wait | that mode, console slot wait (no change) |
| `mailbox` / `immediate` | auto (timed Reflex picture) | that mode, provider grid | that mode, no grid |

What the player needs, as far as the sources say: the display's variable refresh switched on in the driver and the
monitor, and the game shown by the compositor without composing it (a full screen window; this tree's full screen is
borderless, `window.md`). The Microsoft page on variable refresh displays speaks of flip-model swap chains only; it
says nothing about Vulkan, borderless windows or the compositor's refresh, and whether this window then runs at the
display's variable rate has not been measured here.

The row is live. The presenter re-enumerates the surface modes and rebuilds only the swapchain, clearing the old
provider grid before scheduling the next picture. The Dev performance footer and the log show the output, mode Hz,
declaration → effective VRR, range and chosen Vulkan mode. A question mark marks a missing value.
The log writes the status on first use and when it changes. The hardware acceptance pass is in
[tested settings](../../tested/settings.md#variable-refresh).

### Frame pacing

On a fixed or unknown display with low latency off, two waits put a picture on the console's 60 Hz grid: the game's `AcquireTexture` waits until the texture it is given
is off screen (its replacement's slot), and the present thread waits for each picture's slot (`#the-frame`). Where the
slots sit is `slot-phase` (`frame-pipeline.md#pacing`): `fixed`, the console's clock, where a present late by less than
a period takes the next slot; or `follow`, where the slots move toward a target after the game's present, 0.25 ms a
frame at most, and a late present is shown a target after it. Both waits sleep with `plat_sleep_until`, which `precise-wait` (default 1) makes a high-resolution timer kept per
thread plus a short spin instead of a timer made for each wait (`kernel.md#sleeping-until-a-deadline`); `precise-wait =
0` is the console build's old waits. How even
the pictures come out is measured on the serve route: `tools/gfx/hw_measure.py --route serve` (a match's serves, the
steady match from 99 to 133 s) and `tools/gfx/pacing.py` on the run folders, which prints per run and as medians the
host present interval (mean, p50, p99, max, over 17 and 33.4 ms), the slot steps (one period, two: a picture held two
periods, other), the wait from a frame done to shown (p50, p99), the game's present before its slot, and the log's late
counts and swapchain line:

```
uv run python tools/gfx/hw_measure.py --route serve --label fifo --exe build/bin/avx2/mtf-recomp.exe --opt "--present-mode=fifo"
uv run python tools/gfx/pacing.py --group fifo=build/hw/fifo-serve/run1,build/hw/fifo-serve/run2 --group auto=...
```

### A display that keeps the images

A present waits for an image of the swapchain, the replay for the present and the game for the replay, so a display that
is slow to give images back would slow the game. An acquire waits 100 ms at most (`vk_acquire_wait`). Past that the
display is "late": pictures with no image are left out, without waiting, until it gives two images within 100 ms of each
other. No image at all for three seconds makes the swapchain again, once until an image comes. The log says when it
starts and ends (the first eight times). The rule is mkw-recomp's (MIT, 417543e1), where a laptop's display gave one
image every 500 ms and the game ran at 0.08 of its speed. Before 2026-12-29 each acquire waited up to one second here.
Not seen on a real display here: the rule is tested on a made-up clock (`present-acquire`).

### A swapchain refused

The driver can refuse the window's calls for a moment (a display mode change, another program's exclusive screen, a
window back from minimized on an AMD driver). `swapchain_refused` answers for all of them: the surface's capabilities,
formats and present modes, the swapchain and its images, the acquire and the present. It logs the first refusal, drops
the swapchain and lets the next picture try again. A lost surface (`VK_ERROR_SURFACE_LOST_KHR`) is made again at once,
and any surface once after a second of refusals. After five seconds without a picture shown, or with the device lost, the
run ends with the error (`vk_refused`, `vk_wsi_rule.c`). The surface's formats are read whole (`surface_format`): a list
longer than the buffer answers `VK_INCOMPLETE`, which used to end the game. Tested 2026-12-22 with five refused
swapchains put in by hand: the window opened at the sixth try, 0.43 s after the first. The rule has its self-test
(`present-refused`); a surface really lost has not been seen here.

### Full screen

The `fullscreen` setting, and F11 (which changes the setting through the menu: the same applier), makes the window
borderless over the whole monitor it is on, and back to the window it was (`plat_window_fullscreen`). The desktop's
resolution and refresh rate stay, unless `fullscreen-mode` names a mode (`window.md#the-full-screen-mode`). The present thread changes the window's mode
(`window_mode`, before the next picture: it owns the window) and logs "the window is full screen (borderless, on its
monitor)", "(exclusive, 2560x1440 at 120 Hz)" or "a window again"; the swapchain is then made again at the new size. `--fullscreen 1` starts so.

### Screenshots

`--shots "120,300"`, `"100-200"` or `"100-600/100"`: those frame numbers are read back after their job and written
as `<shot-dir>/<run>-fNNNNN.png` (RGB, alpha dropped: the display shows colour only). The frame number is the front
end's present count, the same as the frame tables' and `--vk-trace`'s. The pictures frame generation made before a
frame are saved beside it as `-fNNNNN-g<k>.png` (`vk-framegen.md`).

### Frame statistics

On 2026-12-17, three sequential 126 s Windows runs took the same scripted route to Academy clay
on an i9-11900K and RTX 5080, driver 621.47. Local tree based on `05d5282`, native 2560×1440,
SMAA High, FIFO, 164.55 Hz, Reflex auto, mutex polling 50 µs, handover polling off. Each used
a fresh copy of the same cache, settings and save. The match window was 30 s starting 11.5 s after
the court viewport warning. Wake counts cover the run and use the CPU account's two queue sites.

| Cumulative changes | Replay wakes without work | Completion wakes without work | Match FPS | Longest match interval (ms) |
|---|---:|---:|---:|---:|
| Display timings only | 20,415 | 20,665 | 59.988 | 19.07 |
| Transfer selection | 19,820 | 19,821 | 59.986 | 19.21 |
| Separate [queue signals](vk-backend.md#threads) | 0 | 0 | 59.976 | 21.51 |

The last two runs submitted 29,786 and 29,776 jobs. Their combined replay and completion wake counts
fell from 65,506 to 25,960. The final run issued 7,508 blits with two clears for bars. The two formats
differed, so raw copies were not exercised on this display. A separate 1024×768 validation run retained
all 448 clears. The results establish fewer wake-ups and clears, with no demonstrated FPS improvement.
The earlier 524 ms delay did not recur. A separate 885 ms gap in the first run, before the court, had
855 ms of accumulated recording and 826 ms of overlapping guest waits. Its final display attempt took
under 1 ms. This does not identify the cause of the earlier delay.

The [handover polling comparison](threads.md) also illustrates why the two timestamps matter.
With low latency off and handover polling on, frame 196 in the opening video had an 883.210 ms
display interval and 0.802 ms of GPU work. The presenter observed completion 881.636 ms after
recording. From guest enqueue to publication took just 12.586 ms. Since enqueue precedes recording,
at least 869.049 ms elapsed **after** publication, allowing for rounding. The old trace cannot
tell what kept the presenter from observing it sooner.

With direct notification the presenter no longer waits on the timeline or looks up a timestamp
under the submission lock. Two 126 s Academy clay Free Play runs on 2026-12-17 used the same
settings as above on Windows 11 (i9-11900K, RTX 5080, 621.47, local changes over `05d5282`).
Percentiles exclude the first picture. Times are in ms.

| Low latency / handover polling | Pictures | Recording to publication p50 / p99 | Publication to observation p50 / p99 | Match FPS | Longest match interval |
|---|---:|---:|---:|---:|---:|
| Auto / off | 7,469 | 1.110 / 7.077 | 0.011 / 1.942 | 60.00 | 27.27 |
| Off / on | 7,492 | 1.090 / 6.756 | 0.011 / 13.229 | 59.99 | 20.34 |

Neither run reproduced the 883 ms interval. This pair cannot establish a fix for an intermittent
delay or an FPS gain. A separate run with validation produced 5,680 ordered rows. The two intervals
added up to the old field within 0.002 ms in all three traces.

A later validation run on the same machine, with [direct pool reads](vk-memory.md#mirrors),
low latency off and the project checks running concurrently, caught another long interval during
the video. Frame 1197 took 764.23 ms to appear. GPU work took 0.75 ms and the presenter observed
the picture 761.77 ms after publication. The overlapping `window messages` interval was 763.05 ms,
followed by 0.17 ms for display and swapchain checks. These durations overlap and must not be added.
At that revision the former covered the Win32 event pump and cursor update, including time descheduled.
This locates the delay in that run only. It cannot identify the message or explain the earlier pause.

The [later ahead comparison](vk-memory.md#mirror-ahead) also saw long window pump intervals
without validation or concurrent builds. With ahead on, frame 280 in the opening video had an
890.26 ms display interval overlapping 876.71 ms in the pump. During play, frame 5782 had a
414.07 ms interval overlapping 413.24 ms in the pump and 334.74 ms in a Vulkan queue submission
on the replay thread. GPU timestamps accounted for 5.62 ms of work on that frame. Neither
observation distinguishes a blocked window call from a thread that was not scheduled.

The 883, 764 and 414 ms cases may share one cause: later, on the same PC, the monitor was found to drop off for about
2 s several times an hour while the driver held the submission and presentation calls, with frames of 360 to 510 ms.
This is not proven for the older runs, whose logs do not name monitor events. Newer logs do
([Monitors that come and go](window.md#monitors-that-come-and-go)).

- The end-of-run lines: frames shown, screenshots, dropped, present thread CPU; frame times over the run (mean,
  p50/p90/p99/max, frames over 17 ms); GPU work a frame (`vk gputime`: two timestamps around each job's command
  buffer, summed per frame).
- `<log>-vk-frames.tsv`, one line per frame shown: frame, display time, queued-to-done and done-to-shown times, the
  time shown, the frame's GPU work, and what the back end did since the previous line: pipelines made and their
  time, MiB of texture uploads, recording time, the game's waits for the GPU, pipelines made ahead (`prewarm`) and
  the replay thread's waits for them (`prewarm_wait_ms`, also in `pipeline_ms`, see `vk-pipelines.md#made-ahead`).
  The game's present call to completion publication is `present_to_done_ms` (see `#the-frame`).
  For compatibility, `queued_to_done_ms` ends when the presenter observes the completed image.
  Its two parts are `queued_to_ready_ms` (from recording the picture to completion publication)
  and `ready_to_observed_ms` (from publication until the presenter observes it). The latter includes
  time spent presenting older frames. For older tables the guest enqueue precedes recording, so
  subtracting `present_to_done_ms` from `queued_to_done_ms` gives a lower bound on that second part.
  The report allows 0.001 ms for independent rounding. Recording and game waits can overlap.
  Long replay submissions log the queue lock and driver call separately. Long completions log the
  timeline wait and subsequent completion work. The presenter also reports long window checks and
  overlay repeats. Each diagnostic uses one game tick as its threshold.
  The display attempt adds six host durations in milliseconds. `acquire_ms` measures image acquisition,
  `slot_wait_ms` the provider wait including any picture replacement, and `compose_ms` the transfer,
  overlay and submission. If composition exceeds one game tick the log splits it into transfer recording,
  overlay and command buffer finish, submission lock wait and queue submit. `present_lock_ms` measures
  the separate queue lock wait before presentation, `wsi_ms` the presentation call with provider markers,
  and `fence_ms` the final wait before reusing the frame image. These appear in `frame_stats.py --hitches`.
  They exclude window creation and earlier console pacing. They can start before a replacement picture's
  completion was observed. They do not measure physical scanout. Offscreen frames have zeros.
  Six additional columns describe the timed provider decision.
  `provider_slot_ns` is the chosen absolute host deadline, `slot_phase_ns` is that deadline modulo the frame's
  period (16,666,667; 1/N s in a match at N steps a second), `slot_slack_ns` is signed time from blit submission readiness to the nominal slot, and `slot_misses` counts
  missed pictures since the grid reset. A materially late WSI call records its negative slack instead. All four
  are zero without a provider decision. `slot_replaced` is the number of older pictures this row's picture took the
  slot from (a newer picture was done at the slot); `slot_expired` the pictures that had no slot inside their bound
  since the previous row (they have no row of their own; `--frame-link` has a `slot-replaced` or `slot-expired` row
  for each). Both are zero with the mode off and in a steady stream. `display_ns` remains in the console clock domain. Match the row's
  `frame` to a successful `flip.window_frame` in the frame-link trace to measure actual WSI intervals.
- `tools/gfx/frame_stats.py` reads newline-terminated records from both tables. During a live run
  the last line can end mid-field. The next invocation includes that row once the writer finishes it.
- `tools/gfx/frame_stats.py <log> --scene name:first-last ... --hitches N` prints per scene: fps, frame-time
  p50/p90/p99/max, frames over 17/20/33 ms, GPU work mean and p99, the presenting (guest) thread's CPU time from
  `<log>-frames.tsv`, and the longest gaps with those columns. For runs with kernel counters each hitch also shows
  mutex sleeps, total and maximum hand-over time, kernel-lock contention, and spin hand-overs, timeouts and elapsed polling time for the matching guest frame.
  See [Wait counters](threads.md#wait-counters).
  When the log names a monitor removal, the frames from 0.5 s before it to 1 s after the last display change that
  follows it are marked `display reconnect`, and the longest frame time is also given with and without them. Events
  up to 10 s apart belong to one removal; an arrival later than that has its own 1.5 s. The mark says that the two
  coincide, not that the monitor caused the frame.

### Spatial anti-aliasing

The optional SMAA 1x pass reads the composed crop in its eight-bit display encoding. It runs colour edge detection,
area/search lookup and neighbourhood blending at the picture resolution before the final window stretch.
Screenshots include the filter. The settings overlay is drawn afterwards. Selecting a preset switches off the game's FXAA scene filter. Enabling FXAA switches off SMAA. Low, Medium and High use the original SMAA spatial presets.
The three temporary RGBA8 images take 12 bytes per pixel and are shared in replay queue order. Disabling SMAA or
changing picture size releases them after their last GPU job. Off is the default.

With `smaa-scene`, the same three passes run on the [recognised scene](vk-backend.md#optional-scene-quality)
at its own resolution. The present step skips the full-picture pass even on frames without a match, so
videos and HUD-only frames stay unfiltered. The performance monitor reports the active preset only after
a successful pass. A live change between the scene draw and present cannot smooth that picture twice.

## What the console does

The display scans out the presented texture at the next 60 Hz vertical blank after its work is done; the game's
`nvnWindow` paces it (present interval 1 here).

## What we do the same and where we differ

- Same: the picture is the game's own texture at its own size (2560x1440 here), raw bytes, shown at the console's
  display times. No upscaler, no resolution override, no HDR, no tone mapping; frame generation is off by default.
- The window scales the picture to its own size (linear) when the two differ; screenshots are the picture itself.
- The waits for the display slots wake on the deadline (`precise-wait`, default on, within microseconds) where the
  old waits woke 0.05 to 1 ms late; `--precise-wait 0` is the old way. Measured: `#measured`.
- Where the 60 Hz slots sit (`slot-phase`): `fixed`, the default, keeps the first present's phase as the console's
  clock does; `follow` moves them toward the game's present. `follow` is not judged yet
  (`frame-pipeline.md#measured-slot-phase`).
- The console's display is FIFO on a 60 Hz TV, and so is the default here (`#present-mode`). For fixed displays,
  `auto` (mailbox where the
  driver offers it) is the choice for a monitor whose refresh is not the console's, where a picture waiting in a queue
  adds latency; the game paces itself at 60 Hz in every mode (its window's slots), so the frame rate does not rise. In
  the same-day pass of 2026-12-10 `auto` did not have fewer pictures over 17 ms than FIFO in every run (below), so it
  is not the default.

### Measured

#### Present mode and precise waits (2026-12-09 and 2026-12-10)

Machine: i9-11900K, 64 GB, RTX 5080 (discrete), NVIDIA 621.47, Windows 11 Pro 10.0.26200; the monitor 2560x1440 at
164.55 Hz with adaptive sync (VRR), the game windowed (2405x1353) without the focus; scene: the `serve` route
(`docs/dev/game/routes/tournament-serve-vk.txt`, `tools/gfx/hw_measure.py --route serve`), the steady match from 99 to
133 s of each run, `tools/gfx/pacing.py`; tree 401400c (the executable `build/bin/ab`; the sides marked "base" are fa794bb,
the tree before the branch). 3 runs a side, the sides alternating, on 2026-12-09 (rows base, mbx0, prec 1-2, def 1-3) and
2026-12-10 (prec 4, def 4-6). Every number is for this monitor only. The decisions were taken within one day's runs.

| Side | Options | Runs | Present interval p99 ms (runs) | Presents over 17 ms in 34 s (runs) | Wait before present p50 ms |
|---|---|---|---|---|---|
| base | fa794bb: FIFO, the old waits | 3 | 24.40 / 18.33 / 17.34 | 699 / 259 / 211 | 13.78 / 4.25 / 4.88 |
| mbx0 | `--present-mode=mailbox --precise-wait=0` | 3 | 17.88 / 19.54 / 17.69 | 260 / 214 / 196 | 2.92 / 3.13 / 8.39 |
| prec | `--precise-wait=1` (auto = mailbox here) | 3 | 18.46 / 17.37 / 21.65 | 48 / 34 / 142 | 3.69 / 5.40 / 16.63 |

Every prec run has fewer pictures over 17 ms (34 to 142) than every mbx0 run (196 to 260) and every base run (211 to
699): the gain is the precise waits with mailbox. Present mode alone (mbx0 against base) is inside the run-to-run
spread. precise-wait's gain was measured with mailbox (`auto`), on 2026-12-09 (prec 48 and 34 against mbx0 260, 214 and
196 pictures over 17 ms); it was not shown with FIFO.

The same-day pass of 2026-12-10 (same machine, scene, window and tree; sides interleaved) decided the default:

| Side | Options | Pictures over 17 ms (runs) |
|---|---|---|
| fifo0 | `--present-mode=fifo --precise-wait=0` | 591 / 628 (a third run ended at about 66 s with exit 78) |
| precf | `--present-mode=fifo --precise-wait=1` | 612 / 544 / 503 |
| prec | `--present-mode=auto --precise-wait=1` (mailbox) | 133 / 210 / 748 |

The rule written before the pass: `auto` is the default only if every prec run has fewer pictures over 17 ms than every
precf run. One prec run (748) is above every precf run, so the default is `fifo`. The same rule for precise-wait under
FIFO (every precf run below every fifo0 run) failed (precf 612 against fifo0 591), so precise-wait stays on for its
mailbox gain and is not shown to help with FIFO.

`late-frame=now` against the console's rule, runs of 12-09 and 12-10 with the same executable (`def`: defaults, which
then were `now`; the other rows `slot`): in every comparison `now` showed frames off the 60 Hz grid far more often than
`slot` (slot steps "other" 19, 35, 14, 1250, 1293, 1279 of about 2,000 against 2 to 9 for prec), and under load (12
busy processes from 90 s: `defh` against `prech`) its present interval p99 was 21.93 against 20.66 ms and its pictures
over 17 ms 722 against 53 (medians). So it was removed.

`low-latency=on` (`ll`, 3 runs on 12-10): the log measured the budget it would wait for, the 90th percentile of
acquire-to-GPU-done plus 4 ms, at 31.7 ms, over one 16.7 ms period, so the acquire could not be delayed usefully; its
wait before present p50 (0.38, 0.38, 0.48 ms) was not below the defaults' lowest (0.38). So it was removed.

Runs: one run (prec-3, 12-09) ended at 72.7 s with a host fault in the back end's execution thread (exit 78); the tree
lacks the fix of the pipelines branch for a race on view ids that is the suspected cause (not confirmed).

#### 2026-12-07 (before the branch)

2026-12-07, i9-11900K, 64 GB, RTX 5080 (discrete), NVIDIA 621.47, Vulkan 1.4.357, Windows 11 Pro 10.0.26200; the
tree of that date (no git); the route to the main menu (`docs/dev/game/boot.md#routes`, 85 s, windowed); scenes by
frame range: movie 100-1200, title 1220-1740, practice court 2260-2960 (after its load), main menu 4150-5000.

| Scene | V-Sync | fps | p50 / p99 / max ms | frames over 20 / 33 ms | GPU work mean / p99 ms | presenting thread CPU ms |
|---|---|---|---|---|---|---|
| movie | on (M4) | 60.0 | 16.67 / 17.32 / 17.81 | 0 / 0 | 0.46 / 0.50 | 1.22 |
| title | on | 60.0 | 16.67 / 18.33 / 18.39 | 0 / 0 | 1.68 / 1.93 | 0.99 |
| court | on | 59.9 | 16.67 / 17.34 / 30.98 | 1 / 0 | 1.97 / 3.21 | 3.30 |
| menu | on | 59.9 | 16.67 / 17.41 / 32.36 | 1 / 0 | 0.72 / 0.92 | 2.65 |
| movie | off (M5) | 60.0 | / 18.74 / 19.93 | 0 / 0 | as M4 | |
| court | off | 59.9 | / 19.79 / 30.96 | 5 / 0 | as M4 | |
| menu | off | 60.0 | / 19.83 / 32.24 | | as M4 | |

The back end's present thread: 0.50 ms of CPU a frame (M4, M5). Frames between 17 and 18 ms are the display slot's
jitter. The two frames over 20 ms with V-Sync: court frame 2704 (31.0 ms; 24.3 ms of recording: the replay thread's
CPU, a scene change), menu frame 4246 (32.4 ms; GPU 0.87 ms, recording 3.8 ms, no pipelines: the game's own timing).
The court's load is one gap of 1.6-1.7 s (texture uploads, about 1.16 s of it ASTC decoding on the CPU; 557 MiB
uploaded).

## Options

| Option | What it does |
|---|---|
| `--window 0\|1` | a window (default) or off-screen |
| `--vrr auto\|on\|off` | active variable refresh for the window, live, default `auto` ([decision table](#variable-refresh)) |
| `--present-mode auto\|fifo\|mailbox\|immediate` | how a picture reaches the monitor (`#present-mode`; default `fifo`; `auto` prefers FIFO with VRR and mailbox otherwise); live from the menu. `--vsync 0\|1` is its old name |
| `--slot-phase follow\|fixed` | where the 60 Hz display slots sit: a target after the game's present, or the console's clock (`frame-pipeline.md#pacing`); live from the menu |
| `--precise-wait 0\|1` | the frame-pacing waits on one high-resolution timer per thread plus a short spin (default 1), or the old waits (0) (`#frame-pacing`) |
| `--fullscreen 0\|1` | borderless over the window's monitor; F11 and the menu change it while the game runs |
| `--window-size auto\|WxH` | the window's drawable area (`window.md#the-size`); live from the menu, saved by a drag |
| `--shots`, `--shot-dir` | frames saved as PNG and where |
| `--frames N`, `--seconds N` | end the run after N frames or seconds |

## How to test it

`gfx-vk-replay` saves and checks its screenshot (`replay.md#the-self-test`). The live route with
`--shots 1500,2800,4600` gives the title, the practice court and the main menu; `frame_stats.py` on its log.

For SMAA, run `--selftest=gfx-vk-replay --smaa off --vk-validation 1`, keep the synthetic PNG, and repeat with
`low`, `medium` and `high`. Compare the same pixels on the triangle boundaries and inside the flat regions.
`--selftest=ui-appliers` checks all four live menu choices and both directions of the FXAA switch.

Self-tests without a GPU or a window (`runtime/tests/test_present.c`, `--selftest=present-mode` and so on):

- `present-vrr` checks declarations, monitor changes, offers, waits and simulated press-to-flip and misses.
- `present-mode`: the mode picked for each setting from the modes a made-up surface offers (mailbox, else
  FIFO_RELAXED, else FIFO; `fifo` always FIFO; a mode not offered falls back as `auto`), the reason given, the names.

- `present-precise-wait`: `plat_sleep_until` never returns early and returns within 0.2 ms of the deadline (median
  lateness 0.001 ms precise, 0.321 ms the old way).
- `present-slots`: the window's 60 Hz slots on a made-up clock: on time, early, late by less than a period (the next
  slot, the picture before held two periods), late by a period or more (a new phase), interval 2 and 0.
- `present-slots-at-n`: the same at a match's rate above 60 (80 to 240 pictures a second): the console's rule at 1/N
  present for present, `follow`'s slide of 0.25 ms at most a present, a period changed between two presents, and 1/96
  s's whole-nanosecond step (3.8 us a minute on time, `frame-pipeline.md#pacing-above-60`).
- `present-slot-follow`: `slot-phase = follow` on a made-up clock, and `fixed` bit for bit against the rule before it
  (`frame-pipeline.md#how-to-test-it`).
- `present-provider-slots`, `present-slot-latency`, `present-slot-recovery`: simulated cost changes, hold-off, jitter,
  session reset, off-mode equality, the whole presenter on menu-like and match-like streams, and a hitch and a burst
  of heavy frames ([latency](latency.md#how-to-test-it)).
- `present-window-size`: the `window-size` values and the drawable area each asks for (`window.md#how-to-test-it`).

The pacing on the monitor: `#frame-pacing` (a route run a side, alternating, 3 runs each).

## Known problems

- No window position saved (its size is: `window.md#the-size`), no output scaling
  choice: phase 6's present chain (`ARCHITECTURE.md` section 6) is not written.
- The window's close button ends the run (after the game's answer, `window.md#closing`); there is no pause.

## Code files

| File | Contents |
|---|---|
| `runtime/gfx/vk/vk_present_slot.c/.h` | The provider display deadlines, phase adjustment and miss accounting |
| `runtime/gfx/vk/vk_present.c` | frame images, the present thread, window and swapchain, the frame table |
| `runtime/gfx/vk/vk_wsi_rule.c/.h` | how long an acquire waits, and how long a refused window is tried again (`#a-swapchain-refused`) |
| `runtime/gfx/vk/vk_present_shot.c/.h` | screenshots: which frames, the copy to the CPU, the PNG |
| `runtime/gfx/vk/vk_framegen.c/.h`, `vk_fg_pace.c/.h` | pictures between the game's and their times (`vk-framegen.md`) |
| `runtime/gfx/nvn/nvn_pace.c`, `nvn_window.c` | the window's 60 Hz display slots (`slot-phase`: the console's clock or following the game's present) and the texture's wait (`frame-pipeline.md#pacing`) |
| `runtime/platform/platform.h` and the `plat_*` files | `plat_sleep_until`, the precise wait (`kernel.md#sleeping-until-a-deadline`) |
| `runtime/gfx/vk/vk_present_mode.c` | the `present-mode` setting: its values, the mode picked from what a surface offers, and why |
| `runtime/gfx/vk/vk_display_choice.c` | the `display` and `fullscreen-mode` settings (`window.md#the-monitor`) |
| `runtime/gfx/vk/vk_window_size.c` | the `window-size` setting: its values, the drawable area it asks for, its check and its list (`window.md#the-size`) |
| `runtime/tests/test_present.c` | the present self-tests (`#how-to-test-it`) |
| `tools/gfx/pacing.py` | the frame-pacing figures of route runs (`#frame-pacing`) |
| `runtime/gfx/vk/vk_gputime.c` | GPU time per job and per frame, `--vk-trace`'s GPU marks |
| `runtime/platform/win32/plat_win32_window.c`, `runtime/platform/linux/plat_linux_window.c` | the window and its Vulkan surface |
| `tools/gfx/frame_stats.py` | per-scene statistics |
