# Present modes: why the other recompilations default to mailbox, and why this one defaults to FIFO

Read 2026-12-08 for the owner's request to make mailbox the default in place of V-Sync, and to build what the other
projects have around it. Each claim below is marked as **read** (a file and line of a project, at the commit given),
**reasoned** (follows from the Vulkan rules and how v2 paces itself, not measured) or **measured** (a run of v2 on this
PC, `#what-v2-measured`). What was built: `../dev/reference/vk-present.md#present-mode` and `#frame-pacing`.

## Sources

| Project | Where (read only) | Commit | Licence | Use |
|---|---|---|---|---|
| mkw-recomp | local checkout | 97364a250b653bbfb0e747d75cedef3d0c3b2346 | MIT (Copyright (c) 2026 Adrià) | its default and reasons; the mailbox fallback; `frame_jit.c` read and ported, measured and removed (`#what-was-taken-and-what-was-removed`) |
| mkw-recomp, PR 462 review | the comment that records it, `runtime/gfx/nvn/host/gfx_present.c:146-153` at 97364a25 | c15bbd1e | MIT | why the tick is not locked to the monitor |
| the old project (MTF Recomp) | local checkout | cf470a7a753d3ee1b8ea165717ed3923d40baa3d | the project's own | its default and reasons; its late-frame rule (taken, measured and removed); its power-throttling opt-out (not taken) |
| totk-pc-recomp | `build/reference/totk-pc-recomp` | 1657c6b4 | MIT (Copyright (c) 2026 Valiantsin Dzerakh) | its default, its Steam Deck profile, its sleep margins |
| mk8-pc-recomp (MK8DX) | local checkout (forked from totk-pc-recomp 0.5.1) | 1c2f403d6017be7411026f6f37c658490bdb9c27 | the project's own | its default and its Steam Deck profile (totk's) |
| Longshot | `build/reference/longshot` | 802ab11 | GPL-3.0: reasons and behaviour only, no code | its Auto rule and the reasons in its comments and user docs |
| Vulkan 1.4 specification | `VkPresentModeKHR` | | | what each mode promises |

## What each project defaults to, and the reason it gives

| Project | Default | Read |
|---|---|---|
| mkw-recomp | mailbox | `runtime/core/base/cfg.c:50` (`VK_PRESENT`, default `mailbox`, live). Reason, in its launcher's help: "Mailbox is low latency without tearing, Fifo is classic V-Sync, Immediate may tear" (`tools/build/recomplauncher.json:95`). Mailbox missing (several AMD drivers): FIFO_RELAXED, "where a frame that misses its vblank is shown at once (a tear) instead of waiting for the next one, which halves a 60 fps game near its budget" (`runtime/gfx/nvn/host/gfx_present.c:510-513`). With frame generation mailbox becomes FIFO: mailbox "threw away a made or a game frame whenever the next one overtook it before the vblank (571 of 5341 presents)" (`gfx_present.c:496-502`). It logs the mode it got, what was asked and what the surface offers (`gfx_present.c:516-523`). |
| totk-pc-recomp | mailbox | `runtime/cfg.c:669`. Reason, in its launcher's help: "Fast shows the newest frame at each refresh, without tearing. On waits for the display. Off shows every frame at once and may tear" (`recomplauncher.json:117-124`, where mailbox is labelled "Fast"). No fallback: a surface without mailbox gets FIFO (`runtime/gfx_present.c:505-517`). Steam Deck profile: FIFO (`runtime/cfg.c:974-981`). |
| mk8-pc-recomp | mailbox | `runtime/cfg.c:155`; the same help text as totk's (`recomplauncher.json:396-420`); the same pick (`runtime/gfx_present.c:531-543`) and the same Deck profile with FIFO (`runtime/cfg.c:381-389`). |
| Longshot | Auto = mailbox | "Auto is mailbox where the driver has it (no tearing, no wait), else On, or Off on Windows" (`docs/user/graphics-and-controls.md:340`). Its renderer's comment: "mailbox when the driver has it (latest frame, no tear). The game paces itself" (`gpu/vk/vk_main.cpp:1379`). Windows without mailbox: immediate, because "AMD's driver has none, and FIFO held anything under 60 fps at 30"; Linux: not immediate, because "immediate on NVIDIA's X11 path turns vblank off for every output" (`vk_main.cpp:1409-1411`). With DLSS frame generation Auto is FIFO: mailbox "puts the made frames on the refresh grid ... FIFO on a VRR display shows each one when it is presented" (`vk_main.cpp:1394-1400`). On Linux it prefers Wayland because "NVIDIA's X11 surface has no mailbox"; under gamescope it leaves SDL's order alone (`host/posix/display_sdl.c:557-567`). |
| the old project | **FIFO** | `runtime/cfg.c:74` (`VK_PRESENT`, default `fifo`). Its menu: "Mailbox: the newest frame at each refresh: no tearing, less delay, more GPU work" (`runtime/ui_text.c:44`). It switched to mailbox only for frame generation past the monitor's refresh, where FIFO "held the game, and the frames were cut to what fits" (`runtime/gfx_present.c:192-205`, `327-350`). |
| v2 before this branch | FIFO (`vsync = 1`) | `vsync = 0` gave mailbox where offered, else immediate, and skipped the slot wait (34769be `vk_present.c`). |

So "always mailbox" holds for mkw, totk, MK8DX and Longshot; the old project kept FIFO. Every project that defaults to
mailbox gives the same two reasons: no tearing (unlike immediate) and no wait for the display (unlike FIFO). Longshot
and mkw add a third: their game paces itself, so mailbox never makes it run ahead.

## The two clocks

**Reasoned** from the Vulkan rules (`VkPresentModeKHR`) and v2's pacing (`../dev/reference/frame-pipeline.md#pacing`).

v2's game is paced by a host clock, the console's 60 Hz display slots (`nvn_window.c`): the window hands a texture back
only when its slot has passed, and the present thread holds each picture until its slot (`vk_present.c` `frame`). The
monitor has a clock of its own. What each mode does with the picture handed over at a slot:

- **FIFO**: the picture joins a queue the display takes one entry from at each vertical blank. The picture waits a
  second time, for the monitor's next vblank (0 to one refresh). When the game's 60.000 Hz is faster than the monitor's
  rate (a 59.94 Hz TV), the queue grows by one picture every 1/(60 - 59.94) = 16.7 s until the swapchain has no free
  image; then the present thread blocks in `vkAcquireNextImageKHR`, a picture is held for an extra refresh, and the
  latency stays one or two refreshes higher for good. When the monitor is faster (60.06 Hz), the queue runs dry and a
  picture is shown for two refreshes every 16.7 s. Near a vblank the two clocks' jitter decides which refresh takes the
  picture: one shown for one refresh and the next for three (mkw measured this at 119.88 Hz, `gfx_present.c:148-150`).
- **MAILBOX**: a single waiting place. A picture handed over replaces the one waiting, and the display takes the newest
  at each vblank. No queue builds up, the present never blocks, and the latency stays under one refresh. Where the game
  runs slightly faster than the monitor (60.000 on 59.94 Hz), one picture in 1000 is replaced before it was shown
  (a skipped frame every 16.7 s) instead of a queue growing.
- **IMMEDIATE**: no wait at all; the picture is scanned out from wherever the beam is: a tear line, unless a variable
  refresh starts a new refresh for it.
- **FIFO_RELAXED**: FIFO, except that a picture arriving after its vblank was missed is shown at once (it may tear).
  It is the closest to mailbox where mailbox is missing.

Per refresh rate, with v2 presenting 60 pictures a second (**reasoned**, except where marked):

| Monitor | Refreshes per picture | FIFO | MAILBOX |
|---|---|---|---|
| 60 Hz | 1 | each picture waits 0 to 16.7 ms for its vblank, a fixed phase while the clocks agree; the clocks' small difference moves the phase across a vblank now and then (60.000 against 60.001: every 17 min), a repeat and a queue step each time | one picture per vblank; at a phase near the vblank a picture can miss it and wait one refresh, with no queue behind it |
| 59.94 Hz | 1.001 | the queue grows one picture every 16.7 s until the swapchain is full (latency up, then held pictures) | one picture skipped every 16.7 s; latency stays the same |
| 120 Hz | 2 | 2 refreshes each, 1/3 near a vblank (read: mkw at 119.88 Hz) | the same 2 refreshes; no queue behind them |
| 144 Hz | 2.4 | 2 or 3 refreshes (13.9 / 20.8 ms), as the 2.4 rounds | the same |
| 165 Hz (here, 164.554) | 2.74 | 2 or 3 refreshes (12.2 / 18.2 ms) | the same: **measured** in plano-9 (12/18 ms in both) |
| VRR (in range) | | a refresh starts when the picture comes: 16.7 ms each, no judder (read: Longshot `vk_main.cpp:1396`) | NVIDIA's mailbox keeps the refresh grid of the last frames (read: the same comment); not tested here |

Below 60 Hz (a 50 Hz panel) neither mode can show 60 pictures: FIFO's queue fills, the present thread falls behind
until the back end's four frame images are all waiting and the game waits for one (back-pressure on the game's own
frames); mailbox shows the newest picture at each refresh, one in six never shown, and the game keeps its 60 Hz. **Not tested**: 60 Hz, 59.94 Hz, 120 Hz, 144 Hz, VRR; this PC's one monitor runs
at 164.554 Hz.

## Power

**Reasoned.** Mailbox costs power only when the game renders faster than the refresh: an engine that renders as fast
as the GPU allows makes pictures mailbox then throws away, where FIFO's blocking present would have slowed it to the
refresh. v2 never renders ahead: the window's 60 Hz slots pace the game in every mode (the present thread waits for
each picture's slot in every mode, `vk_present.c` `frame`), so mailbox renders the same 60 pictures a second as FIFO and
costs nothing extra. The old project's "more GPU work" (`ui_text.c:44`) is that unpaced case; mkw and Longshot pace
their game, the reason Longshot gives for mailbox (`vk_main.cpp:1379`).

## The Steam Deck under gamescope

**Read**: totk and MK8DX set FIFO, full screen and 40 fps on the Deck, "as gamescope composes Game Mode; 40 fps, which
divides 40 Hz (and 120 Hz on the OLED)", and call these "Starting points to replace with measured ones" (totk
`runtime/cfg.c:974-981`, MK8DX `runtime/cfg.c:381-389`). Longshot leaves SDL's window order alone under gamescope
(`display_sdl.c:559`). None of them measured it.

**Reasoned**: under gamescope the game never flips the panel itself: gamescope composes its picture and flips at the
refresh the player chose (40 to 60 Hz on the LCD, up to 90 on the OLED), and its own frame limiter expects a game that
waits for it. Mailbox's gain, a picture that never waits behind the display, is spent behind the compositor anyway; at
a refresh below 60 Hz mailbox drops pictures the Deck's battery paid for, where FIFO's back-pressure lets the game
sleep. So FIFO stays the right choice there.

**v2's gap**: v2 has no device profile and does not detect the Deck or gamescope: `present-mode = auto` picks mailbox
wherever the surface offers it, under gamescope too. A Deck player should choose FIFO (`docs/user/graphics.md`). A
detection like totk's `on_steam_deck` (`runtime/cfg.c:994-1002`: the `SteamDeck` variable, or `/sys/class/dmi/id`
board Valve, product Jupiter or Galileo) would be the follow-up; it was not built (no Deck to measure on).

## What v2 measured

**Measured** on this PC with `tools/gfx/hw_measure.py --route serve` (3 runs a side, alternating, the steady match from
99 to 133 s) and `tools/gfx/pacing.py`. Every number is for this monitor only.

Machine: i9-11900K, RTX 5080, NVIDIA 621.47, Windows 11, monitor 2560 x 1440 at 164.55 Hz with VRR in a 2405 x 1353
window; route `serve`, window 99 to 133 s of each run; tree 743698a (`base` is 34769be); runs of 2026-12-09 and
2026-12-10. Decisions were taken within one day's runs. Per run, over the 34 s: pictures whose present came more than
17 ms after the one before (the 60 Hz cadence is 16.67 ms) and the present interval's p99.

| Side | Options | Pictures over 17 ms (runs) | Present interval p99 ms (runs) |
|---|---|---|---|
| base | 34769be: FIFO, the old waits | 699 / 259 / 211 | 24.40 / 18.33 / 17.34 |
| mbx0 | mailbox, `precise-wait=0` | 260 / 214 / 196 | 17.88 / 19.54 / 17.69 |
| prec | auto (mailbox), `precise-wait=1` | 48 / 34 / 142 | 18.46 / 17.37 / 21.65 |
| def | auto, `precise-wait=1`, `late-frame=now` (then the default) | 718 / 60 / 92 / 681 / 683 / 640 | 20.68 / 20.43 / 19.44 / 32.77 / 32.46 / 32.05 |
| ll | def's options with `low-latency=on` | 648 / 672 / 546 | 31.94 / 33.23 / 33.03 |
| fifo0 (12-10, same-day pass) | `fifo`, `precise-wait=0` | 591 / 628 (third run ended at about 66 s) | |
| precf (12-10) | `fifo`, `precise-wait=1` | 612 / 544 / 503 | |
| prec (12-10) | `auto` (mailbox), `precise-wait=1` | 133 / 210 / 748 | |

Slot steps that were not one or two periods ("other": a picture off the 60 Hz grid) in the same window: prec 9, 2, 3;
def 19, 35, 14, 1250, 1293, 1279 of about 2,000. Under load (12 busy processes from 90 s) the medians were: prec 53
pictures over 17 ms, p99 20.66 ms; def 722, p99 21.93 ms.

What was not measured: any other refresh rate, VRR on a monitor with a different range, full screen, AMD or Intel drivers (no FIFO_RELAXED surface here),
Linux, the Deck.

## What was taken and what was removed

Four settings came out of this reading, each judged by the same route measured one way and the other; the rule for
each was written before its runs, and an option whose gain stayed inside the run-to-run spread was removed.

| Setting | From | Result | State |
|---|---|---|---|
| `precise-wait` | the sleep margins of totk-pc-recomp (`runtime/platform/platform.h:127-129` at 1657c6b4) and the old project's `sleep_until` (ideas; the code is new) | every prec run had fewer pictures over 17 ms (34 to 142) than every mbx0 run (196 to 260); median wake lateness 0.001 ms against 0.321 ms in the self-test | kept, default on, for its gain with mailbox (12-09); not shown with FIFO (12-10: precf 612 / 544 / 503 against fifo0 591 / 628); the console build's old waits are `precise-wait=0` |
| `present-mode` | the four projects' defaults above | the gain over base is precise-wait together with mailbox; mailbox against FIFO alone (mbx0 against base) is inside the spread; in the same-day pass of 12-10 pictures over 17 ms were fifo0 591 / 628, precf 612 / 544 / 503, prec (auto = mailbox) 133 / 210 / 748: one auto run was above every FIFO run | kept as an option (`auto`, `fifo`, `mailbox`, `immediate`, `vsync` as the old name); default `fifo` |
| `late-frame` (`now` or `slot`) | the old project's `pace()` (`runtime/nvn_api_obj.c:745` at cf470a7a) and mkw-recomp's pacer: a frame late by less than a period shown at once, the phase kept | `now` showed frames off the 60 Hz grid far more often than the console's rule (`slot`) in every comparison, with and without load | removed, with `now`; the console's rule is the behaviour |
| `slot-phase` (`fixed` or `follow`) | plano-17 M1: the slots move toward the game's present plus its recent present-to-GPU-done p95 and 2 ms, 0.25 ms a frame at most; a late present re-phases (the plan's own rule; the acquire guard is new) | not judged: the pass needs the monitor on, and it was off on 2026-12-10 (`../dev/reference/frame-pipeline.md#measured-slot-phase`) | kept as an option, default `fixed` |
| `low-latency` (`off` or `on`) | mkw-recomp's `frame_jit.c` at 97364a25 (MIT): the acquire waits until the slot minus the 90th percentile of the last 32 frames' work plus 4 ms | the budget measured 31.7 ms on this route, over one 16.7 ms period, so it could not act; wait before present p50 0.38 / 0.38 / 0.48 ms against 0.38 for the defaults' lowest | removed, with its code, its tests and its use of mkw-recomp's file (no notice row remains) |

## Variable refresh references (plano-29)

The plan records Longshot at `8fd3b3be` (GPL-3, observations only). Its `gpu/vk/vk_main.cpp` and
`gpu/vk/vk_framegen.cpp` describe FIFO for paced generated pictures. Its `gpu/vk/vk_dlssg.cpp` leaves headroom
below the output maximum with frame generation, e.g. 116 pictures/s at 120 Hz. The tennis runtime produces
60 base pictures/s without generation. mkw-recomp at `8bd338a4` (MIT), `runtime/gfx/vk/device/vk_framegen.c`,
uses the player's VRR declaration for the generated-picture multiplier. Neither observation establishes VRR
activation for a window in this runtime. [Tennis presentation policy](../dev/reference/vk-present.md#variable-refresh).
