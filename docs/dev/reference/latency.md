# Low latency and the display slot

## What it is

With a driver latency session, the runtime marks each game step, pad read, submit and presentation. On a fixed or unknown display, a timed Reflex picture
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

On 2026-12-17 the Windows validation layer reported five `UNASSIGNED-Threading-MultipleThreads-Read`
messages on an RTX 5080 (driver 621.47) during the 126 s main menu validation route with Reflex.
All five paired `vkSetLatencyMarkerNV` with acquisition (one) or presentation (four). The
[Vulkan rule for this call](https://docs.vulkan.org/refpages/latest/refpages/source/vkSetLatencyMarkerNV.html)
explicitly allows those overlaps. Destruction is the exception. Both replacement and shutdown in
`vk_present.c` bind the fallback provider and drain admitted calls before destroying the old swapchain.
Keep the messages visible and check both function names. A report involving destruction, or another
pair of functions, needs separate investigation.

In a second 126 s validation run on Academy clay with the local profile (Reflex auto, mutex polling
50 µs, handover polling off), the layer printed 14 messages. Thirteen named this same marker paired
with acquisition or presentation, and one announced the duplicate limit for the read warning.
There were no other reported errors and no skipped draws or dispatches. See the
[depth comparison check](vk-backend.md#samplers) for the separate run with Reflex off.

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
| PRESENT_START/END, present id | `vk_latency_present` (`vk_latency.c`) around the real `vkQueuePresentKHR`, with `VkPresentIdKHR`; once per picture (a repeated flip of the same picture is not announced) | the presenter, under the graphics lock only on the shared queue |
| Anti-Lag PRESENT | the same PRESENT_START call | the present thread |

The display blit is not tagged: the specification makes the submit id optional, and tagging it would need a second queue
for graphics submissions to keep ids from decreasing. The optional [present queue](vk-present.md#the-window)
only presents. The blit always uses the graphics queue.

### Which wait paces a frame

On a fixed or unknown display, off and own pacing use the console slot. `AcquireTexture` waits for its previous texture to leave the console
display, even with a driver session. The Vulkan presenter owns a copy of that texture, so it can choose its own
display time independently.

**For a timed picture, the Reflex game-thread sleep yields to the display slot.** The logic step takes that decision
before reading input. Reflex mode, Boost when requested, simulation/input markers and submit/present IDs remain
active. Interval zero lets Reflex sleep before each logic step, including a step that skips drawing. A change of
interval during a step respects the wait already taken. **Anti-Lag 2 keeps its old rule**: its INPUT update is
the driver's wait, so the picture is marked `LAT_DRIVER_WAIT` and the display slot yields (one pacer per picture; the
slot rule has no AMD measurement). The presenter uses an absolute host deadline. A stale session returns to the console schedule.

With effective VRR, the self-paced game can hand a FIFO picture over as soon as its GPU work finishes.
A current provider picture also bypasses the host grid, including its replacement and expiry rules.
Its `provider_slot_ns`, `slot_slack_ns` and `slot_misses` are zero. This changes the presenter only.
Reflex's timed-step marker ownership and Anti-Lag's input wait use their usual paths. A zero miss count
describes the absence of a host reservation. Scanout timing still needs an output measurement.
[Mode and wait decisions](vk-present.md#variable-refresh).

On the fixed-display path, the presenter decides a picture's slot as soon as its GPU work is done (`vk_present.c` `frame`), acquires a
swapchain image, then waits for the slot with nothing bound to that image (`wait_picture`). The rule
(`vk_present_slot.c`, three lines):

1. The steady slot is the guest's present call plus the cost estimate plus 2 ms, held a tick after the previous
   picture's while the new target is no more than 4 ms earlier (jitter), so the grid does not chase the call jitter.
2. Count the refreshes in a whole picture interval (the step period times the guest interval). At 60 steps/s
   recovery needs two refreshes per picture. This takes 60 Hz at 30 fps and 120 Hz at 60 fps. Above 60 steps/s
   recovery needs room for one refresh and the 0.25 ms phase trim. At 120 fps on a 164.55 Hz display that
   leaves 2.26 ms between one refresh and the next picture target. A 1 ms miss can fit that gap. At 120 Hz
   the same picture must stay on the grid. See [measurements](frame-pipeline.md#partial-refresh-headroom)
   and the regression test `present-slot-rate`.
   The presenter keeps the steady target for an on-time picture. A late picture can go as soon as its GPU work
   finishes and a monitor period has passed since the last issue. For pictures covering multiple steps, a
   target less than a picture interval late shifts the phase by at most 0.25 ms. A single late call can otherwise turn
   two 33 ms gaps into 50 and 16 ms (`frame-pipeline.md#frame-delivery-at-30-and-above-60`).
   A replacement also waits at least one refresh after the last issue. The GPU completion timestamp supplies readiness even if the present thread
   observes it later. For slower or unknown refresh rates, a picture takes the first
   point of that same grid at or after its readiness and after the previous slot plus one
   tick (less 0.25 ms). A late picture waits for the next grid point (one repeated picture); nothing accumulates,
   because the grid is not moved by a miss and the next picture is back on it at once. Above 60, if a picture
   is already a full picture interval late and satisfies the previous slot's spacing, use its completion time.
   Rounding up again can put every picture beyond the bound during a run of slow frames at 240
   (`present-slot-rate`, [measurement](frame-pipeline.md#frame-delivery-at-30-and-above-60)). A picture the spacing would
   push a whole tick off the grid is not shown (expired) instead of leaving the whole stream one tick late.
3. A change of session, step period or guest interval stops a newer picture from taking the old reservation.
   At the slot the presenter takes the newest eligible picture whose GPU work is done, at the first
   look and again at each wake, and the older ones are replaced.

Constants and their basis (all simulated, `present-slot-latency` and `present-slot-recovery`):

| Constant | Value | Basis |
|---|---|---|
| margin | 2 ms | the game's present jitter (p5 to p95 -1.5 to +1.1 ms) and the timer wake; as `slot-phase=follow` |
| jitter band | 4 ms (twice the margin) | two calls can come 2.6 ms closer than a tick; with the margin as band a steady stream lost 1 picture in 100 to rounding, with 4 ms none |
| trim | 0.25 ms after 16 pictures with more than 0.25 ms spare, only for the jitter reserve | 1.5% of a tick, the follow rule; never used to recover from a miss |
| cost estimate | p80 of the last 64 present-to-done costs (16 minimum) for the provider; the console's follow rule keeps p95 | a miss now costs one repeated picture and is not carried, so the estimate need not cover rare slow frames: p80 gave 10-11 ms draw to flip in a match-like stream (8 ms cost) against 17 ms with p95 (one slow frame in 16 in the window keeps p95 at the slow cost for 64 pictures); the miss rule is the safety net |
| bound | a picture waits at most one interval beyond its steady slot (plus the band) after a miss; none beyond the band when on time | the 75/67/55/43 ms of consecutive presses after a hitch were the grid carrying its late tick and recovering at 0.25 ms a picture |

The p80 estimate costs misses only when slow frames are frequent. Simulated with the real functions (60 Hz,
call jitter +-1 ms, one picture per tick, 8 ms cost +-0.5 ms): no miss and no drop without slow frames; with one
14 ms frame in 64, 0.95 misses a second with p80 and with p95 alike (a frame rarer than the window is never in the estimate);
with one in 16, 3.75 a second with p80 and none with p95 at a median 17 ms instead of 11. A miss is one repeated
picture, visible as a single held frame; so the estimate stays p80 and the ratio of slow frames is the thing to read in
the measurement (`slot_misses`). A cost spread of +-2.5 ms alone gives no miss with either.

Where the match wait goes (simulation, 8 ms cost, medians): a press arrives on average half a tick (8.3 ms) before
the guest reads it, 2 ms to the guest's present, 8 ms of GPU work from the present to done, 2 ms margin and
about 1.3 ms of held jitter: 21.6 ms press to flip, against 26.3 ms with the mode off. Only the 2 ms margin and the
held jitter are the presenter's; the other 18.3 ms are the game's input phase and its GPU cost, which the slot cannot
shorten. The menu is the same with a 2 ms cost: 15.4 ms. The 10-12 ms draw to flip in the match against 5 ms in the
menus is the cost itself (8-10 ms against 2 ms) plus the margin: it is not the estimate (p80 and p95 differ by
0.5 to 0.7 ms on a steady cost) and not the margin.

A picture is dropped, never silently: **replaced** when a newer picture's GPU work is done at the slot (the older
one is never blitted; its image is freed, its screenshot is still taken, `--frame-link` writes a `slot-replaced`
row with its job and frame) and **expired** when its first point inside the bound is more than a jitter band after its
steady slot (`slot-expired` row). Both only with a provider session: with the mode off nothing is replaced or
expired, `g_dropped` stays 0. At a steady 60 Hz on the 60 Hz grid there are none (simulated 0). The frame table
counts them per row (`slot_replaced`: pictures this row's picture replaced; `slot_expired`: pictures expired since
the previous row) and the end-of-run line gives the totals.

- A wake or queue-lock delay beyond the 2 ms allowance is counted once as a miss and does not shift the grid.
  Recreating the swapchain, changing the provider session, an NVN phase restart or a present-call gap of the
  interval plus one tick clears the grid and its miss count. Overlay repeats never advance it. The front end's
  cost history and console texture schedule keep their existing semantics.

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

On 2026-12-14, Windows 11, i9-11900K, RTX 5080 (621.47), 164.55 Hz, FIFO, VRR reported unknown, Reflex Auto:
the Academy clay Free Play route used a copy of the same save and cache for each run. The scene was 2560×1440,
100% scale. In the 33 seconds starting 11.5 seconds after the first court pass, build `954ee9d` with split
reservations delivered 27 / 33 / 36 fewer Vulkan pictures than guest presents in three runs. With the high-refresh
timing and raster state changes on that build the counts were 0 / 2 / 1. Intervals between consecutive Vulkan
table rows longer than 25 ms went from 27 / 32 / 36 to 2 / 5 / 2. The middle corrected run used a 50 µs mutex
polling budget, the others used zero. These timings end in the application, before physical scanout.

A final run with the player's developer overlay enabled, split reservations and the 50 µs polling budget
averaged 60.0 FPS over the same 33 seconds. Its 99th-percentile interval between Vulkan presents was
18.1 ms (55.2 FPS), with three intervals over 25 ms and one picture replaced. Separately, in the entrance
before the rally, seven intervals between game-produced frames exceeded 100 ms, the longest 129.9 ms.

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
The unit cases (cost step, hold-off, jitter, pause, session reset, newest-completed selection) and the off-mode
comparison of 20,000 steps run in `present-provider-slots`. `present-slot-latency` runs the whole presenter on a made-up
clock for menu-like and match-like streams (draw to flip, press to flip, misses, replaced, expired) and
`present-slot-recovery` a 60 ms hitch and a burst of five heavy frames: every picture within the bound, the pictures
after at the steady value at once.

## Known problems

- **After a hitch with `low-latency auto`, the press-to-flip stayed long for seconds (2026-12-12, commit ba2fd55):**
  on four presses 0.8 s apart, 75, 67, 55 and 43 ms from draw to flip against 18 ms with the mode off. The grid kept
  the tick a late picture took and recovered 0.25 ms a picture. Fixed by the rule above (branch `slot-cap`); simulated
  only so far, the paired game measurement is pending: read `slot_misses`, `slot_replaced`, `slot_expired` and the
  per-press `draw -> flip` after the first heavy frames of a match. Expect one or a few repeated pictures at a hitch
  and the next presses back at 10-12 ms.

- **Measured 2026-12-12 with the provider slot (commit 7a9c57a): even pictures again, a smaller and uneven gain; the
  default stays off.** Same machine, route and method as the measurement below, three alternated pairs. Flip
  intervals over 25 ms in the last 20 s: 3 / 3 / 3 off, 5 / 5 / 5 with `low-latency auto` (99th percentile 16.9-17.0
  against 17.3-17.5 ms); `slot_misses` 10 in each run. Press to flip over 34 presses: median 26.3 / 26.5 / 26.8 ms
  off and 19.2 / 21.9 / 24.0 ms on; 10th percentile 19.1-24.9 against 10.1-11.9 ms; 90th percentile 27.0-29.0
  against 37.8 / 64.1 / 49.0 ms. So the cadence is fixed and the typical press is 3-7 ms faster, but about one press
  in ten is slower than with the mode off. Not yet explained (the presses in the tail were not located: menus,
  loading or the slot misses), which is why the mode is not recommended yet.

- **Measured 2026-12-12, Reflex on: lower latency, uneven pictures; the default stays off.** RTX 5080, driver 621.47,
  2560x1440 borderless, `present-mode fifo`, the piloted grass-court route (115 s, Free Play), commit 1256c7a, three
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
| `runtime/gfx/vk/vk_present_slot.c`, `vk_present.c` | Host deadline arithmetic, the cost estimate, the newest-completed choice, and the wait between acquire and the blit (`wait_picture`) |
| `recomp/gen.py`, `runtime/cpu/cpu.h` | Session-aware lifted loop and pad-reader hooks |
| `runtime/tests/test_latency.c` | the self-tests |
| `docs/research/vulkan-latency.md` | what was read, URLs and licences |
