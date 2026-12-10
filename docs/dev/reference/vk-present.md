# Vulkan presenting: the window, screenshots, frame statistics

## What it is

(Phase 5c.) How the Vulkan back end shows the game's frames: the presented texture taken in stream order, shown in
a window at the console's 60 Hz display times, saved as PNG screenshots on request, and measured frame by frame
(`runtime/gfx/vk/vk_present.c`, `vk_gputime.c`, `tools/gfx/frame_stats.py`).

## How it works

### The frame

`nvnQueuePresentTexture` becomes a job of its own (`vk-backend.md#threads`). The replay thread records in it a copy
of the presented texture (its crop) into one of four frame images the back end owns: the game may draw into its
window texture again as soon as the next present replaced it, so the picture must be taken in stream order. Raw
bytes are copied (an sRGB texture's stored values are what the console's display scans out); formats other than
8-bit RGBA/BGRA are converted by a blit. With all four frame images waiting to be shown the replay thread waits for
one (counted at the end: "waited for a free frame image N times").

The present thread waits for each frame's job to complete; then, in every present mode, it waits until the display
time the front end gave the frame (`frame-pipeline.md#pacing`: the window's 60 Hz slots), saves it when its number is
in `--shots`, and shows it.

### The window

Opened by the present thread on the first frame (`plat_window_open`), titled "mtf-recomp (Vulkan)", the picture's
size; it can be resized and keeps the picture's aspect ratio (black bars, a linear blit when scaled). Never
exclusive full screen; it does not capture the mouse or grab the keyboard (the pad comes from `input.md`). It opens in
front with the focus unless `--window-focus 0`, hides the pointer over the picture and keeps the display awake while
in front: `window.md`. A swapchain out of date
is made again. Closing the window ends the run (logged "the window was closed"; `app/main.c` first asks the game to
close and waits for its answer and for a save commit under way, 3 s at most: `window.md#closing`). `--window 0` draws off-screen (for screenshots and replays). The settings menu is drawn over the picture after
the blit (`ui.md#the-vulkan-overlay`): the swapchain's images are also colour attachments for it.

### Present mode

`present-mode` chooses how a picture handed to the swapchain reaches the monitor (`vk_present_mode.c`
`vk_present_mode_pick`, from the modes the surface offers, at each swapchain):

| Setting | Vulkan mode | Falls back to |
|---|---|---|
| `auto` (default) | MAILBOX: the newest picture at each refresh, no tearing, no queue | FIFO_RELAXED (a picture that missed its refresh shown at once), else FIFO |
| `fifo` | FIFO (V-Sync): each picture waits for the monitor's next refresh in a queue | (every surface has it) |
| `mailbox` | MAILBOX | as `auto` |
| `immediate` | IMMEDIATE: at once, may tear | as `auto` |

A mode the surface does not offer is said on the console and in the log (`vk present: present-mode immediate: this
surface does not offer IMMEDIATE (it offers FIFO, MAILBOX): MAILBOX instead`). Each swapchain's line names the mode,
the setting and why: `vk present: swapchain 2405x1353, 3 images, MAILBOX, BGRA8 (present-mode auto: auto: the newest
picture at each refresh, no tearing, no queue; the surface offers FIFO, FIFO_RELAXED, MAILBOX, IMMEDIATE)`.

In every mode the present thread first waits for the frame's 60 Hz display slot (`#the-frame`): the game's own clock
paces the pictures, so mailbox and immediate show them no more often than FIFO, and mailbox renders nothing it throws
away (why mailbox is the default, and the other projects' reasons: `docs/research/present-modes.md`). In a replay
(`replay.md`) the slots are 0 and only `immediate` plays unpaced. The setting is live: its applier
(`on_present_mode`) sets the present thread's copy and asks for the swapchain to be made again, which the present
thread does before the next picture (`vk-backend.md#settings-applied-at-once`). The old setting `vsync` is read as
`present-mode` (`1` as `auto`, `0` as `mailbox`: what it gave), from the command line, the environment and
`settings.toml`, which the next save rewrites with the new name (`settings.md#old-names`). On a Steam Deck under
gamescope choose `fifo`: v2 does not detect the Deck (`docs/research/present-modes.md#the-steam-deck-under-gamescope`).
Measured: `#measured` and `docs/tested/settings.md`.

### Frame pacing

Two waits put a picture on the console's 60 Hz grid: the game's `AcquireTexture` waits until the texture it is given
is off screen (its replacement's slot), and the present thread waits for each picture's slot (`#the-frame`). How even
the pictures come out is measured on the serve route: `tools/gfx/hw_measure.py --route serve` (a match's serves, the
steady match from 99 to 133 s) and `tools/gfx/pacing.py` on the run folders, which prints per run and as medians the
host present interval (mean, p50, p99, max, over 17 and 33.4 ms), the slot steps (one period, two: a picture held two
periods, other), the wait from a frame done to shown (p50, p99), the game's present before its slot, and the log's late
counts and swapchain line:

```
uv run python tools/gfx/hw_measure.py --route serve --label fifo --exe build/bin/avx2/mtf-recomp.exe --opt "--present-mode=fifo"
uv run python tools/gfx/pacing.py --group fifo=build/hw/fifo-serve/run1,build/hw/fifo-serve/run2 --group auto=...
```

### Full screen

The `fullscreen` setting, and F11 (which changes the setting through the menu: the same applier), makes the window
borderless over the whole monitor it is on, and back to the window it was (`plat_window_fullscreen`): never an
exclusive mode, so the desktop's resolution and refresh rate stay. The present thread changes the window's mode
(`window_mode`, before the next picture: it owns the window) and logs "the window is full screen (borderless, on its
monitor)" or "a window again"; the swapchain is then made again at the new size. `--fullscreen 1` starts so.

### Screenshots

`--shots "120,300"`, `"100-200"` or `"100-600/100"`: those frame numbers are read back after their job and written
as `<shot-dir>/<run>-fNNNNN.png` (RGB, alpha dropped: the display shows colour only). The frame number is the front
end's present count, the same as the frame tables' and `--vk-trace`'s.

### Frame statistics

- The end-of-run lines: frames shown, screenshots, dropped, present thread CPU; frame times over the run (mean,
  p50/p90/p99/max, frames over 17 ms); GPU work a frame (`vk gputime`: two timestamps around each job's command
  buffer, summed per frame).
- `<log>-vk-frames.tsv`, one line per frame shown: frame, display time, queued-to-done and done-to-shown times, the
  time shown, the frame's GPU work, and what the back end did since the previous line: pipelines made and their
  time, MiB of texture uploads, recording time, the game's waits for the GPU. That names a slow frame's cause.
- `tools/gfx/frame_stats.py <log> --scene name:first-last ... --hitches N` prints per scene: fps, frame-time
  p50/p90/p99/max, frames over 17/20/33 ms, GPU work mean and p99, the presenting (guest) thread's CPU time from
  `<log>-frames.tsv`, and the longest gaps with those columns.

## What the console does

The display scans out the presented texture at the next 60 Hz vertical blank after its work is done; the game's
`nvnWindow` paces it (present interval 1 here).

## What we do the same and where we differ

- Same: the picture is the game's own texture at its own size (2560x1440 here), raw bytes, shown at the console's
  display times. No upscaler, no resolution override, no HDR, no frame generation, no tone mapping.
- The window scales the picture to its own size (linear) when the two differ; screenshots are the picture itself.
- The console's display is FIFO on a 60 Hz TV. Here the default is mailbox (`#present-mode`): the monitor's refresh is
  not the console's, and a picture waiting for it in a queue only adds latency; the game paces itself at 60 Hz in every
  mode (its window's slots), so the frame rate does not rise (measured below).

### Measured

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
| `--present-mode auto\|fifo\|mailbox\|immediate` | how a picture reaches the monitor (`#present-mode`; default `auto`: mailbox where offered); live from the menu. `--vsync 0\|1` is its old name |
| `--fullscreen 0\|1` | borderless over the window's monitor; F11 and the menu change it while the game runs |
| `--shots`, `--shot-dir` | frames saved as PNG and where |
| `--frames N`, `--seconds N` | end the run after N frames or seconds |

## How to test it

`gfx-vk-replay` saves and checks its screenshot (`replay.md#the-self-test`). The live route with
`--shots 1500,2800,4600` gives the title, the practice court and the main menu; `frame_stats.py` on its log.

Self-tests without a GPU or a window (`runtime/tests/test_present.c`, `--selftest=present-mode` and so on):

- `present-mode`: the mode picked for each setting from the modes a made-up surface offers (mailbox, else
  FIFO_RELAXED, else FIFO; `fifo` always FIFO; a mode not offered falls back as `auto`), the reason given, the names.

The pacing on the monitor: `#frame-pacing` (a route run a side, alternating, 3 runs each).

## Known problems

- No full-screen mode, no window position saved, no output scaling choice: phase 6's present chain
  (`ARCHITECTURE.md` section 6) is not written.
- The window's close button ends the run (after the game's answer, `window.md#closing`); there is no pause.

## Code files

| File | Contents |
|---|---|
| `runtime/gfx/vk/vk_present.c` | frame images, the present thread, window and swapchain, screenshots, the frame table |
| `runtime/gfx/vk/vk_present_mode.c` | the `present-mode` setting: its values, the mode picked from what a surface offers, and why |
| `runtime/tests/test_present.c` | the present self-tests (`#how-to-test-it`) |
| `tools/gfx/pacing.py` | the frame-pacing figures of route runs (`#frame-pacing`) |
| `runtime/gfx/vk/vk_gputime.c` | GPU time per job and per frame, `--vk-trace`'s GPU marks |
| `runtime/platform/win32/plat_win32_window.c`, `runtime/platform/linux/plat_linux_window.c` | the window and its Vulkan surface |
| `tools/gfx/frame_stats.py` | per-scene statistics |
