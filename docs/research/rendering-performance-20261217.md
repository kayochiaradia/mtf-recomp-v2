# Court rendering, shader compilation and GPU work

Local source review and measurements on 2026-12-17. Base `05d528258163be66a91504b0d1f0e0c79251ef91`
plus the working tree on Windows 11, Core i9-11900K, GeForce RTX 5080, NVIDIA 621.47, Vulkan 1.4.357.
The results below distinguish an observed play session, scripted game runs and deterministic command replay.
All game material and derived captures stay local in `build/`.

## Main result

The severe stalls when entering a court with temporal AA had three separate contributors. The ordinary
prewarm list covered the game's pipelines. The host still created motion variants on the first moving
draw, built an entire family of spatial filters, and created the first NGX feature on the recording
thread. The changes below address each at its owner. The first large image uploads and allocations
remain a separate load. A reduction in court entry latency does not establish higher sustained FPS.

## Sources reviewed

The five names in the request map to these local checkouts. Source paths below are relative to the
pinned revisions. We studied behaviour, algorithms and measurement methods. No source, binaries,
shader text, caches or data were copied from these projects for this work.

| Source | Revision | Licence at that revision |
|---|---|---|
| [Longshot](https://git.magicbean.dev/MagicBeanDev/Longshot) | `8fd3b3beab772a38d0dd5c660281a3ad2a9e9951` | GPL-3.0 |
| [Super Odyssey PC Recomp](https://github.com/Simon3Sarkis/super-odyssey-pc-recomp/tree/219fd134e43492b3a39284847813079a33ae112e) | `219fd134e43492b3a39284847813079a33ae112e` | MIT |
| [TotK PC Recomp](https://github.com/valentderah/totk-pc-recomp/tree/1657c6b4409dbc9d5a3d56029886d6d8e216c72e) | `1657c6b4409dbc9d5a3d56029886d6d8e216c72e` | MIT |
| [MKW Recomp](https://github.com/adriadam10/mkw-recomp/tree/97364a250b653bbfb0e747d75cedef3d0c3b2346) | `97364a250b653bbfb0e747d75cedef3d0c3b2346` | MIT |
| [DKB PC Recomp](https://github.com/Lucas-blip-png/dkb-pc-recomp/tree/729d5876b8ee46ecade7acff3f3ee7d5f9e3f689) | `729d5876b8ee46ecade7acff3f3ee7d5f9e3f689` | GPL-3.0, some files marked or later. The tree also retains an MIT notice. |


## What transfers to this renderer

### Longshot

- In `gpu/vk/vk_jobs.cpp:63,88-129` a bounded set of workers runs below normal priority.
  `vk_programs.cpp:585-627,731-759` tracks what play actually used and the waits on first use.
  `vk_progcache.cpp:895,964,1015` indexes programme variants in a pack. The main lesson here is
  to account for work that survives the ordinary shader and graphics pipeline caches. Our first
  experiment preparing every possible motion pipeline wasted most of that work. See the measured
  replacement below.
- `vk_gprof.cpp:16,58` budgets timestamp queries by pass. Our `vk_gputime.c` measures jobs. Keep
  CPU recording, driver creation, queue delay and GPU time separate. If a steady scene exceeds the
  GPU budget, add a few labelled pairs around vectors, AO and resolve before changing shader math.
- `vk_temporal.cpp:3-17` shares scene, jitter and camera inputs. `vk_reactive.cpp:1-6` compares a
  snapshot before the last transparent run with the final scene. This is a candidate for motion
  trails on particles. It needs a reliable boundary, a full colour copy and an extra dispatch.
  Use our pre-tone-map scene, exclude UI and measure false positives on bright static court lines.
- `vk_texture.cpp:820,1521-1540,2295ff` separates gathering virtual pages from GPU untile work.
  The portable first step here was to establish which bytes are really present, then avoid uploading
  large proven-zero images. GPU untile alone would still have read the wrong bytes.

### Odyssey

- `runtime/nvn/vulkan/exec.c:5179-5211,7580-7595` uses evidence from drawn states, including
  first-scene order, to focus preparation and limit memory pressure. `shaders.c:65,319-325` reuses
  file and decompression state. Our application already ships a list of state keys. Give the states
  actually seen on this device priority over speculative variants. Keep fallback creation available
  after a driver change or with a missing cache.
- `gtao.c:4-14` uses camera projection, a horizon estimate and a depth-aware blur before glow and
  reconstruction. Our optional `smaa/gtao.comp` approximates projection and takes three directions
  with four steps per side. A useful quality trial would use the matched camera and an intermediate
  visibility/depth image, then a bilateral pass before reconstruction. Check net threads, contact at
  the shoes, halos around silhouettes, camera cuts and the added bandwidth at 1440p and 4K. It
  requires a new render-order and exposure check, so it stays a proposal.
- `docs/perf-plan-heavy-views.md:8-54` is a profiling plan for high draw counts. Its workload and
  idle times belong to Odyssey. Measure state reuse here before introducing parallel recording.

### TotK

- `runtime/vk_pipeline.c:1654-1697,1955-1992,2237,2329-2347,2769-2777` uses
  `VK_EXT_graphics_pipeline_library` to link a usable pipeline while a slower optimized monolithic
  pipeline is being made. Work needed at a draw takes priority. This can help an unseen ordinary
  pipeline on a new driver. It adds a second set of objects, cache keys, memory use and lifetime
  tracking. Measure first-run misses after targeted preparation before investing in this path. Keep
  the monolithic Vulkan path for other drivers.
- `runtime/vk_mvprev.c:1-7` maintains previous object and bone constants independently of the active
  copy. Our extra draw already uses previous transforms. History has to reset on a cut, an identity
  change or a missing previous pose. `vk_ahead.c:1-5` illustrates how to check for a race before
  overlapping CPU and GPU work. Measure guest memory hazards with exact waits intact.
- `vk_contact.c:1-7` has a linear-depth input and a specific lighting pass. Our scene identification
  supplies hardware depth and does not establish a sun vector across every venue. A global directional
  shadow pass would be conjecture. `vk_texture.c:276-282` also warns against using page overlap alone
  to infer that depth images or their mip tails can share the same allocation.

### MKW

- `runtime/gfx/vk/pipe/vk_pipeline.c:96-105,138,213-220` avoids unnecessary cache saves.
  `exec/vk_exec_dcache.c:1-18` measures sets reusable across frames with dynamic uniform offsets.
  `exec/vk_exec_reuse.c:1-8` checks complete state before replaying a packet. In our 2,888-frame
  practice sample the existing binder already skipped 5,094,545 of 14,315,919 graphics descriptor
  writes and reused 451,871 of 470,121 bank uploads. 60,106 complete sets were reused. A safe first
  target is repeated state inside the isolated object-motion pass. A cross-frame cache must also
  identify buffer generations, descriptor contents and resource lifetimes.
- `exec/vk_exec_passhz.c:1-8` tests hazards before removing a barrier. `exec/vk_exec_par.c:1-7`
  splits a large race submission into parts. Their four-player workload can reach 715 passes per
  frame. Our mixed sample had 65,967 passes over 1,784,247 draws, about 23 passes per frame including
  menus. Measure hazard-free transitions on court before narrowing `vk_exec.c` barriers. Splitting
  recorders also requires a proven snapshot of all input state.
- `tex/vk_tex_upload.c:205-214,475` distributes large conversion work and treats sparse mips separately.
  The measurements here pointed to avoidable data volume and a correctness problem first. Profile
  the remaining nonzero images before parallelizing the untile loops.

### DKB

- `runtime/vk_pipeline.c:154,1978,2288-2328,2671-2691` also prioritizes needed pipelines and uses
  graphics pipeline libraries. A second implementation helps identify the shared constraints.
  It does not provide a second performance result on this GPU.
- `vk_objmv_pass.c:1-40,192-207` handles changed rigid transforms and skinning palettes with a
  depth-tested pass. `vk_reactive.c:1-7` compares the current frame with reprojected history for
  FSR. That approach can work without a clean transparent-pass boundary. It needs valid motion and
  disocclusion handling, particularly for the ball against the crowd. Compare it with the Longshot
  proposal on the same sequences and measure rejected static history before exposing a control.
- `vk_gtao.c` takes camera data into an AO pass before reconstruction. `vk_texture.c:374-380` also
  distinguishes virtual coverage from physical layout compatibility. These are useful cross-checks
  for the projection and page-handling decisions above.

### Which shader changes justify a trial

Longshot's `gpu/vk/spirv_pack.h:1-6` separates identical bytecode from per-program metadata. Before
considering an extra index here, count repeated bytes across translated inputs and derived modules
separately. Its `spirv_unroll.h:1-5` specializes particular FSR 4 network loops. The measured FidelityFX
path here was FSR 3.1.6. A general unroll rule would enlarge modules without evidence for the same loops.

DKB's `runtime/spirv_nan_guard.h:4-8` suggests a useful developer diagnostic for corrupted lighting.
Detect nonfinite colour at a known stage, log the first affected pass and compare the original output
with the diagnostic. Its `spirv_precise_fma.h:4-8` and `spirv_inline.h:4-8` target specific arithmetic
and small single-block helpers. Any such transform needs an instruction census, precision checks
(including `NoContraction`), SPIR-V validation, compile times and paired image and GPU measurements.
Position calculations must continue to agree between the primary and equal-depth passes.

MKW's `runtime/gfx/vk/pipe/vk_spirv_alpha.c:9-11` covers the console's fixed alpha test in fragment
code. Our `vk_exec.c` warns on that state. Neither the play log nor the point replay showed this
warning. Wait for evidence such as an opaque rectangle with the matching state before prioritizing
a fragment patch. The minus-W conversion below had a reproducible failure and a synthetic test.

## Attribution from play

The 17:56 BRT play log recorded 17,440 frames with automatic native AA (DLAA on this card),
anisotropy, high resolution shadows and AO. There were 15,341 matching views, 15,339 evaluations,
228 history resets, two unsupported fractional viewports and no dropped graphics or compute commands.
All 39 logged long driver creations named the object-motion fragment stage, despite 4,070 ordinary
pipelines made ahead and zero translations at play time. Four examples follow. Times are milliseconds.

| Frame | New pipelines | CPU in creation | CPU recording | Following guest present interval |
|---:|---:|---:|---:|---:|
| 1165 | 64 | 1740.19 | 1793.27 | 1802.4 |
| 1245 | 12 | 385.89 | 408.53 | 417.8 |
| 1714 | 10 | 275.29 | 289.76 | 293.7 |
| 2001 | 1 | 93.83 | 115.01 | 126.3 |

The first example used 7.469 ms of GPU time. This session identified the bottleneck. The scripted
tests below use other scenes and the driver can keep its own cache between processes. Do not subtract
one of the later timings from 1,802.4 ms as a claimed saving.

## Changes and evidence

### Keep previously seen motion variants ready

[`vk_motion.c`](../../runtime/gfx/vk/vk_motion.c) normalizes away the replaced fragment and colour
state. Only verified ordinary keys can schedule work from the device's list of up to 4,096 local
64-bit hints. A single background compiler promotes real requests. A missing or invalid hint file
costs preparation time only. The original scene can still be shown during initial preparation.
The worker publishes a completed variant atomically and joins before its resources are freed.
[`vk-pipelines.md`](../dev/reference/vk-pipelines.md#motion-pipelines) describes the lifetime.

- A rejected attempt prepared about 1,017 variants for 110 keys used. It competed with the ordinary
  prewarm and spent about 12 seconds in the background. A driver cache and a list of which work to
  request solve separate problems.
- Two alternating 51-second practice pairs with the ordinary cache found 50 synchronous creations
  costing 195.26 and 193.85 ms in the entry window. With the worker they cost zero on the recording
  thread. With no hints 23 and 24 frames had pending variants in that trial. A follow-up with the
  880-byte list had zero first requests at draw, about 170 ms of background work and 1,410 of 1,410
  matching views evaluated.
- An empty application cache on accelerated replay can still expose regular pipeline work. In one
  replay 92 ordinary pipelines took about 977 ms. This is a reason to keep cold-start data separate.

### Prepare only the selected filters and provider

Two CPU samples around the first court exposed separate costs. One placed 71% of 223 busy samples
under the spatial quality pass. Another placed 94% of 123 under scene evaluation during feature
creation. The post worker now prepares the selected preset, AO and vector pipeline. Compute pipelines
participate in the driver cache. SMAA high plus AO took 24.4 ms in the background in a warm trial,
and camera preparation took 4.6 ms. The post worker joins on use or shutdown.

The selected DLSS provider can prepare a predicted extent on its own command pool. A mismatch or a
failed prediction uses ordinary feature creation. The [NGX notes](ngx-vulkan.md) cover serialization,
the queue and the fence. This reduced first evaluation-frame recording from 92.66 to 18.68 ms in a
practice trial, moving 97.2 ms of preparation earlier. A second preparation measured 88.0 ms.
With validation on, a separate DLSS Quality run evaluated 772 of 772 views, with 771 actually reduced
to 1707 × 960 for 2560 × 1440 output. There were no validation messages or skipped draws.

### Virtual pages and zero storage

An instrumented practice entry saw 64 fresh virtual textures of at least 512 KiB in a one-second
interval, occupying 124.7 MiB. Sixty were entirely zero. Four had nonzero bytes on multiple pages,
including two six-face, seven-level images. A single host pointer is valid only up to the next page.
The previous read could lose later data. The temporary instrumentation was removed before timing.

[`vk_tex_source.c`](../../runtime/gfx/vk/vk_tex_source.c) bounds the read to the virtual pool,
gathers mapped pages in logical order, and leaves holes zero. For a fresh GPU-only image on an explicit
uncompressed format list, an all-zero scan over the actual storage allows a Vulkan clear. All other
contents follow the upload path. This preserves encoded blocks, nonzero data on later pages, CPU
checks and layer order. The [texture rules](../dev/reference/vk-formats.md#virtual-textures) include
the test cases. The original synthetic comparison saw five wrong images and two unnecessary uploads.
The expanded test passes 44 checks, including a 512 KiB BC1 image and a read across the pool end.

A paired practice run cleared 76 proven-zero images (290.5 MiB of storage) and gathered 23 sources
(15.3 MiB). In two comparisons the large entry interval fell from 125.76 to 25.38 MiB and the next
from 15.24 to 6.49 MiB. GPU time for the first fell from 84.062 to 27.776 ms in one pair and 82.354
to 68.404 ms in the other. This is a variable loading interval. These are observed differences,
without an assumption of constant GPU clocks or a fixed speedup.

### Motion pass state

Consecutive solids now reuse unchanged commands within one batch only. The 2,088-frame validated
replay evaluated 197 views, including 23,901 moving solids in 388 batches. Every solid was drawn.
Four PNGs at frames 1000, 1960, 2050 and 2080 matched byte for byte across the change, separately
for DLAA and for Off. The same comparisons passed across the page fix. No validation message or
skipped graphics or compute command appeared. These samples cannot rule out changes on other frames.

| Commands in the motion pass | Previous count from the same draws | Emitted |
|---|---:|---:|
| Graphics pipeline binds | 23,901 | 17,283 |
| Viewport updates | 23,901 | 388 |
| Scissor updates | 23,901 | 388 |
| Fragment constant updates | 23,901 | 17,283 |
| Contiguous vertex-binding runs | 52,849 | 29,336 |

The previous counts are one per solid for the first four rows and the number of contiguous runs in
each submitted stream mask for the last. The comparison measures API call volume. A per-frame timing
claim would require a separate run without validation.

## Timed practice comparisons

Each run lasted 51 seconds on the same PC, using the [practice route](../dev/game/routes/practice-vk.txt)
with isolated paths, no physical inputs, validation off and the window hidden. Options were
`--gpu vulkan --window 0 --gamepads 0 --audio null --frame-link 0 --low-latency off --upscaler auto
--upscale-quality native --shadow-hd 1 --texture-af 1 --gtao 1 --smaa high --fxaa 0 --smaa-scene 1`.
No driver cache, clock or system settings were forced. The working copy before motion, post, NGX
and page changes is A. B includes those four changes. These trials preceded motion state reuse and
the first-clear change. Every process started from an independent copy of the same cache within
each group. The first group had 48,378,881 bytes of driver cache and no motion hints. The second
had 48,557,954 bytes and 110 hints. A ignores hints.

The entry window is [31, 42) seconds of `display_ns`. Match the Vulkan TSV to the guest TSV **by
frame number**. Count consecutive `present_ms` intervals over 33.33 ms and sum the time exceeding
one 16.67 ms frame in those intervals. This is a guest-side pacing metric. CPU recording and GPU
execution overlap, so they cannot be added to it. The pipeline column totals creation time in
the window. Upload values are the largest interval and sum of the reported deltas. No rows were
removed because of slow drivers or scheduling.

| Hints | Order | New pipelines | Creation ms | Upload peak / total MiB | Long gaps | Max gap ms | Excess ms |
|---|---|---:|---:|---:|---:|---:|---:|
| None | A1 | 50 | 205.23 | 125.76 / 342.96 | 4 | 232.62 | 515.61 |
| None | B1 | 0 | 0 | 25.60 / 205.39 | 4 | 125.20 | 188.64 |
| None | B2 | 0 | 0 | 25.60 / 234.10 | 6 | 354.57 | 724.38 |
| None | A2 | 50 | 7.82 | 125.76 / 311.80 | 3 | 142.03 | 249.14 |
| 110 | A1 | 50 | 3.14 | 125.76 / 313.25 | 3 | 129.44 | 232.46 |
| 110 | B1 | 0 | 0 | 22.56 / 201.72 | 3 | 137.84 | 192.74 |
| 110 | B2 | 0 | 0 | 28.06 / 210.54 | 7 | 386.52 | 848.94 |
| 110 | A2 | 50 | 3.05 | 125.76 / 374.96 | 3 | 157.13 | 280.14 |

All four B runs avoided synchronous pipeline creation in this window. The two B runs with hints
evaluated 1,131/1,131 and 1,095/1,095 views. Without hints, two and four frames had a pending
variant. The maximum and cumulative stalls did **not** improve consistently. In the last B run
a submission alone occupied 373.15 ms with 0.00 ms waiting on the queue lock. The earlier A run
also saw a 358.24 ms submission outside the window, at 16.47 s. The logs locate the wait inside
queue submission but do not identify its cause. In [42, 51) seconds no run had a gap over
33.33 ms. Median GPU times were 3.604–3.635 ms in this later window.

### First clear of a texture

A sampling profile during entry found 33, 41 and 43 samples under the transfer path comparing
texture storage with zero in three runs. The context was the first use of a texture by a transfer.
Reading the transfer regions in the local replay showed that many of these images were being
cleared in full. A full first clear can replace the entire upload including its CPU scan. The
[coverage rules](../dev/reference/vk-backend.md#transfers-reports-and-events) require proof of
every layer and every channel. Two full clears in the synthetic fixture originally uploaded
16 KiB and 32 KiB each. Both now upload zero bytes. All four partial or subresource cases preserve
the original data outside the clear. The test passes 28 checks with validation on.

One instrumented practice follow-up skipped the initial contents of 51 images (164.9 MiB of storage)
and recorded 12 samples at that comparison. The validated replay reported 53 full first clears
(169.9 MiB). The four PNGs again matched in each of the two settings. A separate 46-second BAAB
practice series held motion-state reuse and the warmed cache fixed. Here A and B differ only by the
first-clear optimization.

| Order | First court recording ms | Upload in that interval MiB | GPU ms | Worst guest gap in [31, 41) s, ms |
|---|---:|---:|---:|---:|
| B1 | 85.02 | 21.60 | 69.696 | 136.54 |
| A1 | 99.05 | 25.38 | 66.106 | 127.20 |
| A2 | 93.09 | 25.60 | 58.854 | 118.49 |
| B2 | 90.00 | 21.38 | 28.073 | 91.57 |

The four runs support the saving in initial reads. A single timing pair or an FPS estimate would
hide the variability of the rest of the frame.

### Camera preparation and return

On the 2,088-frame practice capture, the first FSR Native AA trial processed 194/197 views.
XeSS Native AA processed 181/197 in a developer override on the RTX. The menu hides XeSS there.
Preparing the main size as soon as the window is known brought each to 195/197 in the next trial.
The FidelityFX prediction uses the game's measured infinite far plane. Both providers still check the
actual image sizes, depth convention, domain and exposure at first use. An unmatched prediction is
discarded, with the original picture available while the correct context is prepared.

The camera briefly changes to 1024 × 576. Retaining one completed main-size context across a short
cutaway brought the two trials to 196/197 each. One view still used the original during creation
at the small size. DLAA processed 197/197. Each provider logged a main-size reuse with a reset.
A reused allocation never authorizes a previous image to survive the cut. The
[view contract](../dev/reference/vk-backend.md#the-per-view-contract) bounds the lifetime to 60
presents and requires matching metadata and completed submissions. Validation and skipped-command
counts were zero across these three runs.

In a separate 221-second Free Play doubles run with validation, DLAA processed 2,300 of 2,309
views over 7,825 frames and reused the main size four times. The object pass drew 703,321 of
703,321 moving solids. It reached 2,090 objects in one frame, with zero budget refusals.
The background worker compiled 216 variants and 106 first requests came from draws. Temporary
fallbacks remain possible on new material. No validation message or skipped draw or dispatch
was recorded. This run includes instrumentation and screenshots and is unsuitable for FPS claims.

### Clip depth in shaders

MKW Recomp's `runtime/gfx/vk/pipe/vk_spirv_depth.c:1-2` identifies an alternative to relying entirely
on `VK_EXT_depth_clip_control`. In v2 the absent capability clipped geometry at the wrong plane and
disqualified the camera. We extended v2's own viewport correction, including the position used in
the equal-depth motion pass. [Clip depth](../dev/reference/vk-caps.md#clip-depth) describes the units
and unchanged hardware path. This addresses a portability problem. The RTX normally uses the extension.

Masked only for a test process with the Khronos Profiles layer, the extension was reported absent
on the same RTX. Before the change the 2,088-frame capture rejected all 197 cameras. After the change
it processed 197/197, with no omitted draws, dispatches or failed pipelines. The validation messages
in this test were loader notices about the environment selecting the profiles layer. The synthetic
negative-Z quad was green only with the minus-W convention. It stayed behind the near plane with
the zero convention. Geometry tests cover an emitted vertex, multiple viewport indices and combined XY/Z.

Compared with the hardware convention on the same DLAA capture, the pre-court PNG matched exactly.
Mean absolute RGB error on frames 1960, 2050 and 2080 was 0.085, 0.083 and 0.104 levels out of 255.
Between 0.023% and 0.025% of pixels differed by more than 24 in any channel. Shader arithmetic and
fixed-function depth can differ visibly at individual edges. The fallback has not been run on physical
hardware lacking the extension.

## Free Play after a point

A local 8,200-frame doubles capture includes a point, the replay and the return to service. In the
original draw trace, on frames 6928 and 7357 the game asks to copy a 2560 × 1440 image. In the
transition it draws six vertices with blending, sampling a second view of that same storage on
top of the new picture. The draw is present on 6936 and absent on 6954. On return it is absent on
7356, present at 7357, 7358, 7367 and 7376, then absent at 7377, 7378 and 7388. This is a deliberate
in-game dissolve lasting about a third of a second. Leave the copy and draw intact. The temporal
camera also announced resets on 6929, 7357 and 7358 in the DLAA diagnostic.

For a check independent of that trace, take every twelfth pixel in each direction in the individual
PNG outputs. In each mode use its own frame 7357 as O and frame 7388 as N. Project the RGB vector
of each sample I onto the change between them with `dot(I-N,O-N)/dot(O-N,O-N)`. This measures
similarity to the old picture. Movement, colour processing and the choice of endpoint affect the
value, so it cannot measure a shader's blend weight or directly quantify temporal ghosting.

| Method | 7358 | 7367 | 7376 | 7377 | 7378 |
|---|---:|---:|---:|---:|---:|
| Game | 0.9232 | 0.4920 | 0.0906 | 0.0110 | 0.0098 |
| Off | 0.9230 | 0.4930 | 0.0920 | 0.0122 | 0.0109 |
| DLAA | 0.9230 | 0.4904 | 0.0884 | 0.0091 | 0.0087 |
| DLSS Quality | 0.9186 | 0.4897 | 0.0880 | 0.0093 | 0.0084 |
| FSR Native AA | 0.9226 | 0.4903 | 0.0887 | 0.0095 | 0.0088 |
| FSR Quality | 0.9181 | 0.4894 | 0.0872 | 0.0086 | 0.0077 |

All six runs completed with zero skipped draws or dispatches. Each temporal run processed
2,730 of 2,731 views. The visible blend survives both Game and Off and ends on the same frame
with every method tested. Investigate a trail outside that interval separately. These are
command replays with screenshots. Playback speed does not measure game speed.

## Why the doubles introduction slows down

The 19:32 BRT player log used automatic native AA at 2560 × 1440, which ran DLAA. In the Vulkan
rows 1801–2400 the console display intervals averaged 53.24 frames/s. Recording took a median 9.99 ms,
GPU work 7.26 ms and the time between the game's present call and completion 16.59 ms (p95 17.75 ms).
These clocks overlap. The later Game run approached 60, but a player can take a different path through
the match. To separate the causes, we repeated the same Free Play doubles route on the Academy
mushroom court, including its introduction. We kept AO, shadows, the crowd and the original dissolve.

### What the other engines measure

- [Odyssey](#odyssey), `docs/improving-cpu-performance.md:8-29` and
  `runtime/nvn/vulkan/exec.c:861-865,898-924`, distinguishes the benefit of a recording thread from
  getting the beginning of an expensive picture to the GPU sooner. This port already has a replay
  thread. Its queue can still withhold most of the GPU's work until the very last draw is recorded.
- [TotK](#totk), `docs/performance.md:13-26`, separates guest scheduling, replay, GPU execution and
  display. Its `runtime/vk_sync.c:536-558` orders uploads before a part.
  `runtime/vk_memory.c:474-481,596-668` checks address lookups against the pool index and keeps
  copies valid for a particular generation.
- [MKW](#mkw), `runtime/gfx/vk/mem/vk_memory.c:293-349`, caches only unambiguous pool lookups and
  supports checking every result. `exec/vk_exec.c:411-425` counts draws and recording time before
  splitting. Extra passes and memory synchronization can cost more than they save. The final part
  still owns guest completion.
- [Longshot](#longshot), `gpu/vk/vk_memory.cpp:174-185,220,936`, handles overlapping pools and
  tracks replacement of the mapping table. `gpu/vk/vk_replay.cpp:435,2534-2538,2861ff` accounts
  for GPU writes and pass boundaries while submitting work in parts.
- [DKB](#dkb), `runtime/vk_memory.c:137-139,980-1028`, checks the full result including the current
  buffer selection. `runtime/vk_sync.c:1004-1006` and `runtime/vk_exec.c:4404` exclude the early
  guest fence when object motion needs per-submission data. Keep the lifetime of the entire job in v2,
  including queued solid draws and history. A GPU submission and a guest-visible fence are distinct.

### Measured overlap and CPU samples

Use `--frame-link 1 --prof 1 --prof-frames 680-1250` on separate runs. In window frames 825 through
1014 there were exactly four jobs per picture for both Game and DLAA. In the DLAA run the largest,
two jobs before the picture, spent a median 11.375 ms from replay start through submit and 6.958 ms
on the GPU. Game measured 8.993 and 3.841 ms on that job. The following job took 0.608 and 1.659 ms
with DLAA. Its CPU work could overlap the previous job's GPU work. The large job's own GPU commands
could only start once submitted. The final picture copy cost 0.019 ms of GPU time in each case.
This explains why individual GPU times below 16.67 ms can still miss a 60 Hz step. Sampling affects
timing. Use the independent, uninstrumented trials below to quantify the player-facing result.

The replay thread in that DLAA sample spent 430 of 2,460 busy samples under `span_of` and 226
under `nvn_gpu_to_host`. 182 stacks contained both. Their union was 474 samples (19.3%), including
224 in Windows lock calls. Game had 475 samples in the same two paths. DLAA added the extra object
pass, including 244 samples in object selection and snapshot and 91 in replaying the matching solids.
Moving less raster work to the GPU alone cannot remove these CPU costs.

### Pose and buffer work in the introduction

Four local versions isolate the main changes. A is the executable used by the player at 19:32,
C adds the [object history changes](../dev/reference/vk-backend.md#object-history) and the clip fix
(which is inactive with this device's capabilities). D adds the front end's
[address translations](../dev/reference/nvn-objects.md#memory-pools). E adds
[per-recording mirror reuse](../dev/reference/vk-memory.md#mirror-refresh). The object code
keeps the same geometry key and every position bank. It searches at most once per generation for
consecutive banks of an identical normalized key. It compares the two saved poses, avoiding a
second guest read. Clearing the new generation touches the small slot headers.
The camera test can stop at the first exact projection match.

The sampling procedure above gave the following counts. The same call stack can include both
address functions. Only the union column counts each sample once.

| Version | Busy | Pool lookup | Address translation | Union | Locks in union |
|---|---:|---:|---:|---:|---:|
| C | 2,460 | 430 | 226 | 474 (19.3%) | 224 |
| D | 2,325 | 310 | 82 | 336 (14.5%) | 114 |
| E | 2,175 | 163 | 80 | 178 (8.2%) | 29 |

In a diagnostic E run, every reuse was checked against a fresh locked answer when the generation
stayed the same. The comparison included the host address, length and, for mirror reads, the
Vulkan buffer and offset. There were 26,863,474 mirror hits in 31,796,342 requests and no disagreement.
The check adds significant work and was absent from the timed builds. A separate E run reused
29,194,830 of 32,737,462 lookups. Reuse counts include the whole 33 seconds.

Reproduction for the tables below on the machine and base revision above, 2026-12-17 BRT.
Start each process with independent copies of the same settings, save and warmed cache. Use
docked 2560 × 1440, Vulkan, automatic low latency, two preparation threads, no window, no physical
controller, null audio, no validation, sampling, recording or screenshots. Enter Free Play doubles
on the Academy mushroom court, keep the player introductions. Match the first GTAO announcement
to the largest upload within 1.5 s having GPU time over 3 ms. This identifies the first large court
frame (18.23–18.64 MiB). Take offsets +25 through +250 inclusive, 225 adjacent console-display
intervals per process. CPU players can vary. Keep slow intervals. The frame rate is the reciprocal
of the mean interval, the long count uses intervals over 23 ms, and times are medians from the
Vulkan frame table. These are game-clock rates. There is no swapchain scanout in this test.
Pipeline creation time was zero in every measured window.

| Order | Method | Frames/s | Long | Record ms | GPU ms | Present to done ms |
|---|---|---:|---:|---:|---:|---:|
| A1 | DLAA | 45.76 | 70 | 12.13 | 8.18 | 19.17 |
| C1 | DLAA | 48.04 | 56 | 11.34 | 7.48 | 17.96 |
| C2 | DLAA | 50.75 | 41 | 11.56 | 6.85 | 17.39 |
| A2 | DLAA | 49.82 | 46 | 11.71 | 7.01 | 17.94 |
| C | Game | 60.00 | 0 | 8.72 | 6.00 | 13.88 |
| C | FSR Native AA | 50.19 | 44 | 11.20 | 6.94 | 17.18 |
| C | DLSS Quality | 51.14 | 39 | 11.43 | 6.51 | 17.20 |
| C | FSR Quality | 50.94 | 40 | 11.17 | 7.18 | 17.54 |
| D1 | DLAA | 50.94 | 40 | 10.48 | 7.62 | 17.34 |
| C3 | DLAA | 46.87 | 63 | 11.27 | 8.44 | 18.95 |
| C4 | DLAA | 50.56 | 42 | 10.83 | 7.28 | 17.21 |
| D2 | DLAA | 53.57 | 27 | 10.43 | 6.70 | 16.29 |
| E1 | DLAA | 52.53 | 32 | 9.86 | 7.71 | 16.66 |
| D3 | DLAA | 54.22 | 24 | 10.48 | 6.41 | 16.09 |
| D4 | DLAA | 50.75 | 41 | 10.55 | 7.95 | 17.62 |
| E2 | DLAA | 54.00 | 25 | 9.73 | 7.40 | 16.33 |
| E3 | DLAA | 54.22 | 24 | 9.67 | 7.35 | 16.16 |
| A3 | DLAA | 48.91 | 51 | 11.38 | 7.78 | 18.31 |
| A4 | DLAA | 47.70 | 58 | 11.36 | 8.42 | 18.84 |
| E4 | DLAA | 53.36 | 28 | 9.83 | 7.59 | 16.58 |

The last alternating block compares the player executable directly with E. Over 450 intervals per
version the game rate went from 48.30 to 53.79 frames/s. Long intervals went from 109 to 52.
E lowered the median recording time in each pair. GPU time also varied, even within one version.
The data support a saving in CPU work and a remaining stall at this busy camera. No route establishes
a constant percentage gain across courts or devices.

A validation replay of the 8,200-frame point with C still drew all 586,437 moving solids and
processed 2,730 views, with zero validation messages, skipped commands or budget refusals.
Against the earlier DLAA diagnostic, mean absolute RGB differences in 12 selected frames were at
most 0.028 on the 0–255 scale. Individual edges could differ (up to 128 on 6954). The frames
at 7377, 7388 and 7470 matched byte for byte. These checks cover the transition. Temporal output can vary from run to run.

### Getting the first draws onto the queue

F adds [early submission](../dev/reference/vk-backend.md#early-submission) to E. The replay thread
can hand the first completed passes to the GPU while it records the rest. This addresses a dependency
between two stages of each picture. Only the last submission signals completion. Each part gets its own
mirror refresh and timestamps. An early part cannot contain an outstanding CPU-visible store.
The opt-out is `--vk-submit-draws 0` (named `--vk-first-submit-draws` then).

Same introduction, time source and +25 to +250 interval as above. Change only the threshold, using
the same F binary and warming inputs each time. The GPU column sums execution of both parts.

| Draw threshold | Frames/s | Long | Record ms | GPU ms | Present to done ms | p95 ms |
|---|---:|---:|---:|---:|---:|---:|
| 0 | 54.88 | 21 | 9.56 | 7.39 | 16.05 | 16.81 |
| 1,500 | 59.47 | 2 | 10.46 | 6.86 | 13.57 | 15.56 |
| 1,500 | 58.44 | 6 | 10.67 | 7.09 | 13.86 | 17.15 |
| 0 | 52.12 | 34 | 10.30 | 6.96 | 16.37 | 17.79 |

The extra submission can cost CPU time. Overlap cut long intervals from 55 to 8 per 450, with a
smaller end-to-end median in both pairs. The 8,200-frame validation replay split 1,183 jobs out of
24,470. It still submitted all 586,437 moving objects, with no validation messages or skipped commands.
The Game replay before and after the queue and camera changes matched in all 37 compared frames.

The ordinary rally on that same court was lighter. In seven separate runs with the introduction skipped
and the player repeatedly pressing A, the interval from 26 s inclusive to 40 s exclusive had 839 adjacent
display intervals, every one at 60 Hz. Median recording times in ms were 5.14 and 6.11 on A with DLAA,
4.99 and 5.37 on E with DLAA, 3.89 with Game on E, 4.97 with DLSS Quality on E and 5.16 with FSR
Quality on E. No shader or pipeline work was charged to those intervals. The test covers one rally
camera. The same rate in the introduction and on other courts needs separate evidence.

### Camera movement during player entrances

At the revisions above, Longshot (`gpu/vk/dlss_math.h:90-100`) checks reprojection overlap.
MKW (`runtime/gfx/vk/exec/vk_temporal.c:1552-1557`) compares matrices, DKB
(`runtime/vk_dlss.c:573-579`) has large-motion thresholds, and TotK
(`runtime/vk_dlaa.c:1566-1569`) handles resets with matched matrices. This game has a rapid, smooth
turn as well as short two-step cuts. G adds a three-pose
[continuity test](../dev/reference/vk-backend.md#camera-mathematics) to F. It compares the changes
in the camera basis, eye and field of view. It does not change the game's dissolve.

In the instrumented Academy opening the 41 steps on frames 1302–1342 continued, including a turn of
4.37 degrees per frame. Frame 1356 still reset. All 25 steps of the zoom at 1558–1582 continued.
On Stadium grass the matching sequences were 1232–1272 and 1488–1512. The change of shot at 1286
still reset. On the point capture the cut count went from 17 to 8. The three transitions at 6929,
7357 and 7358 still reset. Validation on G evaluated 2,730 views of 2,731, drew all 588,049 moving
objects and reported no validation messages. Fewer resets let the renderer pair more objects. This
test checks camera decisions. It cannot establish the correctness of individual grass blades.

### Returning from the PC menu

H is G with a second [scale decision](../dev/reference/vi.md#native-render-resolution) guarded by the
full-resolution choice. The game's own 1.1.1 executable was inspected locally on 2026-12-17. The offsets
below are relative to the NRO for the exact build in `recomp/versions.py`. Only observations are recorded.
At +0x11f94d0..+0x11f9514 the game chooses a load sample using focus. Focus lost sends 1000.
The controller at +0x11a4360 reduces the scene after repeated samples over 99 or a sample of 1000.
It can reach 40%, and it waits for a run of low samples to recover. This runs after the earlier
tier selection at +0x125ea7c.

On Academy clay with native AA, 2560 × 1440, a hidden Vulkan window and the same input script, I
opened the PC menu twice without changing settings. At game scale the entrance went to 1576 × 886
at 19.661 s until 21.470 s. Closing the menu exposed 1024 × 576 at 31.637–32.040 and 42.630–42.981 s.
At 100% both returns held 2560 × 1440, including 1,375 evaluated views in the whole run. Five more
open/close cycles in an ordinary full-resolution launch with H kept 2560 × 1440. On G the immediately
preceding ordinary launch had selected 100% yet still dropped to 1584 × 891 for 0.333 s during entry.

### The missing grass draw

Observation on 2026-12-17, same machine and 1.1.1 data as above. The Stadium grass stream has
2,580 presents. Ignoring indirect draws in a diagnostic replay removed 1,429 draws yet yielded the
same five comparison images as keeping them. The shell was drawing. The separate grass geometry
was missing, including with the original AA. Temporary Vulkan pipeline-statistics and precise occlusion
queries in a local replay isolated the failing stage. Counts below are for the same indirect draw in
frame 1450. The query label is the number of completed draws before this draw, one less than the
one-based draw number in the trace.

| Translation | Patches | Evaluation invocations | Geometry invocations | Geometry primitives | Passed samples |
|---|---:|---:|---:|---:|---:|
| Before | 122 | 59,664 | 71,680 | 0 | 0 |
| ALD index preserved | 122 | 59,664 | 71,680 | 0 | 0 |
| ALD and indexed bank | 122 | 59,664 | 71,680 | 143,360 | 575,724 |

Two issues were independent. A multiword load could first overwrite the register holding its vertex
index. The geometry stage also used an indexed constant load to select a material. Its driver slot
was only 0x650 bytes long, but the address register started at 0x10000 plus a table index times eight.
The bounded read returned zero, a material for which the shader exits. The program has a 512-byte
inline constant table, exactly 64 records. Five first words are nonzero. The upper half of the address
selects slot one. This agrees with the independent [description of LDC.IS](https://git.dukantic.fr/dukantic/nxnative_patch/src/commit/ccd834e06a3938834bb5579e2ccc6a0ad13d3970/docs/reference/shaders.md)
at `ccd834e06a3938834bb5579e2ccc6a0ad13d3970` (nxnative_patch, project MIT with separate third-party
terms, facts only). The new implementation uses this translator's existing word views and bounds checks.
All 1,180 nonempty patch draws in the capture now emitted geometry and passed samples.

The static scan decoded 360 indexed reads in 255 programs, 199 fragment, 96 geometry, 64 vertex and one
control-stage read. The union of the affected programs and every geometry and tessellation program was
266 keys. All passed translation and standalone SPIR-V validation. The local build's two packs contain
739 and 35,045 translations. Directly comparing their 107 and 266 respective entries to the isolated
build found no differences. A full 2,580-frame validation replay had no missing translations, skipped
draws or validation messages. All ten inline-constant readers had constants present. This tests the
rendering path, not a claim of pixel identity with the console.

### Occlusion on the grass

The original ambient pass sampled a jittered depth surface after temporal resolution. Its per-pixel
horizon result was applied without filtering. The colour of a pixel on a fine blade could change sharply
even where the underlying resolved colour was quiet. I adds a [bilateral mask filter](../dev/reference/vk-backend.md#optional-scene-quality)
to H and the new shader packs. The colour itself never enters the neighbourhood calculation.

In a synthetic 263 × 251 Vulkan dispatch with a flat area, a thin depth step, sparse microrelief,
a checkerboard colour channel, varying alpha and sky, the standard deviation of the red attenuation
on the microrelief fell from 20.92 to 5.18 out of 255. Its mean was 9.35 in both. The step still produced
a contact shadow. No alpha, colour ratio, plain area or sky errors were detected in the filtered image.

On the same DLAA replay with the corrected grass, subtract the encoded RGB from the matching frame
with ambient occlusion disabled. Average the three channel differences per pixel. The step statistic is
the RMS of the differences between vertically adjacent pixels of this shadow signal. Coordinates are
from top left. The comparison uses exactly the same underlying scene and reconstruction.

| Frame and region | Mean before / after | Vertical step RMS before / after | 99th percentile absolute step before / after |
|---|---:|---:|---:|
| 1450, (520,845), 435 × 207 | 15.76 / 15.82 | 16.08 / 3.71 | 46.33 / 11.67 |
| 1950, (340,1057), 435 × 200 | 9.37 / 9.49 | 11.61 / 4.77 | 42.33 / 18.33 |

The 2,580-frame replay on I with original AA and validation completed with zero skipped draws and zero
validation messages. The measurements concern high-frequency shading, not all temporal artefacts.
