# The graphics system and the display (nv, vi)

## What it is

The two SDK libraries the game calls before NVN: `nv::` starts the graphics system, `nn::vi` opens the display and
gives a layer's native window to NVN. On a PC the runtime is the NVN2 driver (`docs/decisions/0007-graphics-at-nvn2.md`),
so neither talks to a system service here: both are SDK overrides (`loader.md#sdk-overrides`), in
`runtime/sdk/override/ov_nv.c` and `ov_vi.c`.

## How it works

### The graphics system

- `nv::SetGraphicsAllocator(allocate, free, reallocate, user)`: the functions the driver would allocate its own memory
  with. Kept, never called (the driver's allocations are host memory). Fatal, as the console aborts, when called
  twice, after `InitializeGraphics`, or with a NULL function.
- `nv::InitializeGraphics(memory, size)`: on the console it aborts when called twice, then asks
  `nn::gs::sdk::CanBootWithRemoteMemory`; when the system can boot with its own memory (this game passes NULL, 0, so
  its console says yes) the block is not checked, otherwise it must be non-null, at least 32 KiB and 4 KiB aligned.
  Then `nn::gs::sdk::BootGraphicsSystem` opens the GraphicsSupervisor (appletOE `ISelfController` 2000). Here: the
  remote-memory answer, the same abort when called twice, and nothing booted. (`sdk+0x575420`, `sdk+0x575750` in
  1.1.1.)
- `nv::InitCheck()`: fatal when `InitializeGraphics` was never called (the console aborts).

### The display and its layers

- `nn::vi::Initialize`, `Finalize`: counted; `OpenDefaultDisplay` before `Initialize` is fatal.
- `OpenDefaultDisplay(Display **)`: the one display, the docked console's TV (a host object; the game only passes it
  back). `CloseDisplay` checks it.
- `CreateLayer(Layer **, Display *)`: up to 8 layers, each with a native window; more is fatal. `DestroyLayer` checks
  it. `GetNativeWindow(NativeWindowHandle *, Layer *)`: the layer's native window, an opaque handle that
  `nvnWindowBuilderSetNativeWindow` stores in the NVN window (presenting is NVN's: `frame-pipeline.md#presenting`).
- `QueryDisplayBufferMaxResolution(BufferMaxResolution *, const Display *)`: the largest swap chain the display takes,
  a u32: 0 720p, 1 1080p, 2 1440p, 3 2160p (nxnative's services notes), from the option `tv-lines`; another display
  than the default one gets result `0x272` and nothing written, as the SDK answers.

Measured: the boot's window is 3 textures of 2560x1440 (RGBA8 sRGB) with `tv-lines` 720, 1080, 1440 and 2160 alike;
whether the game reads the answer later, past the boot reached so far, is not known.

## Native render resolution

The menu saves the console mode (Game tab, Console), the output height (Graphics tab, Resolution) and the 3D scene
resolution (`scene-scale`, Graphics tab, Quality) for the next boot. 1440 lines is no menu value since plano-23, being
the game's own 2560 x 1440 ("Game original"); a `--output-lines 1440` is now refused by the row's check and read as
`game` (logged "cfg: output-lines=1440: not one of ...; using game"), the same picture. A chosen height sets the
renderer's 16:9 output in guest memory before it creates its layer. Its display-mode update then uses that size for
the scene. `scene-scale` decides the scene's share of it:

- `100` (the default since plano-23 stage 3a): the update uses 100 % in either console mode (the scale mode written
  0 when the game asks for its tier, `ov_resolution_query`).
- `game`: the game's own selection for the console mode, which can reduce the scene to 80 % or two thirds. Measured
  (`../../tested/README.md#video-settings-and-skipped-work`, plano-23 finding A): docked 2560x1440 into 2560x1440,
  the same as `100`; handheld 1920x1080 into 2560x1440 (2560x1440 with `100`). On a TV the console renders 80 % (2048x1152, nxnative, not compared yet); answering its scaling
  parameters so that `game` gives that is plano-23 stage 3b.

`scene-scale` replaced the switch `game-scene-scale` ("Original scene scale", on by default), which reads as its old
name (`settings.md#old-names`): on (1) is `game`, off (0) is `100`. The default moved with it from the game's choice
to 100 %: the same picture on a TV, the whole Resolution in handheld mode (plano-23 decision 5, owner 11/12; the
game's way stays a choice). The presentation window fits the finished image to the screen.

There is a second, independent scale decision after the display-mode update. In 1.1.1 the per-frame
controller at NRO +0x11a4360 receives the load sample at +0x11f9514. Losing focus selects a sample of
1000. The controller can step the live scene down as far as 40% even after the display tier chose 100%.
The next frames use the smaller viewport until enough low samples have accumulated. Returning from
the PC menu used to expose this recovery, including at native AA.

At 100% the verified layer publishes `rt_scene_scale_fixed`. The lifter keeps the original conditional
branch at +0x11a4378 and takes its existing exit (+0x11a48d4) also while that flag is set. The manifest
must match the NRO build ID, conditional target, return and exactly one site. Game scale keeps both
guest decisions. The explicit input size of a reconstruction method is applied separately. Neither
focus handling nor the game clock changes. The function that ends early there has a second job, the FXAA switch: at full
size, with the mode (+0x1BE8 of a view's post-process, `NRO+0x3EC1080`'s object +0x3788 and +0x3790) at 0, 31 steps of
load under 95 set it to 1. In a match of the Mushroom Cup at 100% it stayed at 1 in both views (2026-12-30, off-screen); a court
that starts with 0 (`NRO+0x1041840`, bit 3 of `NRO+0x3EC0BA4`) has not been met. See Known problems and the [measurements](../../research/rendering-performance-20261217.md#returning-from-the-pc-menu).

The 1.1.1 NRO build ID and the two caller offsets guard these overrides. The layer caller has completed the
renderer dimensions and their halves. The mode-update caller has a width/height pair and a mode index. The
original paths and offsets were checked against the local lifted functions. The previous project's
`ov_resolution.c` at `cf470a7` identified those fields. Above 2160p this specific caller receives a PC display
tier above the console's table. It keeps the supplied dimensions. Other VI queries keep the normal SDK tiers.
With `--vk-trace N` or `--vk-trace-shots 1`, the layer log records the game's dimensions before applying output settings.
The layer log says "video: renderer output WxH, scene scale game" (or "100%"; before stage 3a "automatic"). The
Vulkan log reports the source and target dimensions actually used by the scene composite.

## Wide pictures

`aspect-ratio` (Graphics tab, Resolution; the next start) draws the game in a picture wider than the console's 16:9:
`21x9` is 43:18 (3440 x 1440), `32x9` 32:9, `auto` the shape of the monitor the game opens on, never narrower than 16:9
nor wider than 32:9 (`runtime/core/base/picture_shape.c`). `game`, the default, changes nothing: every answer below is
the game's own. The number of lines stays `output-lines`; the width is a multiple of 8.

The renderer's size is written as for [another resolution](#native-render-resolution). The game works out its cameras'
aspect from it, so the 3D scene shows more at both sides, the height the same. Its 2D was made for 16:9, and most of it
stretches or lands elsewhere. What the generated code asks the runtime (offsets of the 1.1.1 NRO; rows and checks in
`recomp/versions.py` and `recomp/sites.py`, answers in `runtime/sdk/override/ov_shape.c`):

| Rows | Where | What changes in a wide picture |
|---|---|---|
| `LAYER_SHAPE_SITES` | the function that draws a layer of the 2D, +0x11DA0C0 | The game already fits the match's 2D in the middle 16:9. The menus, pause and messages (kind 0x101) and split screen's scores (0x102) are fitted too, and the two kinds that lie over everything: the notice about the controllers (0x10B, `layout/nxt/rm_on_popup`: a 1920 x 1080 shade and a 1301 x 716 window) and the loading ball (0x10C, `ral_loading`: 73 units in the bottom right corner), both laid out for 1920 x 1080 (read in the layouts, 2026-12-30). |
| `LAYER_RECT_SITES`, `LAYER_SIDE_SITES` | the same function | The game fits a layer in a player's view: in split screen the left half. The four kinds above belong to both players, so they get the whole picture, and their 3D models and backdrops are drawn for neither view alone. |
| `HUD_WIDTH_SITES` | 46 places that turn a point of the court into one of the 2D | Names, prompts and marks follow the player: the sum uses the width of the middle 16:9. Two of them, the score over the target of Adventure's disc game (`0x9F0D20`) and the balloon over a character (`0x9A3864`), were added on 2026-12-30 from the code and not seen in a wide picture yet. |
| `PANE_SCALE_SITES` | +0x11D9760, the 3D models inside the 2D | Their distance from the centre and their width are scaled to the middle 16:9 (the talking flower). |
| `MOVIE_DRAW_SITES` | the two full-screen films' jumps to the player | The film is drawn in the middle 16:9 between black bars (`runtime/gfx/nvn/nvn_wide.c`). The small films of the menus have another caller and stay as they are. |
| `BANNER_TEXT_SITES` | +0x87360, a text of the 2D | A banner (kind 0x2D, the racket's name in the introduction) keeps its strip from edge to edge; only its words are drawn in the middle 16:9. |

The pictures on the stadium's screens (kind 0x107) are left alone: fitted, they go black. With four views the game draws
a fitted layer another way, and the shared layers are left as the game has them.

The idea of a wide option is mkw-recomp's; none of its code is here, the two games' 2D having nothing in common.

## What the console does

`nv::InitializeGraphics` boots the graphics system (GSV, `nvsrv`); `nn::vi` opens a session to the display service,
creates a managed layer and returns its native window (a binder to the compositor's buffer queue), which the driver
uses to queue the window's textures.

## What we do the same and where we differ

- Same: the call order rules and their aborts; the remote-memory path this game takes; the display answer for the
  configured TV.
- Different: no service is opened, so the console's IPC for these libraries (GSV, `vi:u`, the binder) never happens;
  the game's graphics allocator gets none of the driver's requests.

## Options

| Option | Variable | Default | Meaning |
|---|---|---|---|
| `tv-lines` | `MTF_TV_LINES` | 1440 | the docked console's TV output: 720, 1080, 1440 or 2160 lines (what `QueryDisplayBufferMaxResolution` answers) |

## How to test it

- Self-test `gfx-sdk-overrides` (`runtime/tests/test_gfx.c`): the allocator and `InitializeGraphics(NULL, 0)` accepted,
  `InitCheck` after it; `vi` initialized, the display opened, `QueryDisplayBufferMaxResolution` 2 at 1440 lines and
  `0x272` with nothing written for another display; a layer and its native window; destroy, close, finalize.
- Self-test `wide-picture` (`runtime/tests/test_app.c`): the widths of each `aspect-ratio` value, and each answer of
  `ov_shape.c` in a 16:9 and a 32:9 picture. `tests/test_gen.py` emits and compiles every row's code and refuses rows
  that are not what they say.
- A wide picture in the game: `routes/tournament-vk.txt`, and the two `split-screen-player-*-vk.txt` for two players,
  in 16:9 and with `--aspect-ratio 21x9`, comparing pictures of the same frames. Checked 2026-12-22 on Windows, RTX
  5080: [what was seen](../../tested/settings.md#a-picture-wider-than-169).
- Self-test `gfx-nvn-procs`: every `nv::` and `nn::vi` entry is in the override registry.

## Known problems

- The fatal paths (called twice, NULL allocator, a stale layer) end the run and are not exercised by a self-test.
- Assumption: the tier numbers of `BufferMaxResolution` (nxnative); not seen on a console here.
- A wide picture was not seen on a real ultrawide monitor, in Adventure's films, with four players or in the console's
  own applets. The words of a banner other than the racket's name, if one exists, were not looked for.
- FXAA with the fixed scene scale, **not settled**: the mode starts at 1, and the match's camera setup (`NRO+0x1041840`)
  writes 0 only while bit 3 of the byte `0x3EC0BA4` is set. The console would then turn it on again after 31 steps; here
  only a replay does (`0x10DEBE0`). Whether that bit is ever set was not found in the code. To settle it: in a match on
  each court with `scene-scale` 100, read `0x3EC0BA4` and the mode from the first serve to the third point. Bit 3 clear
  and the mode 1 everywhere: no defect. The mode 0 past the first 31 steps: the picture lacks the console's FXAA, and the
  early exit must keep that switch.
- The console profile is selected at startup. Physical docking during play is not modelled.

## Code files

`runtime/sdk/override/ov_resolution.c`, `ov_shape.c`, `ov_nv.c`, `ov_vi.c`, `overrides.c/.h`; `runtime/core/base/picture_shape.c/.h`;
`runtime/gfx/nvn/nvn_wide.c`; `runtime/tests/test_gfx.c`, `test_app.c`.
