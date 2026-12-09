# What the performance monitor read (MK8DX's monitor, and where it came from)

Read 2026-12-08 for the on-screen performance monitor (`../dev/reference/perf-monitor.md`). Ideas and behaviour only:
no code, no text and no file of any source below was copied, and no line was translated from one.

## Sources

| Project | Where | Version or commit | Licence | Use |
|---|---|---|---|---|
| mk8-pc-recomp (MK8DX's recompilation, the owner's fork of totk-pc-recomp) | the owner's checkout (`<home>\MarioKart8DeluxeRecomp`), read in its working tree | commit 823045aeba9d33bbe545b3479e14b284b14b87bc, "Redraw the performance overlay after Longshot's FPS counter" (`runtime/perfmon.c/.h`, the `perf_*` functions of `runtime/ui/menu.cpp`) | GPL-3.0 (its `LICENSE`) | what it shows and how a player uses it, below. No code |
| Longshot (a static recompilation of another game) | the reference checkout under the main tree's `build/reference/longshot` (ignored by git) | 4d1e555f, the version MK8DX's notices name; `gpu/vk/fps_stats.h` read only to see how far MK8DX's monitor derives from it | GPL-3.0 | nothing: opened only to decide the provenance |
| SavageWindRecomp | named by MK8DX's `perfmon.h` and its notices | 575ad88e (as MK8DX names it) | MIT | not read: MK8DX says its machine sampling (NVML) came from there; v2 has no such sampling |

## Provenance

- MK8DX's repository is GPL-3.0 as a whole (its `LICENSE`).
- Its notices (`THIRD_PARTY_NOTICES.md`, the "Longshot FPS counter" row) say the monitor's levels, the graded number,
  the 1% low, the graph's fixed time slots and its scale, the dashed target line, the spike ticks and each frame's
  parts were taken from Longshot's FPS counter at 4d1e555f (`gpu/vk/fps_stats.h`, `vk_fps.cpp`, `vk_menu.cpp`,
  GPL-3.0-or-later) into its `perfmon.c/.h` and `menu.cpp`. Its `perfmon.h` header says the same, and that the file
  itself was adapted from SavageWindRecomp's `perfmon.h` (MIT; the NVML calls and the machine sampling loop, its
  notices' row above the Longshot one). Longshot's `fps_stats.h` has the same structure (a frame with its parts, a
  ring, fixed columns, the graph's top, a percentile, the rate's grade).
- So MK8DX's monitor is not the owner's own code free of other licences: it is GPL-3 code derived from Longshot's.
  The brief's rule then applies: none of it is brought. v2 stays MIT; moving it to GPL-3 would be the owner's
  separate decision, not taken here.

## What v2 took (behaviour, written anew)

- The five modes in the same order (off, fps, frametime, graph, full), F10 to step through them, the choice saved as
  the setting; four corners, the top right by default (Longshot's too); the distance from the window's edges,
  16 px of a 1080-line window (`menu.cpp` `perf_draw`: `safe = 16 * scale`, the text right-aligned on it, the scale
  following the window's height); only the number and the frame time while the settings menu is open.
- The rate over the last half second; a 1% low; a four-second graph with the 60 Hz line; the GPU's time per frame from
  timestamps; pipelines made over the graph's four seconds; RAM and video memory; the window; the GPU's name in the
  foot; the machine's numbers sampled twice a second and only in full.

## What v2 does its own way

Everything else: the ring (one writer, a sequence-lock read, `perf_frames.c`), the model's rules (`perf-monitor.md#what-each-number-means`:
the late frame counted, the 30 s lows with the 0.1% low, the graph as one bar per present as wide as its time, the
graph's top from the 95th percentile over fixed steps), the game thread's time, the process in cores and the busiest
threads, the look (the v2 theme's tokens, `ui_theme.h`), the drawing (the menu's own draw list, no Dear ImGui), the
texts (`assets/strings`, English and Brazilian Portuguese).

## What was not taken

MK8DX's and Longshot's code, texts, colours and layout values; the frame's split by cause (MK8DX counts its waits by
kind per frame in its kernel and renderer; v2 has no such counters); the vendor sensors (NVML, ADL, the system's GPU
counters) and the processor's temperature and load; the frame generator's lines and the picture lines (upscaler,
scene size, frame limit). Why each is absent: `perf-monitor.md#what-we-do-the-same-and-where-we-differ`.
