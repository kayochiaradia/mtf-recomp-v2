# Graphics

`--gpu vulkan` (or `MTF_GPU=vulkan`) draws the game on your graphics card with Vulkan; without it the game runs with
no picture (`null`, for tests). You need a GPU and driver with Vulkan 1.3; NVIDIA, AMD and Intel are meant to work
alike, but only an NVIDIA RTX 5080 has been tried so far (`docs/tested/README.md`).

## The picture

The default output is 2560 × 1440. **Graphics > Resolution** changes it from 1280 × 720 to 7680 × 4320.
With **Game original** or **Off**, the 3D scene uses the full output by default. The **3D scene resolution**
row lets you keep **100%** or use the game's own scale. At 100% the scene stays at full resolution
when you close the PC menu. At the game's scale it can get smaller under load or when the game loses
focus, then recover over several frames. With a temporal method, **Mode** sets the scene size.
Frame generation is off until you turn it on.

The game runs in a window
you can resize; the picture keeps its shape (black bars around it). The window opens as large as the picture, or as
large as fits your screen; the menu's Display tab, Window size, gives it a size in pixels instead (at once), and a size
you drag it to is kept for the next time. It opens in front of your other windows, so a controller works at once without
a click. It goes full screen (borderless) only when you ask (F11 or the menu's Display tab, Full screen) and never
captures your mouse or keyboard. While you play, the mouse pointer hides over the picture as soon as you use a
controller or leave the mouse still for 2.5 s (moving it brings it back), and on Windows the screen does not dim or go
to sleep while the game's window is in front: the menu's Display tab, While you play, turns either off. Closing the
window ends the game.

## Frame rate

**Known problem:** below and above 60 fps there are still problems. 60, the default, is the recommended value.

In **Display > Sync**, set **Game speed** to **Real time** and **Game frame rate cap** to **120** to let a
match run above 60 fps. Higher caps go up to **240**. At 120 fps the PC has 8.33 ms per picture, and at
240 fps it has 4.17 ms. With V-Sync the monitor also limits how many pictures you see. The game lowers
the rate when the PC falls behind and raises it again when there is room. The cap is a maximum. Menus, loading and pause stay at or below 60. Rates above 60 are experimental.

At **30** the match still takes 60 steps per second and shows one picture every two steps. Motion updates
about every 33 ms instead of every 17 ms at 60. The cap leaves resolution and anti-aliasing settings alone.
For smoother motion, try **60** or higher. See [the display options](settings.md).

## Frame generation

**Display > Sync > Frame generation** shows pictures made between the game's own, so motion looks smoother on a display
faster than the game. It works on any graphics card and with any upscaling method, and changes while you play.

- **Automatic** makes as many pictures as fit your display: 2x for a game at 60 on a 120 to 165 Hz display.
- **2x**, **3x** and **4x** set the most. Fewer are made when the display cannot show them, and none on a 60 Hz display
  with the game at 60.
- Made pictures need room on the display. With a **frame rate cap** above 60 the match then runs at most at half your
  display's rate: 82 on a 165 Hz display, shown as 164. If your PC holds the full rate on its own, leave frame
  generation off: real pictures answer faster and look cleaner.
- The controls answer a little later (about 8 ms at 60 with 2x), and small fast things such as the ball can blur.
- The performance monitor shows the pictures on screen, and under them the game's own rate: 120, then **Base 60**.

## Upscaling

To get **DLSS** (Windows or Linux x86-64) or **FSR** or **XeSS** (Windows x86-64), request the engine during setup.
The command-line runner prints the vendor licence link. In a front end with licence boxes, check the box only
after reading and accepting the terms. The game stays
ready if you decline or the connection fails. Run setup again later to retry. Start the game again after adding
the files so Graphics can check the engine and driver.

From a checkout, rerun `uv run python tools/setup/run.py --install "INSTALL" --vendor dlss` against the same
installation and data folder. On first preparation also pass `--game "COPY"`. The runner lists the files, total
size and licence link. If you accept, repeat the command with `--accept-licenses nvidia`. For FSR use
`--vendor fsr` and AMD's acceptance `--accept-licenses amd`. For XeSS use
`--vendor xess` and `--accept-licenses intel`. These downloads are optional.
Setup keeps the files and licence in `vendor-libs` beside the game. If setup reports a hand-installed file,
move it aside to opt into the pinned download. To remove setup's copies use `--vendor none --remove-vendor`.

Open **Graphics > Anti-aliasing and upscaling > Method**. Changes to the method, mode, DLSS model and FSR
sharpening apply on the next start. You can keep playing and restart later.

- **Game original** is the default. It uses your [FXAA or SMAA settings](#anti-aliasing).
- **Off** disables both filters and all temporal methods. Switch back to Game original to recover your saved
  filters. Choose 100 % scene resolution too if you want every scene pixel drawn at output size.
- **Automatic** selects the GPU maker's method when available. If it cannot run, you get the original picture.
- Choose a compatible method directly to see its own controls. The game checks the selected GPU, driver
  and installed libraries before offering a method. Moving the settings file to another PC keeps the old
  preference on disk. The menu shows Game original if the saved method is unavailable.

| Method | Where the game offers it after a successful check | Full resolution under Mode | Other control |
| --- | --- | --- | --- |
| NVIDIA DLSS / DLAA | NVIDIA | [DLAA](../images/menu-dlaa.png) | DLSS model, driver choice by default |
| AMD FSR | Compatible AMD, NVIDIA and Intel GPUs | [FSR Native AA](../images/menu-fsr-native.png) | FSR sharpening, 0 to 100 % |
| Intel XeSS | Any GPU where XeSS's own check succeeds (tested on Intel's SDK with an NVIDIA GPU only; AMD and Intel GPUs not tested) | [XeSS Native AA](../images/menu-xess-native.png) | None |

**Mode** starts at native AA. Quality, Balanced, Performance and Ultra performance render the 3D scene with
progressively fewer pixels. Check the size beside the mode. The score and menus stay at output resolution.
The developer performance monitor shows which method actually ran and the input and output sizes. Supported
3D scenes use one temporal method at a time. The original path handles videos, character selection, transitions
while a method starts, and views without reliable camera and depth data.

**After a point in Free Play**, the game can briefly blend the outgoing picture into the next one.
This also happens with Method set to Off. The [measured transition](../research/rendering-performance-20261217.md#free-play-after-a-point)
lasted about a third of a second. A persistent trail during a rally is a separate symptom.

The static launcher offers Game original, [Off](../images/menu-aa-off.png) and Automatic. Use the in-game
menu for GPU-specific choices. Only an RTX 5080 has been tested on physical hardware so far.

### HDR

The game uses high dynamic range lighting in the 3D scene. It maps this to an eight-bit SDR picture
before presenting it. The PC port sends that picture to the display in SDR, including on HDR monitors.
There is no native HDR output switch in the settings.

### Anti-aliasing

Under **Game original**, the two filter controls switch immediately. Enabling FXAA switches SMAA off. Choosing Low,
Medium or High under SMAA turns FXAA off. Turning the active filter off leaves both off. The developer performance
monitor shows the current filter and the SMAA level in its AA field.

### DLSS 5

DLSS 5 is NVIDIA's neural model. It adds detail to characters and surfaces, and costs a lot of GPU time. NVIDIA's file
runs on RTX 50 GPUs. The game does not include or download it.

1. In the launcher, open **Graphics** and use the button of the **DLSS 5** card to choose your own `nvngx_dlssnr.dll`.
   Or put it in the `vendor-libs` folder beside the game yourself, next to `nvngx_dlss.dll`.
2. Start the game and choose DLSS, FSR or XeSS under **Graphics > Anti-aliasing and upscaling**.
3. Turn on **DLSS 5** under **Graphics > Neural rendering**. The section appears only when your PC can run the file.
   In the launcher it appears after the game has run once with the file: close the launcher and open it again.

The defaults keep the game's own colours. **Style** and the strengths change the look more. **Model resolution** is the
setting that changes the speed most: at its default the model took 2 ms a frame on an RTX 5080 at 2560x1440.

### Optional scene effects

These four settings start off. Under **Graphics > Quality** you can enable the following effects.

- **Anisotropic filtering** improves detail on repeating surfaces viewed at an angle, up to 4x where available.
- **High resolution shadows** doubles each side of compatible shadow maps. Restart to apply. Turn this off first
  if video memory is tight.
- **Ambient occlusion (GTAO)** adds contact shadows when the renderer can match the scene to its depth data.
  The effect is approximate and can darken some edges.

Under **Graphics > Anti-aliasing and upscaling**, select Game original, choose a SMAA level and enable **Scene-only SMAA** to leave the scoreboard
and text sharp. A scene the renderer does not recognise stays unfiltered with this option on. Turn it off to
smooth the whole picture again. The graphics menu itself always stays outside the filter.

The 3D scenes in Adventure, practice, doubles and tournament can use the same effects. Prerecorded movies
have no 3D depth of their own. Results can vary by camera and scene.

## Options

| Option | What it does |
|---|---|
| `--present-mode fifo` (default) | the menu's Display tab, V-Sync, On: each frame waits for your monitor's next refresh, as the console's display does (choose this on a Steam Deck in Game Mode) |
| `--present-mode mailbox` | V-Sync, On (Mailbox): each refresh shows the newest frame, without tearing and without waiting in a queue; where your driver lacks it, as `auto` |
| `--present-mode immediate` | V-Sync, Off, can tear: each frame at once |
| `--present-mode auto` | V-Sync, Automatic: mailbox where your driver has it; else the closest your driver has |
| `--slot-phase fixed` (default) | the menu's Advanced tab, Picture timing, Console clock: each finished picture waits for the next turn of a fixed 60 Hz clock, as the console's display does (0 to 17 ms, by chance) |
| `--slot-phase follow` | Picture timing, Follow the game: the 60 Hz turns move, at most a quarter of a millisecond a frame, to just after the game sends each picture, so a ready picture waits less; not yet measured on a monitor that is on, so not the default |
| `--precise-wait 1` (default) | the game's waits between frames end on time (a timer kept for the purpose, then a short busy wait), at the cost of a little processor time; it made frames more evenly spaced when measured with mailbox, and that was not shown with FIFO |
| `--precise-wait 0` | the waits the console build used: they end up to a millisecond late |
| `--cpu-priority focus` (default), `normal`, `always` | the game goes ahead of other programs for the processor while you are playing it, never, or also in the background (Windows) |
| `--vsync 1` / `--vsync 0` | the old name of the above: `1` is `fifo`, `0` is `mailbox` (a settings file with `vsync` keeps working and is rewritten with `present-mode`) |
| `--upscaler game` (default), `off`, `auto`, `dlss`, `fsr`, `xess` | Method, with `--upscale-quality`, `--dlss-model` and `--upscale-sharpness` its other rows. `--upscaler copy` is a diagnostic (a 1:1 copy of each view). The old name `--vk-view-provider` still works (`off` is `game`) |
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
