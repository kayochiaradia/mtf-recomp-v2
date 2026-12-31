# PC runtime review, 2026-12-17

Working tree based on `05e3664`. This pass used local source comparisons, Clang static analysis on 244 Windows
runtime C translation units, the project gate, disposable fixtures and the existing frame logs. Manual review
focused on paths that could lose data, report success incorrectly or explain the court entry slowdown.
There was no new live game run or paired v1/v2 benchmark. No source code was imported.

## Comparison

| Local source and licence | Evidence relevant to v2 |
|---|---|
| MarioTennisFeverRecomp, MIT, `cf470a7a753d3ee1b8ea165717ed3923d40baa3d` | `runtime/core/files/fs_host.c` calls `save_recover` before creating the root. `runtime/gfx/vk/vk_pipeline.c` prioritises a draw requesting a queued build. |
| [mkw-recomp](https://github.com/adriadam10/mkw-recomp), MIT, `97364a250b653bbfb0e747d75cedef3d0c3b2346` | `runtime/sdk/fs/fs_host.c` also recovers before creation. `runtime/gfx/vk/pipe/vk_pipe_keys.c` separates requested work from boot preparation. |
| [totk-pc-recomp](https://github.com/valentderah/totk-pc-recomp), MIT, `1657c6b4409dbc9d5a3d56029886d6d8e216c72e` | `runtime/fs_host.c` checks for interrupted commits first. `runtime/vk_pipeline.c` coordinates cache copies with builds and checks for quiet periods. |
| [Longshot](https://git.magicbean.dev/MagicBeanDev/Longshot), GPL-3.0, `8fd3b3beab772a38d0dd5c660281a3ad2a9e9951` | `host/nn_fs.c` checks pending journal recovery at mount and commit. `docs/dev/reference/pipeline-states.md` describes merging state lists and preparing the referenced pipelines before the title. |

The common save rule applies to v2's own versioned directories. A damaged marker gives no reliable way
to distinguish a finished commit from an interrupted copy. Choosing the highest directory number could
promote unfinished data. The service therefore stops the mount before destructive cleanup.

## Corrections and checks

| Area | Evidence and result |
|---|---|
| [Save store](../dev/reference/saves.md#the-store-on-the-host) | The old reader accepted `c1junk`. The new fixture checks missing, invalid and inaccessible markers, missing commits and reopening after repair. Only journal names are swept. Incomplete directory reads and overlong copy paths now fail. |
| [Capture replay](../dev/reference/replay.md#how-it-works) | Short records could appear successful or end the process. Synthetic cases now return a replay error before dispatch. The Python reader also checks short headers, names, samplers and texture writes. |
| [Controller scripts](../dev/reference/input.md#pad-scripts) | An isolated Windows harness accepted nine malformed steps before the fix. All nine now fail with the line number, including nonfinite time, overflow, empty axes and stray separators. Two valid controls passed. Physical mappings were unchanged. |
| [Shader variants](../dev/reference/vk-pipelines.md#module-variants) | An isolated allocator refused the SPIR-V output allocation. The builder returned no output, zero words and a diagnostic. With allocation restored the synthetic module was unchanged. |

## Where the frame time goes

Reanalysis of the [four earlier runs](window-and-input.md) on 2026-12-17, Windows 11, Core i9-11900K,
RTX 5080 driver 621.47, tree based on `05e3664`, Free Play Academy clay, 2560 x 1440 SMAA High, warm caches.
Join the frame tables by frame number in the same court entry window. Each run had one frame with 97.71 MiB
uploaded. The gaps below are the differences from the preceding frame for `shown_ms` and `present_ms`.
The GPU and recording columns are the counters on the second frame. These timings overlap.

| Queue | Frame | Shown gap (ms) | Guest present gap (ms) | GPU (ms) | Recording (ms) |
|---|---:|---:|---:|---:|---:|
| Shared | 5118 | 117.856 | 98.786 | 6.318 | 22.45 |
| Separate | 5174 | 126.797 | 107.894 | 6.331 | 22.40 |
| Separate repeat | 5172 | 120.872 | 101.760 | 6.443 | 21.90 |
| Shared repeat | 5175 | 113.227 | 94.232 | 6.445 | 21.84 |

The transfer coincided with the largest gap in three runs. The fourth peaked at 140.210 ms on a different
frame with a 47.23 MiB upload. Other gaps over 100 ms occurred with zero upload. The first comparison to
make is the work and waits between guest presents on the same route in both versions, including texture
preparation and submission. A replay alone omits the game's CPU work.

The four logs reported zero skipped draws and dispatches. The runtime prepared 4,069 of 4,071 listed
pipelines ahead of use. Two local synthetic shader keys were unavailable. No draw waited for preparation
and no new pipelines were built during entry or play. This leaves little evidence for changing boot
scheduling to address this particular warm-cache slowdown. Cold starts remain a different measurement.

## Remaining coverage and priorities

1. Check the [audience compute program](../dev/game/rendering.md) on a tournament route. The translator
   validates 3,120 of 3,121 dumped shaders. The one [known gap](../dev/reference/sm86-translator.md#failures)
   needs runtime texture selection. [Tournament runs](../tested/README.md) recorded skipped compute work.
   The evidence does not identify a particular visual defect or explain the clay-court delays.
2. Recheck the separate SDK startup race documented in the [test notes](../tested/README.md) on repeated
   launches. The normal gate covers generated CPU code, kernel, services, audio, video, NFC, input and UI
   fixtures, shader translation, settings, setup and launcher tests. It does not exercise every scene or device.
3. The [coverage table](../coverage.tsv) has 712 pending rows out of 2,466, including 626 imports, 73 NVN
   names and 13 SVCs. Prioritise rows reached by a failing route. A pending name alone cannot establish a bug.
   The normal gate allows pending rows and the one known translation gap.
4. The second static scan still produced 16 diagnostics. Some paths assume a missing vertex stage despite
   key validation or a populated video queue with zero capacity. Others need focused evidence, including
   shader analysis and font outline handling. No speculative changes were made to these paths.

The standard gate passed. Windows reported 245 runtime tests, the separate Vulkan validation replay passed,
and Ubuntu 24.04 under WSL reported 241 runtime tests with llvmpipe. Both totals include conditional skips.
There were 478 Python tests and 83 Rust tests passing, with one opt-in Rust timing test ignored.
Real DLSS and FSR libraries, physical controllers and other GPU vendors were outside this run.

## Compute texture follow-up

The compute gap recorded above was addressed after the review. The local nxnative snapshot
`d7a32c04b969f8fa9cf4a0dc7e12da7126025de5` (MIT, facts only, `docs/reference/shaders.md`, Indexed texture
handles in NVN2 compute c0) describes how the control section distinguishes indexed combined textures from
ordinary uniform buffers. MKW at the revision above also derives resource offsets from control counts in
`runtime/gfx/nvn/host/gfx_shader_refl.c`. Here the Vulkan binder already fills the native table. The translator
uses those same offsets and ordinary per-texture bindings. No source was copied.

On 2026-12-17, base `05e3664`, Windows 11, i9-11900K and RTX 5080 driver 621.47, the 110 s tournament route
at 2560 x 1440 with SMAA High, validation enabled and low latency off recorded 3,055,308 graphics draws and
11,735 compute dispatches. None were skipped. The log reported zero unusable shaders and zero validation
messages. This checks execution. It does not compare audience pixels to the console.

## Court entry follow-up

On 2026-12-17, same Windows machine, driver, base revision and Free Play Academy clay route as above.
2560 x 1440 SMAA High, automatic low latency, shared queue, warm caches, isolated copies of saves and
configuration, 50 µs mutex spin and handoff off. The entry window runs from 0.4 s before the viewport
warning through 11.5 s after it. The earlier port's `runtime/core/kernel/kernel.c` (`block_inner`) and
`runtime/gfx/nvn/nvn_api_cmd.c` helped separate host scheduling from rendering. The TotK revision
above already walks complete rows in `runtime/tex_deswizzle.c` for the X1 layout. v2 has a row path
for both orders. No implementation was imported.

With wait counters and 1 ms sampling on frames 4400–5450, the CPU profile included SDK mutex waits
in `sync_arbitrate_lock` and host condition waits. A contender arriving just after a grant could go
straight to sleep while the winner was still polling. The kernel now recognises that awake winner
under the kernel lock. Existing deadlines, ownership order and the option for sleeping winners stay
unchanged. See [mutex polling](../dev/reference/threads.md#mutex-spin).

| Profiled run | 97.71 MiB frame | Display gap ms | Guest gap ms | GPU ms | Recording ms | Host mutex sleeps | Sum of grant to lock ms | Entry gaps >100 ms |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| Before | 5171 | 134.865 | 114.28 | 6.303 | 24.10 | 8467 | 43.572 | 7 |
| Awake winner | 5184 | 91.494 | 71.08 | 6.486 | 23.66 | 119 | 4.187 | 0 |

No pipeline was built on either of those frames. The second run had the new audience pipeline in
the startup list. Over that run 20,459 of 20,519 polls during owner resumption ended in a grant
without a condition wait. Summed waits overlap across threads. The counters cannot apportion the
display gap exactly.

Temporary timers around the upload arena allocation and level preparation found 44 large tiled
levels at entry, about 81.72 MiB in total. With the awake winner change in both runs, unpacking
these levels took 15.548 ms one row at a time and 14.773 ms with [four rows together](../dev/reference/vk-formats.md#block-linear-order).
Requiring heights divisible by four missed the 959 and 1023 row levels and took 15.447 ms. These
single observations suggest a small saving. The transfer volume and GPU copy commands are unchanged.
The timers were removed for the following runs.

| Final build, profiler and wait counters off | 97.71 MiB frame | Display gap ms | Guest gap ms | GPU ms | Recording ms | Entry gaps >100 ms | Following 30 s FPS | Worst during play ms |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| First | 5184 | 95.409 | 76.36 | 6.439 | 22.41 | 0 | 58.713 | 395.24 |
| Repeat | 5185 | 85.622 | 66.31 | 6.458 | 22.22 | 0 | 59.992 | 23.90 |

These were the largest gaps at entry. The two earlier shared-queue runs measured 117.856 and
113.227 ms on the 97.71 MiB upload. Entry still exceeds one 60 Hz frame. The first final run had
a separate pause at frame 6417 about 30 s after entry started. The submission call for job 25552
took 380.08 ms, the presentation thread waited 357.04 ms for the queue lock, GPU work was 5.944 ms
and there was no texture upload. This did not recur in the repeat. The reason for the long
submission remains unknown. Neither run skipped graphics draws or compute dispatches.

## Spatial filters and the shirt hem

On 2026-12-17, same Windows machine, driver, base revision and Academy clay route as above, version
1.1.1, 2560 x 1440 scene and output. Captured 5,261 frames and replayed the same submissions with
both filters off, the game FXAA enabled, and SMAA High. All three runs used immediate offscreen
presentation. Compare the same replay frames across modes. Memory rewritten outside NVN [can differ
between capture and replay](../dev/reference/gfx-backend.md#capture-files).

The MKW revision and licence in the comparison table above apply here too. Its
`docs/project/upscaling.md` and `runtime/gfx/vk/exec/vk_temporal.c` identify the game's own
three SMAA passes and the tonemapped scene before the blend. Its temporal replacement uses scene
depth, jitter and motion vectors. MTF has a different draw sequence. Here the FXAA switch controls
the game's composite and host SMAA 1x runs on the composed crop including the game HUD, before
the host overlay. Neither spatial method uses previous frames.

With synchronization validation, the 64 x 64 synthetic replay changed 18 pixels on Low, 33 on
Medium and 65 on High compared with Off. All were within one pixel of a colour transition.
There were zero validation messages. The SMAA wrapper uses linear sampling with clamped coordinates
and writes zero for edgeless pixels. All three passes use UNORM, so the final mix is in display
encoding, a fallback described in the included `SMAA.hlsl` integration notes.

In the close view at frame 5100, the trace showed the post pass followed by the recognised
FXAA composite. FXAA changed 216,111 RGB pixels and SMAA High changed 142,271 compared with Off.
During play at 5200 and 5214 the post pass wrote to the final colour target directly. There was
no FXAA draw to replace. Each of 5200–5215 had identical PNG bytes between Off and game FXAA.
SMAA High changed 265,691 pixels at 5214, including the hem and the HUD.

The narrow dark line between the green shirt and light shorts was visible with both filters off.
For a local measure, take columns 1420–1449 at frames 5203–5215. In each column find the first
green pixel in rows 950–1013 with a light neutral pixel six rows below, using the unfiltered frame.
Green means G > 80, G > 1.25 R and G > 1.2 B. Light neutral means min RGB > 100 and range < 55.
Take the minimum green value in that seven-pixel vertical span for each mode. The mean absolute
change between consecutive frames across the 30 columns was 63.76 of 255 with Off or FXAA and
39.88 with SMAA High. This measures a moving edge, including animation. It cannot establish the
cause of the dark line or whether it also appears on console.

In a separate live run with game FXAA on and SMAA off, the composite was present in all 13
sampled frames (5000–7000 every 200, plus 5750 and 5850), including the serve at 5600 and play
at 6200. The replay result therefore applies to those recorded commands. It does not establish
that FXAA is always absent during play. The runs differed in timing and capture overhead. Neither
the cause of that difference nor the console's choice of passes was established.

## Optional scene effects across modes

Measured 2026-12-17 on Windows 11, Core i9-11900K, RTX 5080, NVIDIA 621.47, Vulkan 1.4.357,
working tree based on `05e3664`, game 1.1.1 at 2560 x 1440. Compare the same 2,088 recorded practice
frames with both AA methods off as the baseline. Each row changes only the named settings. The SMAA
preset in these comparisons is High. Count a pixel once if any RGB channel differs on the replay PNG.
These are differences from the baseline, with no score for quality or speed implied. Capture replay
has the [known memory limitations](../dev/reference/gfx-backend.md#capture-files).

| Setting | Opening video, frame 1000 | Practice, frame 2080 | Mean absolute channel change in practice, out of 255 |
|---|---:|---:|---:|
| GTAO | 0 | 870,526 | 1.9304 |
| Scene-only SMAA | 0 | 317,055 | 0.8416 |
| Full-picture SMAA | 85,171 | 273,923 | 0.8240 |
| High resolution shadows | 0 | 130,372 | 0.1545 |
| Selective anisotropic filtering | 0 | 2,521,119 | 4.9283 |
| All four options with scene-only SMAA | 0 | 2,737,984 | 6.8234 |

No RGB channel increased with GTAO alone at frame 2080. The 313 fully white pixels of the advance
indicator in columns 1810 through 1854, rows 540 through 582, kept their values in all six comparisons.
That sample says nothing about translucent HUD pixels or every glyph. The scene-only switch is checked
by tracing the order of draws in addition to the pixel comparison.

For live runs, use the [controller routes](../dev/game/routes/README.md) with isolated save folders,
`--vk-validation 1 --vk-trace-shots 1 --gtao 1 --shadow-hd 1 --texture-af 1 --fxaa 0 --smaa high --smaa-scene 1`.
The lines below list sampled post-process draws with matching HDR input and sampled depth. Timing depends
on the machine. Adventure used additional skip and advance presses. Doubles added a Plus press at 140 s
and A every two seconds from 200 to 208 s.

| Route | Frames | Observation |
|---|---|---|
| Practice | 2130, 2320 | First tutorial court on a new save. |
| Adventure | 7200, 8200, 9400, 10600 | The preceding video at 6400 had no matching 3D post-process draw. |
| Tournament | 4650, 5150, 5600 | First match on a copy of a post-tutorial save. |
| Free Play doubles | 6400, 6900, 7300, 7700, 8200, 8700, 9300, 9900 | Four players on the Academy hard court. Serve at 8200 and rally at 8700. A missing depth match at 158 s bypassed occlusion. |

All four runs logged 4x selective filtering, four 2048 x 2048 shadow layers, GTAO and SMAA before
the UI. Each ended with zero skipped draws, skipped dispatches and Vulkan validation messages.
Every route created three NVN window textures in format `0x38` (`RGBA8_SRGB` in `vk_format.c`).
The HDR lighting attachment is an input to the game's tone mapper. The measured output is SDR.
No HDR display mode was enabled or simulated. Other modes, cameras, GPUs and physical displays
were not assessed by this comparison.

## Graphics menu and temporal resolution

2026-12-17, working tree over `05e3664`. The comparisons below informed the organisation and naming.
Only behaviour and interface structure were compared. The adapters and UI changes use the v2 interfaces.

| Project and licence at the inspected revision | Observation |
|---|---|
| Longshot, GPL-3.0, `8fd3b3beab772a38d0dd5c660281a3ad2a9e9951` | `docs/user/graphics-and-controls.md` groups native AA with its engine, and exposes model and sharpening conditionally. |
| OrbitalsRecomp, MIT, `f522f8610634648aa718c0879f148d91cb586744` | `runtime/ui/menu/settings_tabs.cpp` separates display and rendering, names DLAA explicitly and shows the working size. |
| mkw-recomp, MIT, `97364a250b653bbfb0e747d75cedef3d0c3b2346` | `runtime/ui/pages/settings/settings_rows.h` suppresses inapplicable controls and empty headings, with diagnostics at the end. |
| MarioTennisFeverRecomp, MIT, `cf470a7a753d3ee1b8ea165717ed3923d40baa3d` | `runtime/ui/menu.cpp` provides a dedicated DLAA quality. |
| mtf-recompiled, MIT, `abdf720b1285003651f9c241af340116874a9d11` | `runtime/ui/menu.cpp` keeps preset effects separate from resolution with conditional DLAA. |
| totk-pc-recomp, MIT, `1657c6b4409dbc9d5a3d56029886d6d8e216c72e` | `docs/settings.md` separates diagnostics from HUD controls. |

The v2 menu keeps seven tabs. Display controls the window and presentation. Graphics contains resolution,
a single method and its applicable controls, then scene effects. Sound, Controls, Game and Interface keep
their existing boundaries. Diagnostics stay in Advanced. Game original leaves FXAA or SMAA in charge.
Off preserves both settings without running either. Native AA uses the output resolution. The smaller
modes lower the 3D attachment sizes and restore the output before the HUD. A recognised scene is required.

The runtime uses the optional libraries recorded in [the installer manifest](../../assets/vendor-runtimes.json).
On this RTX, NGX and FSR 3.1.6 passed the live probes. XeSS-SR also ran in an explicit development replay.
The game restricts DLSS to NVIDIA and XeSS to Intel, and permits FSR on any compatible adapter. A saved
foreign selection remains portable. The menu hides both the choice and its help line.
[Settings tests](../tested/settings.md#temporal-methods-and-turning-aa-off) report the observations.
