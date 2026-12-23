# The performance monitor's layout, from Longshot's FPS counter

The owner asked on 2026-12-09 for the monitor "com o mesmo layout que o longshot, ou seja idêntico" (the same layout
as Longshot's, identical), at the top right as Longshot's. This page is the specification v2's monitor was made to:
each element of Longshot's counter as its source sets it, and whether v2's matches.

## The source and what was taken

- Longshot (GPL-3.0), the reference checkout `build/reference/longshot` at 802ab11 (2026-12-06; the shallow clone
  does not hold 4d1e555f). Read: `game/mods/fps-counter/src/counter.ts` (the head, the body, the plan of sizes),
  `graph.ts` (the graph), `main.tsx` (anchoring, the menu's banner, the size), `test/fps-counter.test.ts` (its fixed
  numbers: at 1080 lines, Auto size and the Medium menu, 1.35 px a point, the number 37.8 px, the margin 27 px),
  `strings/pt-BR.json` (the legend's Portuguese), and `gpu/vk/fps_stats.h`, `vk_stats.cpp`, `vk_fps.cpp` (how the
  numbers are measured and formatted).
- Read as a specification: the layout facts below (places, sizes, colours, formats, rules) were taken; no code, no
  function body and no data table was copied. v2's monitor is its own C (`runtime/ui/ui_perf*.c`) on its own counters.
- No picture of Longshot's counter is in the checkout (its 38 images at 802ab11 are branding, controller guides and
  the launcher's screens) and none was taken elsewhere: the match is verified against the source's numbers only (its
  test's numbers are checked by v2's `perf-place` self-test), not side by side with a picture of Longshot's.
- v2's monitor in the game, at every level, was looked at in window pictures at full size (2026-12-09, the runs in
  `../tested/settings.md#the-performance-monitor`); those pictures show the game and stay under `build/`.

## Sizes

`s` is the point: Longshot's Auto size, a 720th of the window's height times 0.78, 0.9 or 1.2 by the menu size
(Small, Medium, Large). `o`, the outline, is the larger of one pixel and one point.

| Element | Longshot | v2 |
|---|---|---|
| Levels, in order | Off, FPS, Frame time, Graph, Breakdown, Dev | matches (`perf-monitor`: off, fps, frametime, graph, breakdown, dev) |
| Level hotkey | the mod's setting | v2's F10 kept (the coordinator's instruction); it steps through the same levels in the same order |
| Corners, in order | top right (the default), top left, bottom right, bottom left; bit 0 left, bit 1 bottom | matches (`perf-position`) |
| Size | Auto: h / 720 x 0.78 / 0.9 / 1.2 by the menu size; fixed sizes 1, 1.5, 2 px a point (at most h / 720 x 1.3) | Auto matches (v2's `menu-size` row is the menu size); differs: no size row, so no fixed sizes |
| Margin | round(2.5 % of h) from the corner's two edges; 5 % at the Large menu | matches |
| Text sizes (points) | number 28, "FPS" and values 13, labels 12, frame-time row 17, a legend line 16, graph 50 high | matches |
| Graph width | 208 points; 280 from Breakdown | matches |
| Column width | the largest of: the graph + 36 points (from Graph), the 3-digit number's head, 150 points (from Frame time), the footer's lines; rounded up to 16 points | matches, plus one: from Frame time the column is never narrower than the frame-time line at its widest measured with v2's font, whose Latin is 10 % larger than Noto Sans' (`own-fonts.md`), so the line stays in the column |
| Font | the game's menu font, bold | differs: v2's own UI font (`own-fonts.md`), bold; the game's font is the game's |

## The head

| Element | Longshot | v2 |
|---|---|---|
| The number | the em top at the margin; each digit centred in a cell as wide as the widest digit; right-aligned before "FPS" | matches |
| "FPS" | 13 points, 4 points after the number, its em top 14 points under the number's, ending at the column's edge | matches |
| Outline of the number and "FPS" | 8 copies around it at `o`, #000000e6 | matches |
| Shadow of the other texts | a copy `o` down at the text's alpha x 210/255 and four diagonal copies at 0.8 `o` at x 160/255 (alpha at least 200) | matches |
| The number's colour | green #48ff6e at the FPS level; from Frame time graded against the target: at least 0.95 of the target's rate green, 2/3 amber #ffc83c, under that red #ff5f50 | matches |
| Text colours | values #f2f2f2, names, the 1% low and the footer #d2d2d2, "in parallel" and a count of 0 #9a9a9a | matches |
| The target | the frame rate cap's period, or with V-Sync on the display's refresh when slower | matches: the game's own 60 frames a second (it has no cap row; it asks a frame every 60 Hz period), or the PC display's refresh under the window with V-Sync on when slower (`plat_window_refresh_hz`) |
| The rate | the frames shown over each half second, read at a frame shown; the first reading gives none; held unless 0.75 away (Steady) | matches: read at the newest present once half a second passed (at the moment itself after a whole second with no present) |
| Nothing drawn | while the rate is 0 (no reading yet, or no frame) | matches |
| The frame-time row | 32 points under the number's top, right-aligned: "16.7 ms" (one decimal, none from 100), graded by its rate; 10 points; "1% low X ms" in the soft colour, "1% low -" without one | matches |
| The frame time | the mean of the half second's frames, made 4 times a second | matches |
| The 1% low | the mean of the slowest max(1, ceil(n / 100)) frames of the last 10 s | matches |
| Decimal point and units | "." always; "FPS", "ms", "1% low" not translated | matches |

## The graph (Graph and up)

| Element | Longshot | v2 |
|---|---|---|
| Place | 8 points under the head, the graph's box at the corner's edge (its left at the left corners) | matches |
| Columns | 64 of 62.5 ms (4 s), each its slot's slowest frame; a column's left edge at the edge plus its width x (3 - its age in slots): the two newest complete ones wait past the edge | matches |
| Area | under the line, #78e18c50 at the shape's top to #78e18c00 at the floor; none at Breakdown and Dev | matches |
| Bars | at Breakdown and Dev, each column's frame split into its seven parts, stacked bottom up (Game, Renderer, the main thread, the render thread, the GPU fence, the GPU present, Pacing) in the parts' colours at alpha #eb, the line drawn over them; with a render thread, a lane of its own 6 points under the graph, 30 high | differs: not drawn, as v2 does not measure the parts (below); the line is drawn alone where Longshot draws it over its bars, and no lane |
| Line | #82f096, max(1, 1.75 points) wide, over a dark copy #00000096 `o` lower and `o` wider | matches |
| Spikes | decided once per column: over twice the target and 1.5 times the usual column, or past the top: a dark disc of 2.2 points #00000078 and a red one of 1.6 points #f06455, 3 points over the graph | matches |
| Dots at Breakdown | over a column in which shaders were built or draws left out | matches |
| Floor | #ffffff3c, max(1, s) | matches |
| The target's line | a dark line #0000008c max(1, 1.25 points) wide under white dashes #ffffffe6 of 4 points every 7 | matches |
| Labels | 12 points bold, 5 points out from the graph (left of it at the right corners, right of it at the left ones), centred on their line: the target "16.7" (#ebebeb) and the top "33" (#c8c8c8; one decimal under 10) | matches |
| The top | twice the target, doubled while under 1.1 x the 90th percentile column, 4 x the target at most; up at once, down after 2 s | matches |
| Movement | the strip moves at every frame shown | differs: redrawn 30 times a second by the monitor's thread (it is not on the present path; `../dev/reference/perf-monitor.md#what-it-costs`) |

## The body (Breakdown and Dev)

| Element | Longshot | v2 |
|---|---|---|
| Legend rows | 6 points under the graph, 16 points each: Game, Renderer, "Waiting on", then indented 10 points Game's main thread, Render thread, GPU fence, GPU present, then Pacing | differs (2026-12-22): four rows, Renderer, GPU time, Game waits for GPU, Game to display, the ones v2 measures (below) |
| Dots | 6-point squares, radius 2 points, the parts' colours #60a0e8, #a0c8f5, #386cc4, #a884e6, #e8483c, #f69682, #787878 | matches |
| Names and values | names 12 points in the soft colour, 1 point lower; values 13 points, right-aligned | matches |
| Render thread lane | a "Render thread" heading and its parts, only when the renderer has a render thread measured | matches: not drawn (not measured: below) |
| GPU | a "GPU" heading (#ffffffc8), "in parallel" right in the dim colour; "GPU time  X ms  N%" (N: the GPU's time of the frame time, at most 100) | differs: a row of the parts, without the heading |
| Shaders built, Draws left out | a rule (#ffffff28, 3 points down, 6 points of room), then the two in halves (the left value 8 points short of the middle), red when above 0, dim at 0, over 4 s | matches |
| Translations | the legend translated (pt-BR: Jogo, Renderizador, Aguardando, Thread principal do jogo, ...) | matches, the same Portuguese words |
| Dev grid | a rule; VRAM a row of its own; then pairs: Textures and Uploads, Draws and Dispatches, Passes and Skipped, Slot waits and Submits, Write-backs and Pipelines; a line too wide for a half (past half the graph less 8 points; back at 0.85 of it) takes a whole row | differs: no Slot waits and Submits |
| Dev formats | VRAM "X of Y GB" (GiB, what the process uses of the driver's budget, red when over); Textures "N, X GB"; Draws, Dispatches, Passes, Skipped a frame; Uploads "X MB/s"; Pipelines the total; Slot waits, Submits "X.XX ms"; Write-backs "X MB" a frame; "-" at a first reading or after 2 s away; Skipped red when not 0 | matches |
| The PC's RAM and CPU | none | differs: two rows of their own under VRAM (where Longshot puts its "NR VRAM" row), the owner's later requirement that the monitor show the PC's own memory and processor: "RAM  X GB, PC Y of Z GB" and "CPU  N% of M logical CPUs" (`../dev/reference/perf-monitor.md#the-sources`) |
| Footer | at Dev: the version, the CPU, the GPU, the driver, then the render lines; 12 points in the soft colour at the corner's edge; lines dropped when the column is taller than the window | matches |
| Names in the footer | the CPU's without "(R)", "(TM)", " @ clock", " CPU", " Processor", "N-Core"; the GPU's without its marks and the driver's note in brackets | matches |
| Render lines | the upscaler's route; without one: "Resolution AxB to CxD (N%)" or "Resolution AxB (100%)", and "Upscaling: off (stretched)" or "Upscaling: off, no AA" | matches (v2 has no upscaler: these two forms) |
| Toggles | each Dev line and the footer at every level can be turned off | differs: no toggles; Longshot's defaults (all shown at Dev) |
| Frame generation line, NR time, NR VRAM | with frame generation, DLSS 5 | not applicable: v2 has neither |

## While the menu is open

| Element | Longshot | v2 |
|---|---|---|
| Place | the top right whatever the corner, the Frame time level at most | matches |
| Height | 10 points under the menu's banner, whose height is the larger of 52 menu units and the margin plus 36 (a menu unit: h / 720 x 0.78 / 0.9 / 1.2) | matches: the same height; on v2's menu it lands under the "game paused · tab" line, above the tabs' rule (`../images/perf-over-menu.png`) |

## The machine's figures

What Longshot's counter says of the machine: at Dev the video memory used of the driver's budget (`VK_EXT_memory_budget`,
"X of Y GB"), and in its footer the processor's, the GPU's and the driver's names. Nothing else: no GPU load,
temperature, clock or power, no RAM, no processor use (its `DevStats` and `SystemInfo` records have no such field).

v2 shows the same, each read from the PC (`../dev/reference/perf-monitor.md#the-sources`), and, by the owner's
requirement of 2026-12-09 that the monitor show the PC's own memory and data and not the Switch 2's, two rows Longshot
does not have, under VRAM: RAM (this process's private working set, then the PC's physical memory in use of its total)
and CPU (this process's share of all the PC's logical processors). Each was set beside Task Manager's figure at the
same moment (`../tested/settings.md#the-performance-monitor`).

The GPU's load, temperature, clock and power were weighed and are not shown, because Longshot's counter does not show
them. Where they would come from on Windows without a vendor library (facts from Microsoft's documentation, nothing of
it run in C here):

- **PDH** (`pdh.dll`, part of Windows): the counter sets "GPU Engine" (a utilization percentage per process and per
  engine: what Task Manager's GPU column adds up), "GPU Adapter Memory" and "GPU Process Memory" (dedicated and shared
  usage per adapter and per process). Its instance names carry the process id and the adapter's LUID. No temperature,
  clock or power. The Task Manager comparison read "GPU Process Memory" and "GPU Adapter Memory" through these
  counters (from PowerShell, .NET's `PerformanceCounter`).
- **D3DKMT** (`gdi32.dll`, the WDDM kernel thunks): `D3DKMTQueryStatistics` (each process's use of the memory
  segments, each engine's running time: the load), `D3DKMTQueryAdapterInfo` with `KMTQAITYPE_ADAPTERPERFDATA`
  (WDDM 2.4 and later: temperature, power, fan speed, memory clock, as Task Manager shows the GPU's temperature).
- Linux: no interface common to every GPU (amdgpu's sysfs `gpu_busy_percent` and `hwmon`; NVIDIA's own driver only
  through NVML, a vendor library): "not available" there.

If the owner asks for one of them, it would be a platform getter (`runtime/platform`, Windows through PDH or D3DKMT,
Linux "not available") with its own row, and a difference from Longshot's layout written here.

## What v2 does not measure, and what it would take

Until 2026-12-22 each showed "-" in its place, as Longshot shows a figure it does not have: eleven texts that never
changed. They are gone, and the parts v2 measured already for its frame table took their place. What is left:

- **The frame's parts** (Game, Renderer, the four waits, Pacing): each present would need the frame's time split by
  where it went: the game thread's own work, the back end's recording, the game thread's waits by kind (on its other
  threads' sync objects, on the GPU fence, on the present slot) and the pacing sleep. v2's kernel counts waits by site
  for the end-of-run report (`cpu_account.c`), not per frame by kind: it needs per-frame counters in the kernel's wait
  paths and in the Vulkan back end, written to the frame ring with each present.
- **The render thread lane**: v2's back end replays on its own thread; the lane needs that thread's time per frame
  split into recording, slot waits and idle.
- **Slot waits**: a timer around the back end's wait for a free frame slot, summed per frame.
- **Submits**: a timer around the queue submissions, summed per frame.
