# Neural rendering (DLSS 5)

## What it is

DLSS 5 is NVIDIA's neural rendering model, feature 18 of NGX. It adds detail to characters and surfaces of the finished
3D scene. The game has nothing like it: it is an extra, off by default. The console has no such pass.

## When it runs

All of these: the player's own `nvngx_dlssnr.dll` in `vendor-libs/` or beside the executable (never shipped nor
downloaded), NGX offering it on this GPU (`DLSSNR.Available`), and a frame that DLSS, DLAA, FSR or XeSS drew. NVIDIA's
signed file holds an FP8 model that runs on RTX 50 GPUs. The converted FP16 file other projects load for older GPUs is
not supported: the model refuses callers other than NVIDIA's runtime, and we do not work around that.

NGX looks for the file in the folders given at its initialisation, so `vk_dlss.c` adds the file's folder and asks the
capability parameters after super sampling answered. It therefore needs `nvngx_dlss.dll` too, whatever the upscaler.

## The rows

Graphics, Neural rendering: shown with the capability `dlss5` and an upscaler chosen. All apply at once, in percent.
The defaults keep the game's colours. On 2026-12-23 Standard was the nearest of the styles to the picture without the
model. Longshot's (Cinematic, 164, 126, 162, 122, 114, 74) made this game darker and redder.

The colour strength is 0: the model changes the light and the detail, the game keeps its hues. NVIDIA's model expects
natural colours and washes this game's vivid grass out to a grey green, in patches. Measured in `compare`, the grass of a
match, RTX 5080, 2560x1440, 2026-12-29 (mean of red, green, blue on the screen, without and with the model): at 100,
142, 184, 63 became 147, 186, 95; at 0, 141, 184, 63 became 143, 185, 70. The model's size does not matter: at
100 % its answer had the same colour as at 65 %. The slider still goes up to 200 for who prefers its colours.

| Setting | Default | What it changes |
|---|---|---|
| `dlss5` | off | the pass |
| `dlss5-resolution` | 65 | the model's size, a share of the picture rounded up to 8 pixels |
| `dlss5-detail`, `dlss5-colour`, `dlss5-guard` | 100, 0, 170 | our composition |
| `dlss5-style`, `dlss5-skin-mask` | standard, on | the model |
| `dlss5-intensity`, `-structure`, `-tone`, `-skin` | 100 each | the model |

A change of the model's own values makes the feature again. It waits until the value rests for 350 ms and at least 2 s
after the last one. The model there goes on until then. Off for 2 s gives the memory back, at the next scene drawn.

## The two passes

`vk_scene_gpu.c` calls `vk_neural_draw` after the upscaler and before the picture returns to the game: linear light,
before tone mapping and the HUD. `neural/neural.comp` is both passes (`compile.py` builds `programs.h`).

- **Prepare**, at the model's size: the picture as `sqrt(h / (1 + max(h)))`, which is 0 to 1; the depth in R32F, near at
  zero; the motion vectors in the model's pixels, current to previous, without jitter.
- **Compose**, at the picture's size, in linear light: the model's result over its input is a ratio, applied to the full
  picture by the detail strength. The guard limits the change of light. The colour strength moves the hue and saturation
  (OkLab) from the game's to the model's; a colour the screen cannot show is brought back in.

An edit of zero gives the picture back bit for bit. A black result where the picture is not black, or one that is not a
number, leaves the picture too.

## The order of the commands

Our Vulkan calls on a job's command buffer are queued for the recorder thread (`vk_record.h`), while NGX records with
entry points of its own, at once. Making or running the model therefore sits between `vk_record_hold` and
`vk_record_release`. Without them the model ran before Prepare and worked on the frame before: trails behind all that
moved (2026-12-23). Any other vendor library that records in our command buffer needs the same.

## Adding the file

The launcher's Graphics page has a DLSS 5 card: it says whether the file is there, and a button copies the player's own
`nvngx_dlssnr.dll` into `vendor-libs/` (`neural_model.rs`). The row appears there after the game ran once and wrote
that this PC can run the model (`pc-facts.tsv`), which the launcher reads when it opens.

## The NGX side

`vk_neural_ngx.c` sets the parameters. Neither the feature's number nor the `DLSSNR.*` names are in NVIDIA's public
headers. They were read as facts in Longshot's documentation and code (GPL-3, nothing copied). The parameter block comes
from `GetCapabilityParameters`; integers are unsigned. Calls take DLSS's lock. The history starts again on a cut. A model
is released after the last submission that used it. When creation or a run fails, the log says why, the upscaler's picture
stays, and turning the row off and on tries again.

## Checking it

`--vk-neural-check identity` puts a copy of the model's input in its place: the picture must not change. `flat` puts one
grey: the scene changes, the HUD must not. Both need `--dlss5 1` and an upscaler.

With the model: `input`, `answer` and `motion` show what it is given and gives back; `edit` its change, from grey;
`stripes` its input and its answer in turns of 32 lines; `compare` the picture without and with it in the same turns, so
two looks are judged in one frame (two runs never show the same moment). In `stripes`, edges must run on from one stripe to the next while
the camera moves: a step is a frame of delay.

## How to test it

`gfx-vk-neural` checks every parameter, its type and the sizes over a fake driver. `ui-upscale` checks that the row is
hidden without the capability and the monitor's text.

2026-12-23, Windows, RTX 5080, 2560x1440:

- `identity` and `flat` in a match, DLAA and DLSS Quality: the HUD untouched.
- NVIDIA's model in matches with DLAA. In `stripes` the answer was 1 to 11 pixels behind in motion before the hold, and in
  33 of 34 pictures not at all after it (1 pixel in the other).
- Its cost with the defaults: 2.0 ms of the GPU a frame. With frame generation 2x at a cap of 165: 82 game frames a second.

2026-12-30, same PC, two players side by side, DLSS Performance: one model for each view (832x936 for 1276x1440 each,
where the full picture has 1664x936), both views evaluated in every frame, no validation messages, both halves right by eye.
The monitor's time is one view's.

Not tested: Linux, another RTX 50 GPU, three or four players with the model.
