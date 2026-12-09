# The performance monitor (runtime/ui, its sources in core and gfx)

## What it is

Numbers over the game, at the top right of the window (as MK8DX's and Longshot's; the other corners are options):
the frame rate, the time of a frame, the slowest frames, a graph of
the last four seconds, and in its fullest mode the graphics card's time per frame, new shader pipelines, the
processor, the busiest threads, memory and the window. Off by default. F10 cycles it (off, fps, frametime, graph,
full); the Interface tab of the settings menu has its mode and its corner (`perf-monitor`, `perf-position`). It is
drawn by the settings menu's thread on the menu's own draw list and overlay (`ui.md`), so the menu and the monitor can
be on the screen together: while the menu is open the monitor shrinks to one line in the band above the menu's header
or below its footer.

It is a port of the idea of MK8DX's monitor (its commit 823045a; MK8DX's own was built after Longshot's FPS counter),
redrawn for this project: its view, its model and its sources are written here from the behaviour, no line of either
was copied (`../../research/perf-monitor-mk8dx.md`).

![Full, top right](../../images/perf-full.png)

The pictures on this page are drawn by the CPU rasteriser (`ui.md#the-cpu-rasteriser`) on fixed numbers over a court
drawn of plain shapes: nothing of the game's.

## How it works

Model, view and sources, each in its own file; dependencies point from the view to interfaces only:

- The view, `ui_perf.c/.h`: `ui_perf_draw(list, stats, mode, corner, over_menu)` draws one `UiPerfStats` into a draw
  list. It reads nothing else.
- The model, `ui_perf_model.c/.h`: `ui_perf_model_update(model, source, mode, now)` turns what a `UiPerfSource`
  answers into `UiPerfStats` (the rate, the means, the lows, the graph's bars, the shares). It owns its buffers
  (allocated once when the menu starts) and is used by one thread.
- The source, `UiPerfSource` (`ui_perf_model.h`): seven functions, one per kind of number. `ui_perf_source.c`
  builds the run's from the owners of the numbers (`#the-sources`); the self-tests and the pictures use fixed ones.
- The schedule, `ui_main.c`: the menu's thread. Hidden and with the menu closed it waits on its condition as before
  (no timer). Shown, it wakes 30 times a second for the graph and full, 4 times a second for fps and frametime, updates
  the model, draws the plate alone into the menu's list and hands it to the overlay. With the menu open, each of the
  menu's frames draws the menu and then the monitor's line. Closing the menu hands over the monitor alone at once, or
  hides the overlay when the monitor is off.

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

| Number | Owner | How |
|---|---|---|
| frames | `core/base/perf_frames.c` | the ring above |
| GPU time of a frame | `gfx/backend/gfx_perf.h`, `vk_gputime.c` | the GPU's own time of each job between two presents (two timestamps around each command buffer, summed); -1 while the frame's last job has not completed, or on a device without timestamps |
| pipelines made | `gfx_perf.h`, `vk_pipe_stats` | the back end's running count of graphics pipelines made |
| GPU memory | `core/base/mem_account.c` `ma_gpu_memory` | the device-local heaps' usage and budget, as `VK_EXT_memory_budget` tells them (`vk_mem.c` registers its heaps with the account); "not told" without the extension |
| RAM | `plat_process_memory_ex` | the game's private bytes in RAM (the private working set; the private commit where the system does not say) and the PC's RAM in use and in all |
| threads | `plat_threads_list`, `core/base/cpu_account.c` | each live thread's CPU time (`ca_thread_cpu`: cycles converted as the account does); the runtime's names, and the game's for a guest thread (`ca_label`, asked once per thread) |
| logical processors | `plat_cpu_count` | |

`GfxPerf` is a Strategy, like `GfxOverlay`: `gfx_null_perf` answers -1 and 0, and the composition root sets Vulkan's
(`vk_perf()`, a read-only view in `vk_gputime.c`) when the run uses Vulkan. The interface lives in `gfx/backend` so the
UI layer reads it without knowing the back end.

### What each number means

All of them are the game's: its presents (the pictures it hands to the system), not the pictures the window shows.
The texts change 4 times a second, the machine lines twice a second, the graph 30 times a second.

- **FPS** and the **frame time** (top line): the presents of the last half second, their count over their summed
  time between presents. When the frame being made is late (more than 1.5 times the mean since the last present),
  it counts as a frame of the time so far: a game that stops presenting shows a falling rate, not the last half
  second's. Coloured against the console's 60: lime from 57, amber from 40, red below.
- **1% low**, **0.1% low**: over the last 30 s, the time a frame took that 99% (99.9%) of the frames were at least as
  fast as (the nearest-rank percentile of the times between presents). Shown from 100 (1000) frames, a dash before.
- **The graph** (graph and full): each present of the last 4 s as a bar from its previous present to its own (so its
  width is its time, and the bars tile the time), as tall as its time; the newest at the right. Lime up to 20 ms (the
  60 Hz pace and its jitter), amber up to two slots (34.5 ms), red beyond. The top is the next of 25, 33.3, 50, 100,
  200 or 500 ms above 1.2 times the 4 s' 95th percentile, so one spike is cut and marked red at the top instead of
  flattening the rest. The dashed line is the 60 Hz pace (16.7 ms).
- **GPU** (full; a blue trace on the graph): the GPU's own time for each frame's jobs, mean over the half second. A
  frame's time is known once its jobs completed, so the newest frame or two have none yet. It is the GPU's busy time,
  not the time from the game's request to the picture.
- **Game thread**: the CPU time the presenting thread (the game's frame thread) used between its presents, mean over
  the half second; "frames from several threads" when another thread presented one of them.
- **Process**: all the process's CPU time over the half second's wall time, in cores, and as a share of the PC's
  logical processors.
- **Busiest**: the three threads that used the most CPU since the previous sample, as a share of one core; the threads
  with no name (the driver's, the system's) are summed as "Others".
- **Pipelines**: graphics pipelines made in the last 4 s and since the start; a tick under the graph where the count
  grew (a pipeline made while playing is a likely hitch).
- **RAM**: the game's private bytes in RAM; then the PC's RAM in use, of its total.
- **VRAM**: the device-local memory this process uses, of the budget the driver gives it now.
- **Window**: its size in pixels and whether V-Sync is on (the `vsync` setting).
- The foot: the build's version and the graphics card's name, as the About page has them.

### How it looks

The v2 theme's tokens (`ui_theme.h`, the `UI_PERF_*` block): a dark plate (`UI_C_PERF_PLATE`, the menu's shade at
0.77) with rounded corners, so the text reads over a bright court. It sits at the top right by default, 16 units
from the window's top and right edges (`UI_PERF_MARGIN`): MK8DX's 16 px of a 1080-line window, its right edge on the
margin as MK8DX's right-aligned text is (`ui_perf_rect`; on a window wider than 16:9 the corner is the window's); the number in the
menu's extra-bold, the units and labels small, tracked and dim; the frame rate's colour the ball's lime, amber or
flame. Sizes are in the menu's virtual 1920 x 1080 units and follow the menu-size setting (Small 0.85, Medium 1,
Large 1.25). Widths: fps as wide as its text, frametime 282, graph 372, full 480 units. The label column of full is as
wide as the language's longest label.

| fps | frametime | graph |
|---|---|---|
| ![fps](../../images/perf-fps.png) | ![frametime](../../images/perf-frametime.png) | ![graph](../../images/perf-graph.png) |

### Over the menu

While the settings menu is open the monitor is one line in a pill, "60 FPS · 16.7 ms" (fps mode: the number only), in
the band between the window's edge and the menu's header (top corners) or its footer (bottom corners), on the corner's
side. The menu's frame updates it (its texts four times a second); the graph and the machine lines are not sampled
meanwhile.

![The line over the Interface tab](../../images/perf-over-menu.png)

### What it costs

- Hidden: the game's present reads one flag (`perf_frames_push`) and adds one to a counter of its own (a load and a
  store, no locked instruction); nothing is recorded. The menu's thread waits on its condition with no timer: it wakes
  only for F1, F10, F11, Plus with Minus, or a change of the two settings. The end of the run says so: "N presents
  while hidden, each one flag read and nothing recorded; ... woke 0 times for nothing while hidden".
- Shown: the present writes five words to the ring. The menu's thread copies the ring and draws the plate 30 (4)
  times a second; the end of the run gives the pictures drawn and the mean wall time of each on the menu's thread.
  The overlay then draws the list over each picture (`ui.md#the-vulkan-overlay`). Measured: `#how-to-test-it`.
- No lock on the present path: the ring has none, the overlay's hand-over is the menu's lock-free mailbox.

## What the console does

Nothing of the kind for a player: the console shows no frame rate or machine numbers over a game. Its developer tools
measure frames on development hardware; a retail console has none. The monitor is the PC's, like the settings menu.
The one console fact it uses is the pace: this game presents at 60 a second, which the colours and the dashed line
are measured against.

## What we do the same and where we differ

The same as MK8DX's monitor: the five modes in the same order, F10 cycling them (saved like a change of the row),
the top right corner by default, 16 px of a 1080-line window from its edges (the other three corners as
options), the number and frame time only while the menu is open, the rate over half a second, the 1% low, a
4 s graph, the GPU's time per frame from timestamps, pipelines built over 4 s, RAM and VRAM, the window, the GPU's
name in the foot, a machine sample twice a second only in full.

Different, by choice:

- The graph draws every present as a bar as wide as its time (MK8DX: fixed columns, each its slot's slowest frame,
  stacked by where the frame's time went). Ours shows the pacing as it was; a lone 58 ms frame is one wide red bar.
- The 1% low is over 30 s (MK8DX: 10 s), and the 0.1% low is shown too.
- The game thread's CPU time per frame, the process in cores, and the three busiest threads (MK8DX: the machine's and
  the game's CPU load in percent).

What MK8DX shows that this monitor does not, and why:

| MK8DX shows | Why not here |
|---|---|
| each frame's time split by cause (the game's work, its waits for its other threads, for the renderer, for the GPU, for its pace) and the replay thread's share (recording, shaders, textures, the GPU) | MK8DX's kernel and renderer count each wait by kind per frame. v2's waits are counted by site for the end-of-run report (`cpu_account.c`), not per frame by kind; measuring that honestly needs counters in the kernel and the Vulkan back end, a separate change (the back end is another developer's area now) |
| draws skipped for a pending shader or pipeline | v2 counts them in the Vulkan back end, with no read-only getter yet (the one getter this change adds to `gfx/vk` is `vk_perf`) |
| the GPU's load, temperature, power and clock | MK8DX reads NVIDIA's NVML and AMD's ADL and the system's GPU counters; v2's platform layer reads none of them, and an NVIDIA-only line would be one vendor's |
| the processor's load and temperature, its name | the temperature needs a driver or WMI; the machine's CPU load and the CPU's name need platform functions v2 does not have yet. The process's own load is shown instead |
| the shown rate with frame generation, and the game's under it | v2 has no frame generation |
| the 3D scene's size, the upscaler and its mode, the scaling to the window, the frame limit, the present mode | v2 renders at the window's size with no upscaler and no frame limit (the game paces itself); V-Sync on or off stands for the present mode |
| the dedicated video memory's total | the budget (what the driver gives this process now) is shown instead, as `VK_EXT_memory_budget` tells it |

## Options

| Option | Default | Meaning |
|---|---|---|
| `perf-monitor` | `off` | `off`, `fps`, `frametime`, `graph`, `full`; live. F10 sets the next one (saved, as a change of the row in the menu) |
| `perf-position` | `top-right` | `top-left`, `top-right`, `bottom-left`, `bottom-right`; live. Shown in the menu when the monitor is on |

Both are rows of the Interface tab (`../../user/settings.md`), not of the launcher: the monitor is drawn by the game
over its own picture. The environment names are `MTF_PERF_MONITOR` and `MTF_PERF_POSITION`. F10 is free in the
keyboard's default map; the key question for the keyboard's keys does not take it (nor F1).

## How to test it

Self-tests (`runtime/tests/test_perf.c`, no game, no GPU):

- `perf-ring`: hidden pushes counted and not recorded; ten frames read back whole, the newest four oldest first; the
  ring wrapped (the newest 4096 kept); hidden then shown again starts empty; the counters.
- `perf-ring-race`: a writer pushing as fast as it can for 0.3 s while the reader copies: every frame copied is whole
  and every copy a run of consecutive frames (2026-12-08: 75 million pushes, 24,329 copies, 0 torn, 0 out of order).
- `perf-model`: the model on a fake source with known answers: 1200 frames of 20 ms with twelve of 40 ms and two of
  100 ms give 50 FPS, 20 ms, a 1% low of 40 ms and a 0.1% low of 100 ms; the GPU's 9 ms (the newest two not known
  yet), the game thread's 6 ms, 1.5 cores; the graph's bars and its 25 ms top; the threads' shares half a second later
  (the unnamed ones summed; the fourth left out); three pipelines made and their tick; a stalled game's falling rate;
  a frame from another thread leaves the game thread's time out, and a frame whose thread used no time counts as 0.
- `perf-place`: the default corner is the top right; for every mode, at the three menu sizes, in English and
  Portuguese, and in 1280 x 720, 1920 x 1080, 2560 x 1440, 3840 x 2160 and 2560 x 1080 windows, the plate's right and
  top edges (bottom-left: left and bottom) are 16 units from the window's edges in pixels (16 px at 1080 lines and
  Medium, as MK8DX), the whole plate is inside the window, everything the mode draws (each triangle cut by its clip)
  stays on the plate within 1.5 px, and something is drawn in the plate's last 3 px on the right (it reaches the
  margin).
- `perf-golden`: four screens, each with one mode at the top right, on fixed numbers (`ui_perf_render.c`), drawn
  now against `docs/images/perf-golden.png`, with `ui-golden`'s tolerance.
- `ui-appliers`: the two rows set through the menu's interface reach the monitor (its mode and corner, and the ring
  turned on), and restoring the defaults turns it off.

![The golden picture](../../images/perf-golden.png)

The pictures: `uv run python tools/ui/render_pages.py` (`--golden` also replaces `perf-golden.png`) writes
`perf-<mode>.png` (the window's top right quarter at full size), `perf-over-menu.png` and the golden picture.

Game runs: the route `docs/dev/game/routes/perf-monitor-vk.txt` presses F10 four times, opens the menu, moves the
monitor and changes its mode through the rows, closes the menu and presses F10 twice more. The log names every change
and what the monitor then shows (`ui: performance monitor <mode> at <corner>: ...`, again every 10 s while shown), and
the end of the run gives its cost. Measured: `../../tested/settings.md` (rows `perf-monitor`, `perf-position`).

## Known problems

- While any overlay list is shown, the present thread shows the last picture again when no new frame came within
  10 ms (`vk_present.c` `next_frame`, `reshow`: meant for a paused game under the open menu). With the monitor always
  on, a frame that comes late by more than that gets the previous picture presented once more first. Measured in the
  proof runs (`../../tested/settings.md`); the fix (reshow only after a longer gap, or only for the menu's list)
  belongs to the Vulkan back end and is left to its developer.
- The GPU time ring of `vk_gputime.c` is written by the completion thread with plain stores and read by the monitor's
  thread (as `vk_present.c`'s frame table reads it): a value read during its write may be a frame's old or new time.
  It is a display value; the ring was not changed in this work (the back end is another developer's area now).
- The game thread's time needs the presenting thread to be the same one: the first frame after another thread
  presented shows none.
- A thread's name is the runtime's or the game's; a guest thread whose label has no name shows its label's first
  words.

## Code files

`runtime/ui/`: `ui_perf.c/.h` (the view), `ui_perf_model.c/.h` (the model and the source interface),
`ui_perf_source.c/.h` (the run's source), `ui_perf_render.c/.h` (the fixed numbers, the court, the pictures),
`ui_main.c` (the schedule, F10, the appliers, the end-of-run line), `ui_theme.h` (the `UI_PERF_*` tokens),
`ui_render.c` (the picture over the menu); `runtime/core/base/perf_frames.c/.h`; `runtime/gfx/backend/gfx_perf.c/.h`;
`runtime/gfx/vk/vk_gputime.c` (`vk_perf`); `runtime/core/base/mem_account.c` (`ma_gpu_memory`), `cpu_account.c`
(`ca_thread_cpu`, `ca_label`); `runtime/app/frames.c` (the push), `app/main.c` (`gfx_perf_set`);
`runtime/tests/test_perf.c`; `tools/ui/render_pages.py`; `docs/dev/game/routes/perf-monitor-vk.txt`.
