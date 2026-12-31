# The performance monitor (runtime/ui, its sources in core and gfx)

## What it is

Numbers over the game, laid out as Longshot's FPS counter (the owner's requirement of 2026-12-09: "o mesmo layout que
o longshot, ou seja idêntico"; the element-by-element specification and what differs:
`../../research/perf-monitor-longshot.md`). At the top right of the window by default, Longshot's corner (the other
three corners are options). Six levels, Longshot's: off, FPS (the frame rate), Frame time (and the frame time with its
1% low), Graph (and the last 4 s of frame times), Breakdown (and the legend of the frame's parts, the GPU's time,
pipelines built and draws left out), Dev (and the renderer's counters, the PC's memory and processor, and a footer with
the version, the CPU, the GPU, its driver and the render size). Off by default. F10 steps through the levels; the
Interface tab of the settings menu has the level and the corner (`perf-monitor`, `perf-position`). It is drawn by the
settings menu's thread on the menu's own draw list and overlay (`ui.md`): while the menu is open the monitor shows its
head (the frame time at most) at the top right, under the menu's banner, as Longshot's does.

Every figure about the machine is the PC's, read from the host (`#the-sources`): none is the console's (the owner's
requirement of 2026-12-09: "pegar o quanto eu tenho de memória e dados do meu computador e não com base no switch 2").

Before 2026-12-09 the monitor followed MK8DX's (its commit 823045a, itself after Longshot's: modes off, fps,
frametime, graph, full, a dark plate; `../../research/perf-monitor-mk8dx.md`). Nothing of either was copied.

![Dev, top right](../../images/perf-dev.png)

The pictures on this page are drawn by the CPU rasteriser (`ui.md#the-cpu-rasteriser`) on fixed numbers over a court
drawn of plain shapes: nothing of the game's.

## How it works

Model, view and sources, each in its own file; dependencies point from the view to interfaces only:

- The view, `ui_perf.c/.h`: `ui_perf_draw(list, stats, level, corner, over_menu)` draws one `UiPerfStats` into a
  draw list; `ui_perf_rect` gives the column's box, `ui_perf_point` and `ui_perf_margin` Longshot's point and margin.
  It reads nothing else.
- The model, `ui_perf_model.c/.h`: `ui_perf_model_update(model, source, level, now)` turns what a `UiPerfSource`
  answers into `UiPerfStats` at Longshot's paces (the rate every half second, the texts four times a second, the graph
  at every update, the Dev lines every half second). It owns its buffers (allocated once when the menu starts) and is
  used by one thread.
- The source, `UiPerfSource` (`ui_perf_model.h`): ten functions, one per kind of number. `ui_perf_source.c` builds
  the run's from the owners of the numbers (`#the-sources`); the self-tests and the pictures use fixed ones.
- The schedule, `ui_main.c`: the menu's thread. Hidden and with the menu closed it waits on its condition as before
  (no timer). Shown, it wakes 30 times a second from the Graph level, 4 times a second below it, updates the model,
  draws the column alone into the menu's list and hands it to the overlay; nothing is handed over while no rate was
  measured (Longshot draws nothing until then). With the menu open, each of the menu's frames draws the menu and then
  the monitor's head. Closing the menu hands over the monitor alone at once, or hides the overlay when it is off.

### The frame ring

`runtime/core/base/perf_frames.c/.h`. One ring of the last 4096 frames (about 68 s at 60 a second), written by the
game's present (`app/frames.c`, after its own frame statistics) and read by the monitor's thread with no lock. A frame
is five numbers: its present number, when it was presented, the time since the previous present, the presenting
thread's CPU time since its previous present, and the whole process's. The thread's time is read by its cycle
counter (`plat_thread_run_ns`), and only while the monitor is shown: the system's own count (`plat_thread_cpu_ns`,
what `-frames.tsv` has) moves in whole 15.6 ms ticks on Windows, so most frames would read 0. `PERF_NO_CPU` marks a
frame whose thread time is not known (the first one shown, or the previous present was another thread's).

There is one writer at a time (the game's presents are serialised). It works as a sequence lock does: before filling
the slot of frame i it announces i + 1 (`g_claim`), then fills the five words, then publishes the frame (`g_head`).
A reader copies the published frames, then reads the announcement; a frame whose slot the writer may have been filling
during the copy (one 4096 or more older than the announcement) is dropped from the copy. Every word is read and
written with atomic operations: there is no data race, and a copy is always a run of whole, consecutive frames
(`#how-to-test-it`: a writer and a reader racing for 0.3 s, 75 million pushes, none torn).

Shown again after being hidden, the ring starts empty: a copy returns only the frames since it was turned on.

### The sources

Every number is read from the module that owns it, through a read-only getter; each machine figure comes from the PC
through the platform layer (`runtime/platform`, Windows and Linux) or the Vulkan device in use, never from the guest's
view (the console's memory, its cores, its GPU).

| Shown | Owner | Source API (Windows; Linux) |
|---|---|---|
| frames: the rate, the frame time, the 1% low, the graph | `core/base/perf_frames.c` | the ring above, written at each of the game's presents with the host clock (`plat_now_ns`) |
| GPU time of a frame | `gfx/backend/gfx_perf.h`, `vk_gputime.c` | the GPU's own time of each job between two presents (Vulkan timestamps around each command buffer, summed); -1 while the frame's last job has not completed |
| pipelines built, Pipelines | `gfx_perf.h`, `vk_pipe_stats` | pipelines made on demand, excluding preparation and the background motion worker |
| draws left out, Draws, Dispatches, Passes, Skipped | `vk_exec_counts` | the back end's counts of draws, dispatches, render passes recorded and graphics draws omitted. The Dev skipped pair shows graphics draws and compute dispatches omitted per frame |
| Textures, Uploads | `vk_tex_counts`, `vk_tex_upload_total` | the images the back end holds and their bytes; the bytes copied into textures |
| Write-backs | `vk_pool_counts` | the bytes of GPU-written guest memory copied back (0 with the pools mirrored) |
| Resolution, Upscaling | `vk_present_sizes`, `ui_upscale_frame` | Picture and window sizes. An evaluated frame shows DLAA, FSR Native AA or XeSS Native AA at full size. At reduced size the name accompanies actual render and output dimensions. " + DLSS 5" follows the name when the [neural model](neural-rendering.md) drew over it. In a picture without a 3D scene (a menu) the line names the engine, says there is no scene, and gives the filter. AA is the pass the last picture went through (`vk_fxaa_drawn`, `vk_smaa_active`), not the saved setting. |
| the frame's parts, the render thread, Slot waits, Submits | `core/base/frame_parts.c` | timers at the waits and in the renderer's calls (`#the-frames-parts`), kept in the ring with each frame |
| Game to display | `vk_present_pace` | the time from each picture's present by the game to its present to the display, and how many |
| DLSS 5 | `vk_neural_ms` | Vulkan timestamps around the model and its two passes, a mean that follows a change within about ten runs |
| the target (dashed line, colours) | `step_settings_cap`, `step_rate_in_match`, `vk_present_pace`, `plat_window_display` | the rate the game is asked for now: in a match the frame rate cap (as limited by the display), elsewhere 60 at most, 30 at a cap of 30; with V-Sync on (FIFO) the refresh of the display under the window when it is slower (the current Windows mode rounded to Hz; on Linux the target stays at the game's 60) |
| VRAM | `core/base/mem_account.c` `ma_gpu_memory`, `vk_mem.c` `vk_mem_budget` | `VK_EXT_memory_budget` of the device in use: what this process uses of its device-local heaps (`heapUsage`) and the budget the driver gives it now (`heapBudget`); "-" without the extension. The budget, not the card's total (Longshot's choice): on the test PC 14.9 GiB of the RTX 5080's 16 |
| RAM | `plat_process_memory_ex` | this process's private working set (`K32GetProcessMemoryInfo` `PrivateWorkingSetSize`, Task Manager's "Memory"; Linux `/proc/self/status` `RssAnon`); the PC's physical memory in use (total less available) and its total (`GlobalMemoryStatusEx` `ullTotalPhys`, `ullAvailPhys`; Linux `/proc/meminfo` `MemTotal`, `MemAvailable`) |
| CPU | `plat_process_cpu_ns`, `plat_cpu_count` | this process's CPU time, all its threads (`GetProcessTimes`; Linux `CLOCK_PROCESS_CPUTIME_ID`) over the half second, as a share of all the PC's logical processors (`GetActiveProcessorCount(ALL_PROCESSOR_GROUPS)`; Linux `sysconf(_SC_NPROCESSORS_ONLN)`): 100 % is every logical processor busy, as Task Manager's CPU column |
| the footer's CPU | `plat_cpu_name` | the registry's `HKLM\HARDWARE\DESCRIPTION\System\CentralProcessor\0` `ProcessorNameString` (Task Manager's name); Linux `/proc/cpuinfo` "model name"; without its marks (`ui_perf_hardware_name`) |
| the footer's GPU and driver | `vk_ctx_device_text` | the device in use: `VkPhysicalDeviceProperties` `deviceName`, `VkPhysicalDeviceDriverProperties` `driverName` and `driverInfo` |
| the footer's version | `main.c` | the build's name and the game's version |

`GfxPerf` is a Strategy, like `GfxOverlay`: `gfx_null_perf` answers -1 and 0, and the composition root sets Vulkan's
(`vk_perf()`, a read-only view in `vk_gputime.c`) when the run uses Vulkan. The interface lives in `gfx/backend` so the
UI layer reads it without knowing the back end.

Not shown, as Longshot does not show them: the GPU's load, temperature, clock and power, and the processor's
temperature. Longshot's counter has none of them, so none was added; where each would come from without a vendor
library (PDH's "GPU Engine" counters, D3DKMT; nothing common on Linux) is in
`../../research/perf-monitor-longshot.md#the-machines-figures`.

Checked against Task Manager at the same moments (`../../tested/settings.md#the-performance-monitor`): RAM, the PC's
memory, CPU, the processor's and the GPU's names, the driver, the display's refresh. VRAM is Vulkan's count
(`heapUsage`), which on the test PC reads about 60 MiB over Task Manager's dedicated GPU memory of the process (the
driver's own figure, not ours), and its budget, which is less than the card's total (14.9 of 15.9 GiB on the RTX 5080).

Self-tests of the getters: `perf-host` (the platform's, in a PC's ranges) and `gfx-vk-replay` (the VRAM figures and
the GPU's names from a real Vulkan device: the budget at most the device-local heaps' size, told exactly when the
driver has `VK_EXT_memory_budget`).

### In a room

While a match between PCs runs, every level has one more row at the head: "Ping 48 ms, waits 0/64", amber when a step
waited. Ping is the round trip the game measures, a few frames of its own included ("-" before the first), waits how many of the last 64 steps stood
still for the other PC's buttons. A slow match with waits is the network's; without, this PC's. Both come from
`net_match_now` ([network](network.md#ping-and-stalled-steps)) through the source's `room`, read with the texts, four
times a second and only while the monitor is shown.

### The frame's parts

From one present to the next, the time of the thread that presents, split in six parts that add up to the frame:

| Part | What it is | Measured at |
|---|---|---|
| Game | the rest: the game's own code on that thread | - |
| Renderer | inside the back end's submit and present, less the waits there | `nvn_queue.c`, `nvn_window.c` |
| Waiting on: Game's other threads | asleep in the console's kernel until another thread wakes it | `kern_thread.c` |
| Waiting on: Render thread | for work the replay thread had not submitted yet | `vk_sync.c` |
| Waiting on: GPU | for work submitted that the GPU had not finished | `vk_sync.c` |
| Pacing | the display's slot, the frame rate cap, the game's own sleeps | `step_limiter.c`, `nvn_window.c`, `kern_thread.c` |

In this game another thread than the presenting one often waits for the GPU or the cap, and the presenting thread waits
for that one. Such a wait is therefore moved from "Game's other threads" to what was really waited for, as far as that
part goes. A wait begun before the frame is scaled to it.

The render thread runs beside it, with a lane of its own under the graph: Recording (its work), Picture slot (waiting for
a free picture of the window) and Idle. A window too low for everything drops the lane and its rows first, then the
footer's last lines, then the last Dev rows.

Below Breakdown nothing of this is timed: each site reads one flag.

### What each number means

All the frame numbers are the game's presents (the pictures it hands to the system). Only with frame generation is the
large number the pictures shown, the game's times the factor, and a line under it says so: "Base 82, frame generation 2x".

- **The number** (every level): the presents of the last half second over its time, read at a present once half a
  second passed (at the moment itself after a whole second without one), held unless the new reading is 0.75 away
  (Longshot's Steady). Nothing is drawn before the first reading or while the rate is 0. Green at the FPS level; from
  Frame time graded against the target: green from 95 % of the target's rate, amber from two thirds, red under.
- **The frame time**: the mean time between the half second's presents, made 4 times a second, graded the same way;
  **1% low**: the mean of the slowest 1% (at least one) of the last 10 s' frame times.
- **The graph** (Graph and up): 64 columns of 62.5 ms, each its slot's slowest frame, sliding left; the dashed line is
  the target (16.7 ms at 60, 6.1 ms in a match at a cap of 165), the top twice it, doubled while the usual column (the 90th percentile) does
  not fit under it, 4 times it at most, lowered only after 2 s. A red dot over a column marks a spike (over twice the
  target and 1.5 times the usual column, or past the top); at Breakdown and Dev a dot also marks a column in which
  pipelines were built or draws were left out.
- **The frame's parts** and **the render thread** (Breakdown and up): the means over the half second (`#the-frames-parts`).
- **GPU time**: the mean of the frames' GPU times, and its share of the frame. It runs beside the game ("in parallel"),
  so it is no part of the sum above. Amber from 90 %: the GPU holds the rate. **DLSS 5**: the model's part of it, shown
  while the model draws. **Game to display**: the mean time from the game's present of a picture to its hand-over to the
  display: the wait in the queue and for its slot, not the panel's own delay.
- **Pipelines built**, **Draws left out**: in the last 4 s; red when not 0.
- **Dev**: VRAM, RAM and CPU (`#the-sources`), then the back end's counters: Textures held now, Uploads a second,
  Draws, Dispatches, Passes and Skipped draw/compute per frame, Slot waits and Submits (the render thread's, in ms a
  frame), Pipelines in all, Write-backs a frame, over the half second.
  A first reading, or one after 2 s away, shows "-".
- **The footer** (Dev): the version, the processor's and the GPU's names, the driver, and the render size.

Every word the monitor draws is a text key in the menu's language (`ui.perf.*` in `assets/strings/<language>.json`,
every language of the menu's: `ui.md#texts`), the Dev lines' names and formats ("{used} of
{budget} GB", "Resolution {w}x{h} to {out_w}x{out_h} ({share}%)") and "FPS" and "1% low" included (plano-23 stage 1;
before, those were English in the code).

### How it looks

Longshot's, element by element (`../../research/perf-monitor-longshot.md`): no plate, every text outlined; a point is
a 720th of the window's height times 0.78, 0.9 or 1.2 by the menu size (1.35 px at 1080 lines and Medium); the margin
is 2.5 % of the height (5 % at Large) from the corner's two edges (27 px at 1080 lines); the number 28 points, "FPS"
and the values 13, the labels 12; the graph 208 points wide (280 from Breakdown) and 50 high; the column rounded up
to 16 points, and from Frame time never narrower than the frame-time line at its widest, measured with v2's font (its
Latin letters are 10 % larger than Noto Sans' since they took the console's heights: `fonts.md`; Longshot's 150
points fitted its own font, and the line stayed out of the column). Where a translation or a large value does not
fit, v2 moves it, never draws one text over another: the Breakdown's two counts sit side by side in half the graph's
width each, as Longshot's, and take a row each when a label and its value do not fit their half (for example
“Pipelines criados” with a five-digit count in pt-BR), staying so until both fit with 15 % to spare so the
column does not jump; a footer line wider than the column (a processor's 46-character name) ends in "..." inside it.
The colours are Longshot's (`ui_theme.h`, the `UI_C_PERF_*` tokens). The font is v2's own UI font, bold
(Longshot uses the game's menu font).

| FPS | Frame time | Graph |
|---|---|---|
| ![FPS](../../images/perf-fps.png) | ![Frame time](../../images/perf-frametime.png) | ![Graph](../../images/perf-graph.png) |

| Breakdown | Dev |
|---|---|
| ![Breakdown](../../images/perf-breakdown.png) | ![Dev](../../images/perf-dev.png) |

### Over the menu

While the settings menu is open the monitor shows its head (the number, and from Frame time the frame-time row) at
the top right whatever its corner, 10 points under the menu's banner (`ui_frame_banner`, `ui.md#the-frame`: the menu and
the monitor share one measure). The menu's frame updates it (its texts
four times a second); the graph and the Dev lines are not sampled meanwhile.

![The head over the Interface tab](../../images/perf-over-menu.png)

### What it costs

- Hidden: the game's present reads one flag (`perf_frames_push`) and adds one to a counter of its own (a load and a
  store, no locked instruction); nothing is recorded. The menu's thread waits on its condition with no timer: it wakes
  only for F1, F10, F11, Plus with Minus, or a change of the two settings. The end of the run says so: "N presents
  while hidden, each one flag read and nothing recorded; ... woke 0 times for nothing while hidden".
- Shown: the present writes the frame's words to the ring. The menu's thread copies the ring and draws the column 30 times a
  second from the Graph level (4 below it); the end of the run gives the pictures drawn and the mean wall time of
  each on the menu's thread. The overlay then draws the list over each picture (`ui.md#the-vulkan-overlay`).
- Measured (`../../tested/settings.md#the-performance-monitor`: three runs off and three at Dev, alternating, on the
  main menu): the menu's thread's work about 0.28 ms a picture at Dev; the process's CPU and the frame pacing are
  given there run by run.
- No lock on the present path: the ring has none, the overlay's hand-over is the menu's lock-free mailbox.

## What the console does

Nothing of the kind for a player: the console shows no frame rate or machine numbers over a game. The monitor is the
PC's, like the settings menu, and every machine figure on it is the PC's. The one fact of the game it uses is the
game's own pace: it asks for a frame every period of a 60 Hz display, which the target is (lowered to the PC
display's refresh when that is slower and V-Sync is on, Longshot's rule).

## What we do the same and where we differ

The same as Longshot's FPS counter: everything in `../../research/perf-monitor-longshot.md` marked "matches": the
levels and their order, the corners and their order with the top right first, the sizes, margins and colours, the
head, the graph, the legend, the Dev grid and its formats, the footer, the head over the open menu.

Different, and why (each in the research page's tables):

- The font: v2's own (the game's menu font is the game's).
- No size row: Longshot's Auto size from v2's menu size; Longshot also offers fixed sizes.
- The graph is redrawn 30 times a second by the monitor's thread; Longshot's moves at every frame shown.
- No toggles for the Dev lines and the footer: Longshot's defaults are shown.
- The frame's parts are six, not seven: Longshot's "GPU present" is part of Pacing, and "Game's main thread" is
  "Game's other threads", since the wait may be for any of them. From 2026-12-22 to 23 they were four rows without bars.
- DLSS 5's GPU time is under GPU time from Breakdown on; Longshot has it at Dev, with a row for its video memory.
- The target is the rate asked for in a match, not a fixed 60: before, 90 FPS at a cap of 165 read as good.
- The display's line in the footer is two (its name and refresh; VRR and the present mode): one was cut at its end.
- Two rows Longshot does not have, the PC's RAM and CPU under VRAM: the owner's requirement that the monitor show the
  PC's own memory and processor.
- F10 steps through the levels (v2's key, kept).

## Options

| Option | Default | Meaning |
|---|---|---|
| `perf-monitor` | `off` | `off`, `fps`, `frametime`, `graph`, `breakdown`, `dev` (Longshot's levels); live. F10 sets the next one (saved, as a change of the row in the menu) |
| `perf-position` | `top-right` | `top-right`, `top-left`, `bottom-right`, `bottom-left` (Longshot's order); live. Shown in the menu when the monitor is on |

Both are rows of the Interface tab (`../../user/settings.md`), not of the launcher: the monitor is drawn by the game
over its own picture. The environment names are `MTF_PERF_MONITOR` and `MTF_PERF_POSITION`. F10 is free in the
keyboard's default map; the key question for the keyboard's keys does not take it (nor F1).

## How to test it

Self-tests (`runtime/tests/test_perf.c`, no game, no GPU):

- `perf-ring`: hidden pushes counted and not recorded; ten frames read back whole, the newest four oldest first; the
  ring wrapped (the newest 4096 kept); hidden then shown again starts empty; the counters.
- `perf-ring-race`: a writer pushing as fast as it can for 0.3 s while the reader copies: every frame copied is whole
  and every copy a run of consecutive frames (2026-12-08: 75 million pushes, 24,329 copies, 0 torn, 0 out of order).
- `perf-model`: the model on a fake source with known answers, Longshot's rules: 1200 frames of 20 ms with twelve of
  40 ms and two of 100 ms; nothing shown at the first reading, then 50 FPS read at a present half a second later; the
  frame time 20.8 then 20 ms; the 1% low the mean of the slowest 5 of 491 frames (52 ms), then 40 ms; the GPU's 9 ms;
  three pipelines built; the graph's 67 columns, the newest 1.8 slots old, its top 33.3 ms, two spikes, and the column
  the pipelines were built in marked once it is complete; no reading without a present half a second past the last
  one, a reading at the moment after a whole second, then 0 and nothing shown; the Dev lines' formats ("-" at the
  first reading, VRAM over its budget, the PC's RAM "1.5 GB, PC 21.0 of 64.0 GB", CPU "3% of 12 logical CPUs", the
  render lines, and the same lines in Brazilian Portuguese: "9.0 de 8.0 GB", "3% de 12 CPUs lógicas", "Resolução
  1920x1080 para 2560x1440 (75%)"); the target 16.7 ms under a 144 Hz display and 20 ms under a 50 Hz one with V-Sync,
  6.1 ms at a pace of 165, the display's when slower, 33.3 at 30; the parts' means and the frame's parts under a spike; Steady, the
  grades, the graph's top, the hardware names, the settings' values.
- `perf-parts`: the split on known waits (the sum is always the frame, waits longer than it scaled, another thread's wait
  named), then the counting itself: nothing while off, a real 4 ms sleep inside a renderer call, a wait of another thread.
- `perf-place`: the default corner is the top right; for every level, at the three menu sizes, in every language of
  the menu, and in 1280 x 720, 1920 x 1080, 2560 x 1440, 3840 x 2160 and 2560 x 1080 windows: the point and the
  margin are Longshot's; the column's right and top edges (bottom-left: left and bottom) are the margin from the
  window's edges in pixels; the whole column is inside the window; everything the level draws (each triangle cut by
  its clip) stays in the column within Longshot's room for outlines and glyph tops, and something is drawn in its last
  3 px on the right; no two texts cover each other (their boxes cross by more than a pixel across and a third of a
  line down), with the pictures' numbers and with the widest a PC gives (five-digit counts, a 46-character processor
  name, a 999 ms 1% low), and those also stay in the column. Longshot's test numbers at 1080 lines and Medium: 1.35 px a point, the right edge at 1893 px and
  the top at 27; over the open menu the head alone at the top right, 13.5 px under a banner of 76 px; nothing drawn
  when off or before a rate.
- `perf-host`: the run's own source on this PC: the processor's name (printable, not padded), the logical
  processors (as `plat_cpu_count`), the RAM (the PC's total between 1 GiB and 64 TiB, its use at most that, the
  process's at least 1 MiB and at most the PC's use), the process's CPU time growing by 20 ms or more over 50 ms of
  spinning and by at most that times the processors, the GPU memory's sizes when a device tells them, and no refresh
  rate without a window.
- `perf-golden`: six screens (fps, frametime, graph / breakdown, dev at the top right, and the graph at the bottom
  left) on fixed numbers (`ui_perf_render.c`), drawn now against `docs/images/perf-golden.png`, with `ui-golden`'s
  tolerance.
- `ui-appliers`: the two rows set through the menu's interface reach the monitor (its level and corner, and the ring
  turned on), and restoring the defaults turns it off.

![The golden picture](../../images/perf-golden.png)

The pictures: `uv run python tools/ui/render_pages.py` (`--golden` also replaces `perf-golden.png`) writes
`perf-<level>.png` (the window's top right quarter at full size; Dev its right half), `perf-over-menu.png` and the
golden picture.

Game runs: the route `docs/dev/game/routes/perf-monitor-vk.txt` presses F10 five times, opens the menu, moves the
monitor and changes its level through the rows, closes the menu and presses F10 twice more. The log names every change
and what the monitor then shows (`ui: performance monitor <level> at <corner>: ...`, again every 10 s while shown;
at Dev with the RAM, CPU and VRAM lines), and the end of the run gives its cost. Measured:
`../../tested/settings.md#the-performance-monitor`.

## Known problems

- The GPU time ring of `vk_gputime.c` is written by the completion thread with plain stores and read by the monitor's
  thread (as `vk_present.c`'s frame table reads it): a value read during its write may be a frame's old or new time.
  It is a display value; the ring was not changed in this work.
- The Dev footer reports the current output, configured Hz, chosen and effective VRR, range and Vulkan mode.
  Windows re-evaluates the output on moves and mode changes. Linux reports unknown. [Display query](vk-present.md#variable-refresh).
- In Portuguese "Shaders compilados" leaves about 3 points before its value in Longshot's geometry with v2's font; a
  value of two digits touches it.

## Code files

`runtime/ui/`: `ui_perf.c/.h` (the view), `ui_perf_model.c/.h` (the model and the source interface),
`ui_perf_source.c/.h` (the run's source), `ui_perf_render.c/.h` (the fixed numbers, the court, the pictures),
`ui_main.c` (the schedule, F10, the appliers, the end-of-run line), `ui_theme.h` (the `UI_C_PERF_*` tokens),
`ui_draw.c/.h` (`ui_polyline`, `ui_area`: the graph's line and area), `ui_render.c` (the picture over the menu);
`runtime/core/base/perf_frames.c/.h`, `frame_parts.c/.h`; `runtime/gfx/backend/gfx_perf.c/.h`; `runtime/gfx/vk/vk_gputime.c`
(`vk_perf`), `vk_exec.c` (`vk_exec_counts`), `vk_tex.c` (`vk_tex_counts`), `vk_present.c` (`vk_present_sizes`,
`vk_present_pace`); `runtime/core/base/mem_account.c` (`ma_gpu_memory`); `runtime/platform/platform.h`
(`plat_cpu_name`, `plat_window_display`, `plat_process_memory_ex`, `plat_process_cpu_ns`, `plat_cpu_count`) and
their Windows and Linux files; `runtime/app/frames.c` (the push), `app/main.c` (`gfx_perf_set`, the About texts);
`runtime/tests/test_perf.c`; `tools/ui/render_pages.py`; `docs/dev/game/routes/perf-monitor-vk.txt`.
