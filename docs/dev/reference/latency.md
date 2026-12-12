# Low latency: driver pacing before the game reads input

## What it is

An optional mode that lets the graphics driver decide when the game's next step may start, so the step reads the pad as
late as the GPU allows and less time passes between a button press and the picture it changes. Three providers sit
behind one small interface (`runtime/core/base/latency.h`): **Reflex** (`VK_NV_low_latency2` with `VK_KHR_present_id`,
NVIDIA), **Anti-Lag 2** (`VK_AMD_anti_lag`, AMD) and **own pacing** (every other GPU, Intel included: today's
behaviour, reported by name so the menu can show it). Intel's XeLL is a DirectX 12 library and is not part of this.
The setting is `low-latency` = `off` (default) or `auto`, and `low-latency-boost` = `off` or `on` (Reflex only); both
apply while the game runs. It stays off by default until the measurement in `docs/tested/settings.md` says otherwise
(the owner's old project measured 39.6 ms without and 38.1 ms with Reflex, under its 4 ms threshold:
`docs/research/vulkan-latency.md`).

## How it works

### Frame ownership

The picture id is the one `frame-pipeline.md#frame-link` uses, taken from the same counter; there is no second one. While
a driver session runs, `frame_link_step` takes the id at the top of the step (off, the id is taken at the draw as
before). A session is a number: it changes whenever the mode or the swapchain changes, every `FrameLink` carries the
session it began under, and a call made for an older session is dropped. `latency_bind` retires the previous provider
and waits until the calls already admitted return, so no call touches a swapchain that is being replaced.

### Marker placement

| Marker | Where | Thread |
|---|---|---|
| sleep (Reflex) | `frame_link_step` (`runtime/core/base/frame_link.c`): once per presented picture, before the step's simulation | the game's loop thread, outside the kernel's core slot (`kern_core_leave`) |
| SIMULATION_START | `frame_link_step`, after the sleep | same |
| INPUT_SAMPLE / Anti-Lag INPUT | `frame_link_input`, from the first pad read of the step (`runtime/sdk/override/ov_hid_trace.c`), or from the step itself when the override was not installed (mode off at start) | same |
| SIMULATION_END | the next `frame_link_step` or `frame_link_leave`, for the id that step owned | same |
| RENDERSUBMIT_START | `replay_main` (`runtime/gfx/vk/vk_sync.c`), the first job of a picture | the replay thread |
| RENDERSUBMIT_END | `run_job` (`vk_sync.c`), after the recorder's submit of the picture's present job | the replay thread |
| submit id | `vk_latency_submit` (`vk_latency.c`) chains `VkLatencySubmissionPresentIdNV` to the recorder's submits, never decreasing | the replay thread, under the queue lock |
| PRESENT_START/END, present id | `vk_latency_present` (`vk_latency.c`) around the real `vkQueuePresentKHR`, with `VkPresentIdKHR`; once per picture (a repeated flip of the same picture is not announced) | the present thread, under the queue lock |
| Anti-Lag PRESENT | the same PRESENT_START call | the present thread |

The display blit is not tagged: the specification makes the submit id optional, and tagging it would need a second queue
to keep ids from decreasing on one queue. There is no second queue.

### Which wait paces a frame

Without the mode, two waits pace a picture: the game's `AcquireTexture` (until its texture is off screen) and the
present thread's wait for the picture's console display slot (`vk-present.md#frame-pacing`). With the mode on and a
provider that waits (Reflex's `vkLatencySleepNV` at the step; Anti-Lag's input update, which may block), the picture is
marked `paced`; the present thread then skips its display-slot sleep for that picture (`latency_paced`, used in
`vk_present.c` `frame`) and shows it once its GPU work is done. The acquire wait stays: it is computed from the slot
times and keeps the game from running ahead of them. Exactly one of the provider and the display slot holds a picture
back; a picture of a stale session, or any picture under own pacing, keeps the console's slot. If the provider's wait
fails (a 100 ms timeout, a driver error) the runtime logs it and returns to own pacing until the mode is switched
again.

### Device selection

`vk_latency_pick` (`vk_caps.c`, row `driver-latency`) is the whole vendor logic: NVIDIA (`0x10de`) with the extension at
revision 3 or later, `VK_KHR_present_id` and the surface-capabilities-2 instance extension gets Reflex; AMD (`0x1002`)
with the `antiLag` device feature gets Anti-Lag 2; anything else gets own pacing. The extensions are enabled on the
device when the GPU offers them (a device refusing them is made again without), but no call is made while the mode is
off.

### Off is untouched

With `low-latency = off` (the default) the frame path is today's: no latency extension function is called, no
`pNext` is added to a submit or a present, the swapchain is created without `VkSwapchainLatencyCreateInfoNV`, no queue
is added, the display slot sleep runs, the pad reader override is not installed (unless `--frame-link` asks for it) and
a step does not take its id early. What remains is a few loads of the session number (zero) in the hooks. Switching the
mode on makes the swapchain again once (Reflex needs its create info); switching it off makes it again without.

### Live change

`latency_mode` (any thread, under one lock) switches the active provider's mode and starts or ends the session; Boost is
passed only to a provider that has it. `on_low_latency` (`vk_present.c`) asks the present thread to make the swapchain
again when Reflex's create info must appear or go. Swapchain replacement binds own pacing first, makes the swapchain,
then binds the provider again with the mode requested.

### The diagnostic stays an observer

`--frame-link` keeps its own flag (`frame_link_enabled`, written only by `frame_link_start`/`finish`); the hot-path test
`FRAME_LINK_ON()` is unchanged. `FRAME_CONTEXT_ON()` (the diagnostic or a session) guards only the places that carry a
picture's context. The latency module does not depend on the diagnostic being on.

## What the console does

Nothing of this exists on the console: the game paces itself on the display's 60 Hz slots (`vk-present.md`).

## What we do the same and where we differ

Same: the game's own step order and its display slots when the mode is off or the provider is own pacing. Differ, only
with the mode on: the step waits for the driver where the game's own loop would have run on, and a picture the provider
paced is shown without the extra slot sleep. The reason is the owner's rule that the PC may leave the console's way where
the PC result is better; the console's way stays the default and is one row away. Not measured yet
(`docs/tested/settings.md`); no number here is a claim.

## Options

| Option | What it does |
|---|---|
| `--low-latency off\|auto` (`MTF_LOW_LATENCY`) | default `off`; `auto` is Reflex, Anti-Lag 2 or own pacing by the GPU; live from the menu (Display, Latency) |
| `--low-latency-boost 0\|1` (`MTF_LOW_LATENCY_BOOST`) | Reflex Boost; shown in the menu only where the provider has it; live |

## How to test it

Self-tests without a GPU (`runtime/tests/test_latency.c`, `--selftest=latency-off` and the others), on a fake provider
that records every call: `latency-off` (a bound provider is never called, ids as before), `latency-markers` (the order
and ids of one normal picture), `latency-skipped-repeated` (a step without a draw, a repeated flip), `latency-swapchain-pause`
(a retired session drops stale calls, a failed sleep falls back), `latency-live-mode` (mode and Boost changes, a refused
mode), `latency-one-pacer` (what holds a picture back), `latency-capability` (NVIDIA, AMD, Intel, extension absent).
The settings rows: `tests/test_settings.py`. In the game, with the diagnostic:

```
mtf-recomp --frame-link 1 --low-latency off      # then --low-latency auto, same route, alternating, 3 runs each
```

`tools/` frame-link reports give press-to-flip percentiles; with Reflex the log also prints one `Reflex: frame N GPU
start/end ... driver start/end ...` line every 32 frames from `vkGetLatencyTimingsNV`.

## Known problems

- **Measured 2026-12-12, Reflex on: lower latency, uneven pictures; the default stays off.** RTX 5080, driver 621.47,
  2560x1440 borderless, `present-mode fifo`, the piloted grass-court route (115 s, Free Play), commit d8322c1, three
  alternated pairs with `--frame-link 1`, read with `tools/gfx/frame_link.py`. Press to flip, median of 34 presses:
  24.0 / 24.6 / 28.2 ms off, 14.9 / 12.1 / 15.9 ms with `low-latency auto`. Flip intervals over 25 ms in the last
  20 s of the match: 3 / 3 / 3 off, 3 / 205 / 199 on (1st percentile 0.4 ms, 99th 33 ms on; 16.3 and 17.0 off). The
  game's steps stay at 16.67 ms both ways. The gain is mostly the display-slot wait a provider-paced picture skips
  (`#which-wait-paces-a-frame`), and nothing takes its place: the picture is shown when its GPU work ends. A
  `minimumIntervalUs` of 16,666 in the sleep mode changed nothing (two runs: 236 and 201 intervals over 25 ms,
  medians 10.8 and 13.8 ms) and was not kept. Open: a provider-paced picture needs an even slot of its own (a later
  phase of the same 60 Hz grid, plano-29 stages 2 and 3) before the mode can be recommended.

- Not run in a game: NVIDIA is for the coordinator to measure; AMD, Intel and Linux are not tested.
- The sleep is called once per presented picture; a game that steps twice per picture does not wait the second time.
- A mode switched on live with a pad-read override absent marks input at the step, not at the read.

## Code files

| File | Contents |
|---|---|
| `runtime/core/base/latency.c`, `latency.h` | the provider interface, the session, the live mode, the admission of calls |
| `runtime/core/base/latency_own.c` | the own-pacing provider (no driver call) |
| `runtime/core/base/frame_link.c` | the step: id, sleep and simulation markers; the input marker |
| `runtime/gfx/vk/vk_latency.c`, `vk_latency.h` | submit and present attribution (ids), once-per-picture rule |
| `runtime/gfx/vk/vk_reflex.c` | Reflex: sleep mode, sleep, markers, timings, swapchain surface check |
| `runtime/gfx/vk/vk_anti_lag.c` | Anti-Lag 2: mode and the INPUT and PRESENT stages |
| `runtime/gfx/vk/vk_caps.c`, `vk_ctx.c` | `vk_latency_pick`, the device extensions and features |
| `runtime/tests/test_latency.c` | the self-tests |
| `docs/research/vulkan-latency.md` | what was read, URLs and licences |
