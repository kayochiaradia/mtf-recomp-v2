# The performance monitor

Numbers over the game at the top right of the window (another corner if you like), laid out like Longshot's FPS
counter: how many pictures a second the game makes, how long each one takes, and, if you want more, a graph of the
last seconds, the graphics card's time, your PC's memory and processor. It is off unless you turn it on.

![The monitor at Dev, top right](../images/perf-dev.png)

(The pictures on this page are drawn by the program over a plain court, not taken from the game.)

## Turning it on

- Press **F10** while you play: each press shows the next level, then off again (off, FPS, Frame time, Graph,
  Breakdown, Dev). The choice is kept for the next start.
- Or open the settings menu (F1, or Plus and Minus together on a controller), **Interface** tab,
  **Performance monitor**. **Monitor position** picks its corner of the window (top right unless you change it).
- Or start the program with `--perf-monitor graph` (or set `MTF_PERF_MONITOR=graph`), and `--perf-position
  bottom-left`.

While the settings menu is open the monitor shows only its top lines, at the top right under the menu's title.

## The levels

| Level | Shows |
|---|---|
| FPS | the frames per second |
| Frame time | also the time of a frame and the "1% low" (the slowest 1% of the last 10 seconds' frames); the number turns amber or red when the game runs below its pace |
| Graph | also the last four seconds of frame times; the dashed line is the pace the game aims for, a red dot a hitch |
| Breakdown | also where a frame's time goes (coloured bars and a list: the game, the renderer, what it waited for, the graphics card), pipelines built and draws left out in the last four seconds |
| Dev | also video memory, your PC's memory and processor use, the renderer's counts, and the version, processor, graphics card, driver and picture size |

| FPS | Frame time | Graph |
|---|---|---|
| ![FPS](../images/perf-fps.png) | ![Frame time](../images/perf-frametime.png) | ![Graph](../images/perf-graph.png) |

| Breakdown | Dev |
|---|---|
| ![Breakdown](../images/perf-breakdown.png) | ![Dev](../images/perf-dev.png) |

## Reading it

- The colours and the dashed line follow the pace the game aims for: in a match your **frame rate cap**, in the menus
  and films 60. With V-Sync on and a slower display, the pace is the display's.
- With frame generation the large number is the pictures you see, and the line under it the rate the game itself makes.
- The coloured parts add up to one frame. **Pacing** is spare time: the game waited for its turn. Much time under
  **Waiting on: GPU** means the graphics card is the limit; under **Game**, **Game's other threads** or **Render thread**,
  the processor is.
- **GPU time** is the graphics card's work a frame. Amber means it holds the frame rate: a lower picture size or upscaling
  helps. **DLSS 5** is that feature's part of it. **Game to display** is how long a picture
  takes from the game to your screen; your screen's own delay comes on top.
- A red dot marks a late frame. Breakdown and Dev also mark intervals when the renderer had to build a pipeline
  or leave out a draw. **Pipelines built** counts new combinations of shaders and drawing settings made during
  rendering in the last four seconds. A shader translated at installation can be part of many such combinations.
  Preparation at startup is outside this count.
- The memory and processor figures are your PC's, read from Windows (or Linux), never the console's: **RAM** is what
  this program holds in your PC's memory (Task Manager's "Memory" column for it), then how much of your PC's memory is
  in use, of its total (Task Manager's "In use" is a little lower: it leaves out memory waiting to be written to disk);
  **CPU** is this program's share of your whole processor (100% would be every logical processor busy); **VRAM** is
  the video memory it uses, of what the graphics driver lets it use now (a little less than the card's size).
- A "-" means there is no figure yet, for example in the first half second.

## What it costs

Off, nothing you can measure: the program checks one switch per frame. On, its own thread draws it a few times a
second and the picture carries it; measured: `../dev/reference/perf-monitor.md#what-it-costs`.

What the monitor does not show (the graphics card's load, temperature, power and clock, the processor's temperature)
and why: `../dev/reference/perf-monitor.md#the-sources`.
