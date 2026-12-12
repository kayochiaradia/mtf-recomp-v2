# Low latency and the display slot

## What it is

With a driver latency session, the runtime marks each game step, pad read, submit and presentation. A timed picture
gets a host display slot near the end of its predicted work. The providers are **Reflex** (NVIDIA
`VK_NV_low_latency2` with `VK_KHR_present_id`), **Anti-Lag 2** (AMD `VK_AMD_anti_lag`) and **own pacing**
(the console schedule, including Intel).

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
| sleep (Reflex) | `frame_link_step` (`runtime/core/base/frame_link.c`): once per untimed logic step; a timed step reserves a display slot instead | the game's loop thread, outside the kernel's core slot (`kern_core_leave`) |
| SIMULATION_START | `frame_link_step`, after the wait decision | same |
| INPUT_SAMPLE / Anti-Lag INPUT | Entry to the lifted `GetNpadState`, once per step, including live enable. The trace wrapper still reads the returned sample number. | game thread |
| SIMULATION_END | the next `frame_link_step` or `frame_link_leave`, for the id that step owned | same |
| RENDERSUBMIT_START | `replay_main` (`runtime/gfx/vk/vk_sync.c`), the first job of a picture | the replay thread |
| RENDERSUBMIT_END | `run_job` (`vk_sync.c`), after the recorder's submit of the picture's present job | the replay thread |
| submit id | `vk_latency_submit` (`vk_latency.c`) chains `VkLatencySubmissionPresentIdNV` to the recorder's submits, never decreasing | the replay thread, under the queue lock |
| PRESENT_START/END, present id | `vk_latency_present` (`vk_latency.c`) around the real `vkQueuePresentKHR`, with `VkPresentIdKHR`; once per picture (a repeated flip of the same picture is not announced) | the present thread, under the queue lock |
| Anti-Lag PRESENT | the same PRESENT_START call | the present thread |

The display blit is not tagged: the specification makes the submit id optional, and tagging it would need a second queue
to keep ids from decreasing on one queue. There is no second queue.

### Which wait paces a frame

Off and own pacing use the console slot. `AcquireTexture` waits for its previous texture to leave the console
display, even with a driver session. The Vulkan presenter owns a copy of that texture, so it can choose its own
display time independently.

**For a timed picture, the Reflex game-thread sleep yields to the display slot.** The logic step takes that decision
before reading input. Reflex mode, Boost when requested, simulation/input markers and submit/present IDs remain
active. Interval zero lets Reflex sleep before each logic step, including a step that skips drawing. A change of
interval during a step respects the wait already taken. **Anti-Lag 2 keeps its old rule**: its INPUT update is
the driver's wait, so the picture is marked `LAT_DRIVER_WAIT` and the display slot yields (one pacer per picture; the
slot rule has no AMD measurement). The presenter uses an absolute host deadline. A stale session returns to the console schedule.

After submitting the display blit, the presenter reads the host clock, outside the queue lock. It starts the grid
at guest present plus the recent present-to-GPU-done p95 plus 2 ms. During warm-up the actual ready time supplies
the estimate. The 2 ms allowance comes from measured present jitter (p5 to p95, -1.5 to +1.1 ms) and timer wake
time used by `slot-phase=follow`. The grid advances 16,666,667 ns per interval tick.

- If the estimate plus margin exceeds the next deadline, the phase moves later. If the picture is already late,
  the previous image stays up for at least one extra tick. Readiness plus margin sets the later phase. The new
  picture takes its first point that also covers the full repeated tick. The next deadline advances from the slot actually taken.
- Advancing the phase needs 16 consecutive pictures with more than 0.25 ms spare beyond the margin for both the
  estimate and the actual work. Each subsequent qualifying picture moves at most 0.25 ms earlier. The hold matches
  the minimum p95 sample count. The advance limit is 1.5% of a 60 Hz tick, as in the existing follow rule.
- A wake or queue-lock delay beyond the 2 ms allowance carries the actual WSI call time into the next deadline.
  Minor wake jitter leaves the grid alone. Recreating the swapchain, changing the provider session, an NVN phase
  restart or a present-call gap of the interval plus one tick clears the grid and its miss count. Overlay repeats
  never advance it. The front end's cost history and console texture schedule keep their existing semantics.

### Device selection

`vk_latency_pick` (`vk_caps.c`, row `driver-latency`) is the whole vendor logic: NVIDIA (`0x10de`) with the extension at
revision 3 or later, `VK_KHR_present_id` and the surface-capabilities-2 instance extension gets Reflex; AMD (`0x1002`)
with the `antiLag` device feature gets Anti-Lag 2; anything else gets own pacing. The extensions are enabled on the
device when the GPU offers them (a device refusing them is made again without), but no call is made while the mode is
off.

### Off is untouched

With `low-latency = off` (the default) the frame path is today's: no latency extension function is called, no
`pNext` is added to a submit or a present, the swapchain is created without `VkSwapchainLatencyCreateInfoNV`, no queue
is added, the display slot sleep runs, the pad reader override is installed only for `--frame-link`, and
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

The console clock remains the default. The optional driver path aims to retain the earlier press-to-flip
times measured with Reflex while restoring a regular cadence. The runtime measures WSI call time. Physical
scanout requires a display measurement.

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

Use `tools/gfx/frame_link.py` for linked press-to-flip percentiles. Join the trace's `window_frame` to
`frame` in the Vulkan frames table. The new fields and A/B protocol are in
[Present statistics](vk-present.md#frame-statistics) and [Tested settings](../../tested/settings.md#provider-display-slots).
The synthetic cost-step, hold-off, jitter, pause, session reset and off-mode comparisons run in
`present-provider-slots`. `present-slot-latency` sweeps press phase across a logic tick.

## Known problems

- **Measured 2026-12-12 with the provider slot (commit 87ba6a0): even pictures again, a smaller and uneven gain; the
  default stays off.** Same machine, route and method as the measurement below, three alternated pairs. Flip
  intervals over 25 ms in the last 20 s: 3 / 3 / 3 off, 5 / 5 / 5 with `low-latency auto` (99th percentile 16.9-17.0
  against 17.3-17.5 ms); `slot_misses` 10 in each run. Press to flip over 34 presses: median 26.3 / 26.5 / 26.8 ms
  off and 19.2 / 21.9 / 24.0 ms on; 10th percentile 19.1-24.9 against 10.1-11.9 ms; 90th percentile 27.0-29.0
  against 37.8 / 64.1 / 49.0 ms. So the cadence is fixed and the typical press is 3-7 ms faster, but about one press
  in ten is slower than with the mode off. Not yet explained (the presses in the tail were not located: menus,
  loading or the slot misses), which is why the mode is not recommended yet.

- **Measured 2026-12-12, Reflex on: lower latency, uneven pictures; the default stays off.** RTX 5080, driver 621.47,
  2560x1440 borderless, `present-mode fifo`, the piloted grass-court route (115 s, Free Play), commit d8322c1, three
  alternated pairs with `--frame-link 1`, read with `tools/gfx/frame_link.py`. Press to flip, median of 34 presses:
  24.0 / 24.6 / 28.2 ms off, 14.9 / 12.1 / 15.9 ms with `low-latency auto`. Flip intervals over 25 ms in the last
  20 s of the match: 3 / 3 / 3 off, 3 / 205 / 199 on (1st percentile 0.4 ms, 99th 33 ms on; 16.3 and 17.0 off). The
  game's steps stay at 16.67 ms both ways. That build skipped the console display-slot wait for a provider-paced picture
  (`#which-wait-paces-a-frame`), and showed it when its GPU work ended. A
  `minimumIntervalUs` of 16,666 in the sleep mode changed nothing (two runs: 236 and 201 intervals over 25 ms,
  medians 10.8 and 13.8 ms) and was not kept. The new host slot awaits the same paired game measurement.

- With the monitor in fixed refresh, outside its VRR range, or with mailbox/immediate, the driver may scan out,
  replace or tear a submitted picture on a different cadence. At 30 fps distinguish intentional two-tick holds from
  extra misses. AMD, Intel, Linux and Steam Deck have no hardware result for this change.

## Code files

| File | Contents |
|---|---|
| `runtime/core/base/latency.c`, `latency.h` | the provider interface, the session, the live mode, the admission of calls |
| `runtime/core/base/latency_own.c` | the own-pacing provider (no driver call) |
| `runtime/core/base/frame_link.c` | step ownership, wait selection and first-read deduplication |
| `runtime/gfx/vk/vk_latency.c`, `vk_latency.h` | submit and present attribution (ids), once-per-picture rule |
| `runtime/gfx/vk/vk_reflex.c` | Reflex: sleep mode, sleep, markers, timings, swapchain surface check |
| `runtime/gfx/vk/vk_anti_lag.c` | Anti-Lag 2: mode and the INPUT and PRESENT stages |
| `runtime/gfx/vk/vk_caps.c`, `vk_ctx.c` | `vk_latency_pick`, the device extensions and features |
| `runtime/gfx/vk/vk_present_slot.c`, `vk_present.c` | Host deadline arithmetic and the wait before WSI |
| `recomp/gen.py`, `runtime/cpu/cpu.h` | Session-aware lifted loop and pad-reader hooks |
| `runtime/tests/test_latency.c` | the self-tests |
| `docs/research/vulkan-latency.md` | what was read, URLs and licences |
