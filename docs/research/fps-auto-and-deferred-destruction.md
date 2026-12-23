# mkw-recomp's automatic frame rate and deferred destruction

Read 2026-12-20 for the review batch of that day (the policy of `game-speed = realtime`, and the Vulkan objects the
replay thread lets go during a job). What was read, what was taken, what changed and why. The rules that resulted are
in `../dev/reference/frame-pipeline.md#policy` and `../dev/reference/vk-memory.md#objects-let-go-during-a-job`; the
notices rows in `THIRD_PARTY_NOTICES.md`.

## Sources

| Project | Where | Commit | Licence | Use |
|---|---|---|---|---|
| mkw-recomp `runtime/core/boot/fps_auto.c` (247 lines at the commit read last) | https://github.com/adriadam10/mkw-recomp, local copy read-only | 8bd338a45dbf8df1645397f0fa403c5ed8fa1c6e (the first port); 8ca3cf09a5c244c51f8f3acaa4d8d3c4443f0a34 (#922), 8d0df871c6a79211f93892b1a5e362d008927c5c (#655, #692), 86a6e6e87695049e2c1e75236b204f572d27bfee (#1013) | MIT, Copyright (c) 2026 Adrià | rules and numbers, our code |
| mkw-recomp `runtime/gfx/vk/mem/vk_mem_upload.c`: `vk_defer_image`, `vk_defer_view`, `vk_defer_buffer`, `vk_defer_call` and their collection | same | 97364a250b653bbfb0e747d75cedef3d0c3b2346 | MIT, Copyright (c) 2026 Adrià | the shape, our code |

Longshot was not opened for either subject in the 2026-12-20 review.

## Frame rate menu names

Compared on 2026-12-21 in local checkouts. These are menu labels and setting names only. No code or translations
were imported. Keeping speed and cap separate lets the player select both automatic adjustment and an upper limit.

| Project and commit | Licence | Source | Brazilian Portuguese labels |
|---|---|---|---|
| mkw-recomp `97364a25` | MIT | `i18n/ui/pt-BR.po`, `runtime/core/boot/fps_auto.c` | Taxa de quadros → Automático (`MKW_FPS=auto`) |
| OrbitalsRecomp `f522f861` | MIT | same paths | Taxa de quadros → Automático (`ORB_FPS=auto`) |
| MarioKart8DeluxeRecomp `1c2f403d` | GPL-3.0-or-later | `runtime/ui_text.c`, `docs/settings-reference.ini` | Velocidade do jogo pelo relógio and Limite de quadros (`realtime`, `fps_limit`) |
| MarioTennisFeverRecomp `cf470a7a` | MIT | `runtime/ui/ui_text.c` | Taxa de quadros de base (before frame generation) |
| Longshot `e052eca8` | GPL-3.0 | `game/mods/menu/strings/pt-BR.json` | Velocidade do jogo → Tempo real / Por quadro, Limite de fps do jogo |

Longshot's `game/mods/graphics/mod.toml` at the same commit offers 240 as the highest numbered cap and the
maximum of the custom slider. Uncapped is a separate choice. This project uses the numeric ceiling and the
presets above 60, plus 96, 160 and 192. A match step needs a known duration for the simulation and counters.

## Reference refresh on 2026-12-21

The comparison used the following upstream revisions. No source code was copied.

- [mkw-recomp](https://github.com/adriadam10/mkw-recomp) `d8d47c8e`, MIT, Copyright (c) 2026 Adrià.
  `runtime/core/boot/fps_auto.c` at `7c02ae7d` (#1260) checks the longer history before going below 30.
  Here each picture takes two simulation steps. Count pairs over budget in a rolling bit mask.
  The per-draw CPU work reported in `1048d75b` (#1250) prompted a review of the local feedback diagnostic.
  Limit the scan to the open pass and stop at the first match for the shader. See
  [banks and descriptors](../dev/reference/vk-backend.md#banks-and-descriptors). The batching work in
  `e58bd8cf` (#1251) would need separate profiling of this replay path.
- [Longshot](https://git.magicbean.dev/MagicBeanDev/Longshot) `da6bec94`, GPL-3.0. The numeric maximum
  in `game/mods/graphics/mod.toml` remains 240. The video timing change in `1f54eb2`
  (`game/crates/game-core/src/video.rs`) bounds stalls ahead of filtering and deals with cuts.
  Our fixed-step clock already bounds debt and restarts after a pause. Kept that clock.
- [totk-pc-recomp](https://github.com/valentderah/totk-pc-recomp) `386de519`, MIT. Commit summaries
  `623012e9` and `4cac2b70` cover incremental draw preparation and per-slot descriptor reuse.
  The change to texture waits was reverted in `63570a36`. Kept the local synchronisation.
- [nxnative](https://github.com/seedds/nxnative) `7ccffa75`, MIT. Its page filter change concerns
  uniform tracking. No change to the local memory model.

The local counters for fps21fix (machine and scene in [frame delivery](../dev/reference/frame-pipeline.md#frame-delivery-at-30-and-above-60))
already show substantial reuse over 9,135,738 draws. Of 63,004,485 descriptor writes, 36,921,697 were
avoided. 2,944,847 whole sets were reused. There were 8,617,823 vertex buffer calls for 35,352,528 requests,
and 1,999,350 of 2,270,913 graphics bank uploads were reused. These counters describe existing behaviour.
They cannot quantify the cost saved by the shorter feedback scan.

## The automatic frame rate

mkw-recomp's `fps_auto.c` chooses the game's present interval (a picture every 1 to 4 vertical periods of a 60 Hz
game) from the frames' cost. This game steps at a fixed rate whatever the PC draws, so the same rules choose the steps
between pictures (`runtime/core/base/step_policy.c`), and, above 60, the match's step rate first.

| Rule | In fps_auto.c | Here | Why it differs |
|---|---|---|---|
| move to a slower level | lost game time and the median of the last 8 frames past the interval with an 8 % margin (`UP_FRAMES`, `UP_MARGIN 1.08`) | lost time past 4 % of the last 60 steps (`OWED_SHARE`), the median of the last 8 pictures' cycles past the level's periods, no margin | with a made-up 14 ms a picture the steps took 18.1 ms (median), 54.6 a second: under 8 %, the game stayed in slow motion (measured 2026-12-19, RTX 5080, qGrass) |
| one frame's share of the lost time | capped at `LOSS_FRAME_MS` 30 (8ca3cf09) | capped at 3/4 of the 4 % share (30 ms at 60, `LOSS_STEP_SHARE`) | the same cap, scaled to the 60-step window: a single hitch under the stall bound does not move the policy, two do |
| the lost time's window | a decayed 2 s sum (`LOSS_TAU_S`, `LOSS_SHARE`) | the last 60 steps of the step clock's debt | not taken: the 60-step sum already measures lost time on the step clock |
| move to a faster level | the median of 2 s fits with 15 % to spare (`DOWN_MARGIN 0.85`, `DOWN_SECONDS`) | the same (the rings hold 120 cycles: 1 s at 120) | none |
| the trial of the next faster interval below 30 | 8d0df871 (#655): tried on a timer where a faster one held `HELD_S` 5 | tried when the last 60 steps kept their game time, the cycles fit, and a level at least as fast was kept 5 s | the trigger is our own (kept time instead of a timer); the "held 5 s" guard is the commit's |
| after a move to a faster level | the trial's first half second not judged (86a6e6e8, `TRIAL_GRACE_S`) | the first half second of every move to a faster level not judged | applied to every such move, not only trials: the CPU's clock ramps up after any slower level |
| the wait after a move to a slower one | `HOLD_MIN_S` 5 doubling to `HOLD_MAX_S` 60 on ping-pong | the same | none |
| stalls | a frame past `STALL_FACTOR` 2 x the slowest interval after fitting frames, up to `STALL_MAX_S` 20 | the same (133 ms at 60, for every rate), its time standing for one period of the level's rate | none |
| a load's frames outside the race | 8ca3cf09's `fps_auto_cap` keeps the controller at 30 outside a race | a second policy for the steps outside the match (`step_limiter.c`) | the same idea; here a level carried from a load into the match would also slow the match |
| the trial's bookkeeping (`trial_ok`) | kept per trial | not taken | the doubling of the wait already counts a move within 5 s of the other as failed |

## Deferred destruction

mkw-recomp's upload path keeps each object let go (an image with its allocation, a view, a buffer, or a call) with the
submission that may still use it and destroys it when that submission completes, instead of waiting for the GPU.
`runtime/gfx/vk/vk_retire.c` takes that shape for the objects the replay thread lets go while a job it recorded may
still use them (scratch images of the scene, SMAA's, the reduced targets, the object vectors).

| | vk_mem_upload.c | vk_retire.c | Why |
|---|---|---|---|
| kinds of entry | image, image with allocation, view, buffer with allocation, call | a call only (the owner passes its own destroy function) | this back end's images, buffers and views are made by several modules with their own memory; one kind keeps the list free of their types |
| what an entry waits for | the batch being recorded, or only the parts already sent (`vk_mem_defer_idle`), or a given fence | the job being recorded (its sequence number) | one replay thread records every job; an entry let go during a job waits for that job |
| collected | under the upload lock at each submission and on `vk_mem_collect` | on the completion thread after each job completes, then whatever is left when the sync thread stops | the completion thread already knows when a job is done; nothing waits on the replay thread |
| the GPU guard ties (`vk_guard_tie`) | yes | not taken | no GPU guard in this tree |
| counts | none | kept, destroyed when the job completed, left at the end, let go after their job (destroyed at once): the end line `vk retire:` | the end line shows a leak at once |
