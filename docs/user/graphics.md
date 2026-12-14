# Graphics

`--gpu vulkan` (or `MTF_GPU=vulkan`) draws the game on your graphics card with Vulkan; without it the game runs with
no picture (`null`, for tests). You need a GPU and driver with Vulkan 1.3; NVIDIA, AMD and Intel are meant to work
alike, but only an NVIDIA RTX 5080 has been tried so far (`docs/tested/README.md`).

## The picture

The game draws its own picture at its own size (2560x1440), as on the console, unless the menu's Graphics tab,
Resolution, asks for another size (1280 x 720 to 7680 x 4320: the game then draws at that size itself); no upscaling
yet (below), no HDR, no frame generation. The 3D scene uses the whole of that size; Graphics, 3D scene resolution, Game
original instead lets the game pick a smaller scene the way the console does (in handheld mode, three quarters). It is shown in a window
you can resize; the picture keeps its shape (black bars around it). The window opens as large as the picture, or as
large as fits your screen; the menu's Display tab, Window size, gives it a size in pixels instead (at once), and a size
you drag it to is kept for the next time. It opens in front of your other windows, so a controller works at once without
a click. It goes full screen (borderless) only when you ask (F11 or the menu's Display tab, Full screen) and never
captures your mouse or keyboard. While you play, the mouse pointer hides over the picture as soon as you use a
controller or leave the mouse still for 2.5 s (moving it brings it back), and on Windows the screen does not dim or go
to sleep while the game's window is in front: the menu's Display tab, While you play, turns either off. Closing the
window ends the game.

## Upscaling

To get **DLSS** (Windows or Linux x86-64) or **FSR** (Windows x86-64), request the engine during setup.
The command-line runner prints the vendor licence link. In a front end with licence boxes, check the box only
after reading and accepting the terms. The game stays
ready if you decline or the connection fails. Run setup again later to retry. Start the game again after adding
the files so Graphics can check the engine and driver.

From a checkout, rerun `uv run python tools/setup/run.py --install "INSTALL" --vendor dlss` against the same
installation and data folder. On first preparation also pass `--game "COPY"`. The runner lists the files, total
size and licence link. If you accept, repeat the command with `--accept-licenses nvidia`. For FSR use
`--vendor fsr` and AMD's acceptance `--accept-licenses amd`. Requesting neither downloads nothing.
Setup keeps the files and licence in `vendor-libs` beside the game. If setup reports a hand-installed file,
move it aside to opt into the pinned download. To remove setup's copies use `--vendor none --remove-vendor`.

The menu's Graphics tab has an Upscaling section, as PC games do:

- **Upscaler**: Game original (the default: the game's own picture), NVIDIA DLSS or AMD FSR. The menu offers DLSS or
  FSR only once the game has checked, as it starts, that it runs on your PC; the launcher cannot check and lists all
  three. Below its help, one line per engine says what it does in this run: checking, can run here (with its model
  or version), chosen and ready, drawing, its files not installed (the setup program downloads them into the
  `vendor-libs` folder beside the game once you accept NVIDIA's or AMD's licence), or why it cannot run here (the
  graphics card, the driver, the system; the log has the details). An engine you chose that cannot run (after you
  change graphics card, say) gives the game's own picture; your choice stays saved, and its line says so.
- **Upscaler quality** (with DLSS or FSR): the size the 3D scene is drawn at before the upscaler rebuilds it at the
  full size, shown with each choice ("Balanced · 1114 × 626"). Native is the full size: DLAA with DLSS, Native AA
  with FSR. The size is the engine's own answer once it runs here, and the makers' published shares before that.
- **DLSS model** (with DLSS, where it runs): which of NVIDIA's models it uses; the driver's choice by default.
- **Sharpness** (with FSR): 0 to 100 %, 0 by default. DLSS has no sharpening setting: NVIDIA's DLSS 310 does not
  support one.

All four take effect the next time the game starts. **In this version no engine draws yet**: the game's scene does
not hand the upscalers the motion and depth they need, so the picture stays the game's own whatever you choose, and
Anti-aliasing (FXAA) works the same with or without one. Only an NVIDIA RTX 5080 has run the checks so far.

### Anti-aliasing

In Graphics, the two anti-aliasing controls switch immediately. Enabling FXAA switches SMAA off. Choosing Low,
Medium or High under SMAA turns FXAA off. Turning the active filter off leaves both off. The developer performance
monitor shows the current filter and the SMAA level in its AA field.

## Options

| Option | What it does |
|---|---|
| `--present-mode fifo` (default) | the menu's Display tab, V-Sync, On: each frame waits for your monitor's next refresh, as the console's display does (choose this on a Steam Deck in Game Mode) |
| `--present-mode mailbox` | V-Sync, On, newest picture (Mailbox): each refresh shows the newest frame, without tearing and without waiting in a queue; where your driver lacks it, as `auto` |
| `--present-mode immediate` | V-Sync, Off, can tear: each frame at once |
| `--present-mode auto` | V-Sync, Automatic: mailbox where your driver has it; else the closest your driver has |
| `--slot-phase fixed` (default) | the menu's Advanced tab, Picture timing, Console clock: each finished picture waits for the next turn of a fixed 60 Hz clock, as the console's display does (0 to 17 ms, by chance) |
| `--slot-phase follow` | Picture timing, Follow the game: the 60 Hz turns move, at most a quarter of a millisecond a frame, to just after the game sends each picture, so a ready picture waits less; not yet measured on a monitor that is on, so not the default |
| `--precise-wait 1` (default) | the game's waits between frames end on time (a timer kept for the purpose, then a short busy wait), at the cost of a little processor time; it made frames more evenly spaced when measured with mailbox, and that was not shown with FIFO |
| `--precise-wait 0` | the waits the console build used: they end up to a millisecond late |
| `--vsync 1` / `--vsync 0` | the old name of the above: `1` is `fifo`, `0` is `mailbox` (a settings file with `vsync` keeps working and is rewritten with `present-mode`) |
| `--upscaler game` (default), `dlss`, `fsr` | the menu's Upscaler; `--upscale-quality`, `--dlss-model` and `--upscale-sharpness` its other rows. `--upscaler copy` is a diagnostic (a 1:1 copy of each view). The old name `--vk-view-provider` still works (`off` is `game`) |
| `--vk-devices` | lists your Vulkan GPUs and says whether each can run the game, and why not |
| `--vk-device N` | draws with GPU number N of that list (default: a dedicated GPU first) |
| `--window-size 1920x1080` | the window's picture area in pixels, `640x360` to `7680x4320` (default `auto`: the picture's size, made smaller to fit the screen); the menu's Window size. Made smaller, keeping its shape, where the screen is smaller |
| `--window 0` | no window (for screenshots only) |
| `--window-focus 0` | the window opens behind what you are using, without taking the keyboard (for automated runs) |
| `--cursor-hide 0` | the mouse pointer always shown over the game |
| `--keep-awake 0` | the screen dims and sleeps on the system's power settings even while you play (Windows) |
| `--shots 120,300` | saves those frames as pictures in `build/screens` (`--shot-dir` changes the folder) |

## If something is wrong

- "lacks ..." when the game starts: your GPU or driver misses something the game needs; the message names it. Update
  the driver, or pick another GPU with `--vk-device`.
- The first time a scene appears it can take a moment longer: the GPU's pipelines are being made and are kept on
  disk (`build/cache`) for the next time.
- The log (`build/logs`) says which GPU was chosen and every feature it lacks, with what the game does instead.
- The picture freezes and, two minutes later, the game closes by itself: the game got stuck, and the program wrote
  what each of its threads was waiting for in the log (`watchdog: no frame presented ...`) before closing it. That log
  is what a bug report needs. `--hang 0` keeps a stuck game open; `--hang N` waits N seconds. The settings menu's
  time never counts.

## Known limits

- The practice court's grass may look flatter than on the console: the game's tessellated grass is never drawn
  there, and why is not known yet.
- No exclusive full-screen mode: full screen is a borderless window over the whole monitor (the display's mode is
  never changed).
