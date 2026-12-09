# The performance monitor

Numbers over the game at the top right of the window (another corner if you like): how many pictures a second the game makes, how long each one took,
and, if you want more, the graphics card, the processor and memory. It is off unless you turn it on.

![The monitor in full, top right](../images/perf-full.png)

(The pictures on this page are drawn by the program over a plain court, not taken from the game.)

## Turning it on

- Press **F10** while you play: each press shows the next mode, then off again (off, FPS, frame time, graph, full).
  The choice is kept for the next start.
- Or open the settings menu (F1, or Plus and Minus together on a controller), **Interface** tab,
  **Performance monitor**. **Monitor position** picks its corner of the window (top right unless you change it).
- Or start the program with `--perf-monitor graph` (or set `MTF_PERF_MONITOR=graph`), and `--perf-position
  bottom-left`.

While the settings menu is open the monitor becomes one short line above the menu's title (or below its buttons when
it sits in a bottom corner).

## The modes

| Mode | Shows |
|---|---|
| FPS | the frames per second, coloured green (57 or more), amber (40 or more) or red |
| Frame time | also the time of a frame, and how long the slowest 1% and 0.1% of the last 30 seconds' frames took |
| Graph | also the last four seconds: one bar per frame, as wide and as tall as its time; the dashed line is 60 a second |
| Full | also the graphics card's time per frame (a blue line on the graph), the game's main thread, the program's share of the processor, its busiest threads, new shader pipelines (ticks under the graph), memory and video memory, the window and V-Sync, the version and the graphics card |

| FPS | Frame time | Graph |
|---|---|---|
| ![FPS](../images/perf-fps.png) | ![Frame time](../images/perf-frametime.png) | ![Graph](../images/perf-graph.png) |

## Reading it

- The game aims at 60 frames a second, like the console. A steady 60 with a flat graph is the game as it should be.
- A tall bar in the graph is a frame that came late: a small hitch. A tick under the graph at the same moment means
  the graphics card had a new shader pipeline to make, which happens the first time a scene or effect is seen.
- In full, if the graphics card's time per frame is close to 16.7 ms, the card is the limit; if the game thread's time
  is, the processor is.

## What it costs

Off, nothing you can measure: the program checks one switch per frame. On, a few hundredths of a millisecond of the
processor per picture of the monitor, on a thread of its own, and the monitor drawn over each frame.

What the monitor does not show (the card's temperature, power and clock, the processor's temperature), and why:
`../dev/reference/perf-monitor.md`.
