# Vulkan pipelines

## What it is

(Phase 5c.) How the Vulkan back end turns a draw's state into a `VkPipeline`: what is dynamic, what is in the key,
the pipeline layout, the module variants a pipeline may need, and the driver's pipeline cache on disk
(`runtime/gfx/vk/vk_pipe.c`, `vk_spirv.c`).

## How it works

### Dynamic state and the key

Everything Vulkan 1.3 can set at draw time is dynamic: viewports, scissors, cull mode, front face, topology within its
class, depth and stencil tests, vertex strides, depth bias, blend constants, stencil masks and reference, line width,
primitive restart, rasterizer discard. The key (`VkGfxKey`) holds the rest: the program's shader keys, the formats of
the vertex attributes the vertex shader reads, the attachments' formats, blending per target, the channel masks, the
sample count and mask, alpha to coverage, depth clamp, the polygon mode, the point size and the device's depth mode.
A pipeline is made on first use, on the replay thread, with dynamic rendering (no render pass objects), and kept for
the run in a hash table by key; one an earlier run made is made ahead of its draw (`#made-ahead`). A compute pipeline's key is its shader.

On a graphics pipeline switch, the replay thread hashes the 224-byte key with the x86-64-v3 CPU's CRC32C
instruction, eight bytes at a time. The table used by prewarming selects buckets the same way. Both tables
compare every byte of a candidate key before using its pipeline. Consecutive draws with the same key skip
hashing. The on-disk key list has its own FNV-1a checksum.

On 2026-12-17, an isolated lookup benchmark used 3,574 distinct graphics states from the local cache,
with shader keys mapped to sequential runtime IDs. It looked up each state 250 times in a shuffled order
and checked the returned entry each time. Across four samples per build, lookup took 191–195 ns with
byte-wise FNV-1a and 31–32 ns with CRC32C. The longest chain in the 4,096-bucket table went from six
entries to five. Both used clang `-O2 -march=x86-64-v3` on Windows, i9-11900K, checkout `05e3664`
with local changes. This benchmark runs on the CPU.

Four 126-second Academy clay runs on that checkout used the RTX 5080, driver 621.47, at native 1440p
with SMAA High, the same scripted inputs and a fresh copy of the same warm cache and save each time.
Only the bucket hash differed between the two binaries. Entrance counts use the first 11.5 seconds
from the court viewport marker. Match statistics use the following 30 seconds.

| Run order | Mean CPU recording (ms) | Presented FPS | Match intervals >25 ms | Entrance intervals >100 ms |
|---|---:|---:|---:|---:|
| FNV-1a 1 | 8.07 | 59.98 | 0 | 7 |
| CRC32C 1 | 7.77 | 59.98 | 0 | 6 |
| CRC32C 2 | 7.35 | 59.93 | 4 | 6 |
| FNV-1a 2 | 7.96 | 59.96 | 1 | 3 |

The CRC32C runs both used less mean recording time. Presented FPS stayed near the 60 FPS cap, and
the entrance still had frames over 100 ms in every run. An interrupted CRC32C run was excluded and repeated.
The Windows Vulkan replay passed 52 checks with validation. On Ubuntu 24.04 under WSL, llvmpipe
passed the replay without the layer. With validation, both builds reported the same unsupported
blit destination format (`B10G11R11_UFLOAT_PACK32`, VUID 02000). The later
[copy through colour views](vk-backend.md#transfers-reports-and-events) fixes this validation error.

### The layout

One descriptor set per pipeline: each stage's bindings in its own range (`vk_shader.c` renumbers a module's bindings
into its stage's range), one layout per program (its shaders' translations), shared by every pipeline of that program.

### Module variants

If allocating the SPIR-V output header fails, the variant builder returns no module and zero words with a
memory diagnostic. This follows the same failure path as allocation errors later in the rewrite.

Vulkan checks the interface between stages and the vertex input types, where the console's driver does not. Three
cases in this game's shaders need the module changed for one pipeline (`vk_spirv.c`, on the SPIR-V words; a variant
is made once per translation and change, under the translation's lock (`vk-shaders.md#translations-and-front-end-shaders`),
and the shader's own module is used when nothing changes), and a fourth comes from the device's viewport limits:

- **Integer vertex formats.** The translation reads every attribute as `vec4`; an attribute whose format is an
  integer (`R8G8B8A8_UINT`, ...) must be read by an integer input (the validation layer's 08733). The variant retypes
  those inputs to `uvec4` or `ivec4` and puts a bitcast after each load, so the shader sees the same bits the
  console's `vec4` read gives.
- **A passthrough geometry program** copies all 32 generic outputs; Vulkan requires each input it reads to be written
  by the vertex program (VUID-RuntimeSpirv-OpEntryPoint-08743) and limits the total components (06272). The variant
  demotes to private variables the inputs the vertex program does not write and the outputs nothing reads after it.
  (The old project's translator patch 0019 did the same in its translator; here it is per pipeline, so one module
  serves every vertex program.)
- **Fragment programs** reading inputs no stage before writes and writing outputs to targets that are not set (the
  console drops them): those inputs and outputs become private variables.
- **A viewport past the device's limits** in a program that does not fan out by its viewport mask (the key's
  `vp_fix`, `vk-caps.md#viewport-limits`): the last stage before the rasteriser moves its position by a pushed
  `vec4` (`vk_spirv_position.c`, applied after the interface's changes). Its pipeline has its own layout with that
  16-byte push range. A variant the rewrite refuses is not made: the draw takes the pipeline without `vp_fix`.

A demoted input starts at (0, 0, 0, 1), the value a generic the stage before did not write has on the console (the
old project's 621e5b0 and its `vk_pipeline.c`: the ball trail's fragment program multiplies its opacity by such a w;
this page said "zeros" until 2026-12-08, and the variant left the variable undefined). The w is the bits of 1.0f in an
integer-typed input too: the console's attribute memory holds those bits whatever type the next stage reads them as.
The variant adds one `OpConstant` 0 and 1 per component type and an `OpConstantComposite` per vector or array type
(a geometry input is an array of vertices), and gives the private variable that initializer.
`--vk-unwritten-inputs 0` leaves it undefined as before, only to compare pictures. Components of a written generic
that the stage before leaves unwritten are the translator's part: it starts every generic output at (0, 0, 0, 1)
(`sm86-translator.md#attributes`).

A variant that cannot be made (a use of the variable the rewrite does not handle) is logged with the reason and the
shader's own module is used. The rewrite follows the SPIR-V 1.6 specification; for SPIR-V before 1.4 demoted
variables also leave the entry point's interface list.

### The pipeline cache

The driver's `VkPipelineCache`, read at the start from `<vk-cache-dir>/vk-pipelines-<vendor>-<device>-<driver>-<uuid>.bin`
(one file per device and driver; the driver checks its own header too) and written at the end of the run when its
content changed (replacing the file whole). The log names the file and the bytes read and written. A closed window ends the run on a thread of its
own so that this write happens (`vk-backend.md#the-end-of-a-run`).

### Saved during the run

A run that ends without its end (a crash, the process killed, a lost GPU) wrote nothing before 2026-12-08, and the
next start made every pipeline again. With `--vk-cache-autosave 1` (the default) a background thread, `vk-cache-save`
(below normal priority, `plat_thread_background`), saves the cache once pipelines were made and none for 5 s; it looks
twice a second. A save:

- copies the cache's data (`vkGetPipelineCacheData`) holding the lock `g_cache_use` exclusive; every pipeline is made
  holding it shared, so none is being made into the cache while the driver reads it. Vulkan allows both at once, but
  Intel's Windows driver crashed on it (totk-pc-recomp issue 681), so the lock is taken on every driver;
- only tries for the lock (2 ms steps, about 2 s), because a queued exclusive request on an SRW lock holds back new
  shared ones and the replay thread's next pipeline would wait for the save; when pipelines kept being made it puts the
  save off to its next round (logged, counted at the end);
- writes nothing when nothing is new: a cache of the size of the last write (or of the file read at the start) whose
  creations since then were all hits is not even copied. The driver says hit or miss for each creation
  (`VkPipelineCreationFeedback`; one it says nothing about counts as a miss). After a miss at the same size the content
  is copied and its hash compared with the file's (`vk_pipe_cache_must_write`). The size alone is not enough: AMD's
  26.11.2 driver reported one size at every save while each start built the same pipelines again (mkw-recomp #1121);
- writes the file after letting the lock go, with `plat_file_replace` (a write cut short never replaces the last whole
  file).

The end of the run stops the saver first, then saves by the same rule (queuing for the lock): until 2026-12-22 it wrote
the whole file again at every exit. Each save is logged with the
time the copy held pipeline making and the write's time; the end of the run counts the saves and those put off.

Measured (2026-12-08, i9-11900K, RTX 5080, NVIDIA 621.47, 2560x1440 window, the practice route from an empty save,
commit 67bf718 plus this change): the run killed at 90 s (`build/scratch/gpu/close_run.py 90 kill`) had saved 4 times
(at 9, 27, 36 and 47 s: 2.2 to 3.9 MB, the copy holding pipeline making 0.4 to 0.8 ms, written in 2.8 to 4.5 ms, no
save put off) and its 3,907,117-byte file was there after the kill; with `--vk-cache-autosave 0` the same kill left
no file. The route run to its end afterwards made its 286 pipelines in 28.8 ms (longest 2.6 ms) from the first run's
saved cache and in 185.3 ms (longest 15.0 ms) with the second's empty folder; its saver wrote nothing in the first case
(the data never grew past the file read at the start).

### The key list

The driver's cache makes a pipeline made before cheaper, but the replay thread still asks for each one at its first
draw. To make them before their draws, a start needs to know which: the key list,
`<vk-cache-dir>/vk-pipeline-keys-<vendor>-<device>.bin` (`vk_pipe_keys.c`), holds one record per pipeline a run made
for a draw or a dispatch (graphics and, since 2026-12-11, compute).

- A record names its shaders by key (the SHA-256 of `sm86-shaders.md#the-key`, the same in every run), not by the
  run's ids, and holds the rest of the pipeline's key (`VkGfxKey`) with those ids zeroed, then the FNV-1a hash of its
  416 bytes: 424 bytes. The file starts with a 24-byte header: `MTFPKEYS`, the version (2), the record size and the
  record count. Six keys: vertex, fragment, geometry, tess control, tess evaluation and compute. A compute pipeline's
  record has only its compute key and a zero state.
- A version 1 file (before 2026-12-11: five keys, 392 bytes a record, graphics only) is read, each record converted,
  and written again as version 2 at the end of the run (the log says `a version 1 list ... its N records are kept`);
  nothing listed is lost. Any other magic, version or record size is refused as before.
- Records are kept in the order their pipelines were first made, without repeats (a set of record hashes), at most
  32,768 (12.8 MB); past that new ones are not listed (logged once).
- Validated where it enters, when the file is read: the header's magic, version and record size (another one: the
  file is refused and written again from this run's pipelines); the count against the file's size (a cut file keeps
  its whole records); each record's hash; each field's range (a known format, a topology class, a power-of-two sample
  count, 1 to 32 patch points, booleans (the viewport correction's `vp_fix` among them, in what was padding before
  2026-12-10: older files read as 0), no run's shader id, a finite point size). A refused or repeated record is
  dropped and the file written again.
- Written whole and atomically (`plat_file_replace`) when it has something new: by the cache saver after each of its
  rounds (`#saved-during-the-run`; new keys even when the driver's cache already held their pipelines) and at the end
  of the run. The log says how many were listed at the start, written, and new at the end.
- Per vendor and device, not per driver: a driver update keeps the list (its pipelines are made again from it).

`tools/gfx/pipe_keys.py FILE [--list] [--json]` reads it without the runtime (the format's second reader) and counts
pipelines per vertex and fragment shader pair. This PC's list stays in the cache folder, never in git or a release;
what PCs listed reaches git only as the shipped list (`#the-shipped-list`), whose records are the same.

### Post-processing

With `vk-prewarm` enabled a short background job builds the active SMAA preset (edges, weights and
shared blend), GTAO when selected, and the camera program when a temporal effect needs vectors. These
programs use the same device cache and save lock as guest compute pipelines. None enters the list of
guest keys. Only replay allocates scratch images, uploads lookup data or dispatches work. It joins the
worker before the first use, or shutdown joins it before releasing any handles. A live preset change
can add another pair of programs. Without prewarming, first use creates the same programs on demand.

### Motion pipelines

The optional temporal path starts one background compiler before regular pipeline prewarming. The list
provides device-checked vertex translations with the court depth format, including D32S8 where it replaces D24S8.
The first visit also prepares single-sample scene geometry with the HDR target at location 2 in the G-buffer
or at 0 in forward rendering. Blended instances in the latter group generally draw particles, so only earlier
observations schedule those. Local hints cover additional shapes. The real draw still checks depth writes,
the current scene image and the original bindings. It can request a missing candidate or move a queued
candidate to the front. A motion variant shares vertex,
rasterisation, sample and depth state. Its own integer colour output and fragment shader replace the
original targets, blending and fragment identity. The replay thread never calls the driver to build it.

With `vk-prewarm` enabled the renderer remembers up to 4,096 normalised 64-bit key hashes in
`vk-motion-v1-<vendor>-<device>.bin` in the local cache. It reads a bounded file, sorts on load and replaces
the file atomically when adding entries at shutdown. The hash only schedules work on an existing, validated
key. The runtime uses the full canonical in-memory key for equality. A missing, truncated or stale list
can delay a warm-up or cause extra work. It cannot supply a shader or select an incorrect pipeline.
`vk-prewarm 0` skips both the list and speculative requests. The background compiler handles new draws
in both modes.

A cold, unjittered scene stays original while required variants are pending. In a continuous view a newly
seen mesh has no previous pose and receives camera motion until a previous pose becomes available.
Stop replay and ordinary prewarming, then join the motion worker before destroying the device cache,
translations or descriptor layouts. The cache contains no per-draw bindings or guest memory addresses.

### Made ahead

With `--vk-prewarm 1` (the default) the pipelines of the key list read at the start are made before the draws that
need them (`vk_pipe_prewarm.c`), on background threads (`vk-prewarm`, below normal priority) started once the cache
file was read. By default half the logical processors less one, between one and six, work in parallel
(`--vk-prewarm-threads N` sets the number). Each takes the next record of the union described below.

- a compute record is made first (the list is taken compute first: a dispatch has no draw's slack): its translation
  loaded by key, then its pipeline put in the compute table by translation (`vk_pipe.c` `compute_for`), which a dispatch
  of any game shader with that translation finds, waiting for it when it is being made. Before 2026-12-11 compute
  pipelines were not listed and the replay thread made 6 or 7 a run at their first dispatch;
- its shaders are loaded by key (`vk-shaders.md#translations-and-front-end-shaders`): translations, no game shader
  yet. A record whose shader cannot be loaded is skipped;
- what needs the device is checked before the pipeline is made: the targets' formats (with blending where it is on),
  the depth and stencil formats, the sample count against the attachments', the vertex formats and offsets, the
  geometry and tessellation stages, their topology and patch size, depth clamp, point and line polygon modes,
  dual-source blending. A record that fails is skipped (the first eight logged with the reason);
- the pipeline goes into the made table: graphics pipelines by translation, the key with each stage's translation
  number (`VkShader.tid`) for the game shader's id, so the one made ahead is the one the draw finds. The draws' own
  table (by the game's shader ids, the replay thread's) points into it; the made table owns the pipelines.

A skipped record's draw makes its pipeline as before, and so does the draw of one whose making failed ahead. A draw
that needs a pipeline still being made waits for it (counted; logged as a hitch past 17 ms): no draw is skipped and
nothing is drawn otherwise. Layouts are by translation too, under the made table's lock (`g_made_lock`), which is never
held while a pipeline is made.

For the first eight records with an unavailable shader the log names the local or shipped list,
the stage and the first 16 hex digits of the translation key. Check the end-of-run shader and skipped
draw counts separately. An unused key from an earlier run can fail preparation without affecting a draw.
When the original full-screen composite passes the same eligibility check as a draw, prepare the local
scene sampler alongside it. Its replacement fragment shader belongs to the renderer. The log reports
its count separately and it never enters the shipped file. Draw-time retry remains available.

The app waits before boot or replay. The input script, scene clock, frame limits, screenshots and
performance samples start after preparation. The startup log counts completed attempts, including skips
and failures. Completion first checks that all producers finished, then checks motion jobs including
the one in the driver, the post-processing programs and any pack preload. The progress overlay can open
the ordinary window during this wait. The presenter pumps it and reports close to the app, which tears
down the device before entering the game. No extra game present or capture is generated. The process
watchdog timeout still covers preparation. The hang timer starts at the first real game frame.
See [the warm and cold comparisons](../../tested/courts.md#startup-and-first-use).

#### The progress bar

`runtime/app/prepare.c`. At a start the listed and motion pipelines have 85 of the bar and the translations of a small
pack (a developer's folder) 15; a part the run lacks gives its share to the other. Setup, which also makes the program
combinations, goes by the count. The bar glides to its value at the display's pace, never goes back,
and stays below 100 until everything is over. Then the full bar is drawn, and the wait ends once the presenter has
shown it (at most 0.5 s); that picture stays on the window until the game's first one. A wait under 0.35 s opens no
window of its own. Tests: `prepare-percent`, `prepare-glide`.

The end of the run logs the list's size, how many were made ahead and how long that took from the start, how many
failed, were skipped or made by their draw first, and how many draws took one made ahead or waited for one.
`<log>-vk-frames.tsv` gains `prewarm` (pipelines made ahead since the previous line) and `prewarm_wait_ms` (the replay
thread's waits for them); its `pipelines` and `pipeline_ms` are the replay thread's own: made there, and its time on
pipelines with those waits. The driver's own shader cache is not touched.

Measured on 2026-12-08 (i9-11900K, 64 GB, RTX 5080, NVIDIA 621.47, Windows 11, 2560x1440 in a window; this
change on 8b531e1; `tools/gfx/hw_measure.py` routes, `--audio null`, a copy of the save). Per route a record run made
the list and the cache in an empty folder; then 3 runs with `--vk-prewarm 0` and 3 with 1, interleaved, the cache
file deleted before each and the list kept (it grows when a run meets pipelines the earlier ones did not):

| route | replay thread's pipeline time, 0 | the same, 1 | made ahead, 1 | hitch lines, 0 / 1 | frames over 33.4 ms that made pipelines, 0 / 1 |
|---|---|---|---|---|---|
| practice (100 s) | 186.5, 263.0, 381.4 ms (287-288 made) | 7.8, 14.6, 6.7 ms (6 made) | 282 of 282 in 45-94 ms | 3 (one run) / 0 | 4-5 / 1 |
| tournament (150 s) | 372.3, 372.9, 333.9 ms (581-619 made) | 15.9, 19.8, 6.9 ms (27, 29, 7 made) | 611-653 of 611-653 in 168-190 ms | 0 / 0 | 18-23 / 2-3 |
| adventure (380 s) | 924.8, 90.1, 90.3 ms (129-130 made) | 5.3, 6.4, 5.5 ms (6 made) | 124 of 124 in 39-41 ms | 15 (the first run) / 0 | 4-7 / 1 |

With 1 the replay thread makes the compute pipelines, which are not listed (6 on the court and in the adventure, 7 in
the tournament), and
those graphics pipelines the earlier runs had not met; no draw waited for one being made ahead, and the threads were
done before the first frame was shown, so no frame of the opening movie ran beside them. The cache file was there
after each window closed.

### Programs from the game

The shader pack has two sources of information. A compute module determines its pipeline, so
preparation includes every available compute translation, even if no dispatch has yet used it.
Only actual dispatches add compute keys to the PC's list. Graphics shaders also need vertex and
attachment formats and draw state. The [shipped list](#the-shipped-list) and the local list
remain the sources for complete graphics pipelines.

`tools/shaders/programs.py` reads BNSH stage combinations and FSHA input types and pass roles.
It writes `programs.bin` beside the player's shader pack. The 48-byte header contains `MTFPROG`
and a zero byte, version 1, the record count and a SHA-256 digest of the records. Each 164-byte
record has five 32-byte translation keys in NVN stage order, a 16-bit integer-input mask and 16 bits
of role flags. Loading checks the size, count (at most 131,072), digest, strict key order, known roles,
vertex stage and paired tessellation stages. Without a valid index the renderer uses full pipelines
and leaves passes that require a role match alone.

On devices with fast linking through `VK_EXT_graphics_pipeline_library`, Setup can build the
pre-rasterization and fragment shader parts for these programs. They share the complete pipeline's
module variants and layout. The table deduplicates by part, layout, rewritten module handles and
pre-raster patch size. Workers preparing the same part wait for its owner. Preparation requires
shader preload and respects the pack and available memory limits. Logs count program attempts,
skips and failures separately from successful unique library handles.

A start makes none of these parts and restores none. A draw outside the lists restores its own two from the driver's
cache Setup filled (`vk_lib_restore`, `draw_parts`), on devices that offer `pipelineCreationCacheControl`:
`VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT` keeps a part the cache lacks from being compiled there; the
draw then makes its complete pipeline, and that part is not asked for again. Only an installed copy's Setup fills the
cache, so in a developer's folder every such draw takes the complete path.

Until 2026-12-22 each start restored every part. Measured that day on an installed copy (i9-11900K, 64 GB, RTX 5080,
NVIDIA 621.47, 2560x1440 display, window 2405x1353, the practice route for 45 s, one run each, the cache put back to
Setup's before each run):

| | every part at the start | a draw's own two |
|---|---|---|
| startup wait | 6.4 s | 0.69 s |
| private working set at the end | 5,980 MiB | 3,281 MiB |
| the same with every draw new (`--vk-prewarm-shipped 0`): draws linked | 257 of 283 | 257 of 283 |
| their pipelines' time on the replay thread, all / the longest | 11.2 / 1.4 ms | 172 / 3.8 ms |
| the court's first frame, with 247 of them in it | 59 ms | 213 ms |

The last row is the price: a scene none of the lists knows pays about 0.6 ms a pipeline, once (this PC's list has them
from then on). With the shipped list no draw of the route was new.

A new draw can link matching parts to its own vertex input and fragment output. This path requires
single-sample fill, mask 1, point size 1, the -1 to 1 depth range, no depth clamp, alpha-to-coverage,
viewport correction or replacement shader. Every dynamic state must have a known owner. A missing
part, an incompatible state or a failed link takes the complete pipeline path.
An unseen draw can therefore still cost time at first use.

### The shipped list

The 2026-12-17 tournament run added one compute record for the audience after its translation was fixed.
On Windows 11, i9-11900K, RTX 5080 driver 621.47, working tree based on `05e3664`, its first build on the replay
thread took 34.4 ms with validation enabled. The merged list has 2,135 records including 19 compute records.

This PC's key list knows only what this PC drew: a first start has none, and a court, character or mode not played
yet on the PC makes its pipelines on the replay thread at their first draws (150 to 196 pipelines in a piloted Free
Play match on 2026-12-11; `#known-problems`). The shipped list holds what PCs listed, so every installation makes those
pipelines ahead from its first start. The repository keeps it at `assets/pipeline-states/pipeline-states.txt`, the
owner's decision of 2026-12-11 (`docs/decisions/0015-shipped-pipeline-states.md`, the exception in `AGENTS.md`): it
holds shader keys (SHA-256 hashes), formats and state bits, never shader code or the game's data. The idea of a list of
pipeline states kept in the repository and merged from runs comes from Longshot
(`docs/research/pipeline-states-longshot.md`); the format and the code are ours.

The file is text, one pipeline a line, so that git diffs and merges it line by line and a change of the runtime's
structures does not change its lines:

- `#` lines and empty lines are comments; the first other line is the header `mtf-pipeline-states 1`.
- A compute pipeline is `cs=<key>`. A graphics pipeline is its shader keys (`vs fs gs tcs tes`) and the fields of
  its state (`VkGfxKey`, the run's shader ids left out) that differ from their defaults, as `name=value` in one fixed
  order: `va0`..`va15` (the NVN vertex attribute words, hex), `inst` (streams read per instance), `smask` (sample mask,
  default `1`), `ct0`..`ct7` (each target's `VkFormat`, decimal), `depth`, `stencil`, `blend` (blending on, per target),
  `cmask` (default `ffffffff`), `bl0`..`bl7` (six NVN blend bytes a target), `cint`, `topo` (default `3`), `samples`
  (`1`), `poly` (`2`), `patch` (`3`), `clamp`, `a2c`, `depthm1` (`1`), `logic` (`3`), `vpfix`, `psize` (a float's bits,
  `3f800000`). Keys are 64 lower-case hex digits; a number has no leading zero.
- Lines are sorted and each is there once. A line with an unknown, repeated or malformed field, or a state the key
  list's checks refuse (`#the-key-list`), is refused alone and logged; the other lines are kept. A wrong header gives
  no records. The table of fields is `FIELDS` in `vk_pipe_states.c` and in `tools/gfx/pipe_states.py`; the Python test
  compares the two.

What in a record depends on the PC that listed it, and what the list does about it:

- Depth and stencil formats: a device without `D24_UNORM_S8_UINT` or `X8_D24_UNORM_PACK32` gives those images
  `D32_SFLOAT_S8_UINT` or `D32_SFLOAT` (`vk_format.c` `vk_format_device`, `vk-caps.md`), and its pipelines say so. The
  list holds the format table's formats; each device maps them when it reads the list. A list made on a device without
  D24 would hold the substitutes, which a device with D24 makes for nothing: lists are merged from NVIDIA GPUs (D24 on
  every one; the log's line `vk caps: d24s8: yes`).
- `vpfix` (a viewport past the device's limits, `vk-caps.md#viewport-limits`): kept as listed. A device with larger
  limits makes those few pipelines without using them (14 of the 2,134 shipped); one with smaller limits makes its
  own at the draw and lists them in its own list.
- A patch size belongs to patch lists alone. The draw path sets it to the default three for every other topology.
  Old local records are checked with their original hash first, normalised, sealed again and deduplicated.
  The text list is normalised both when merged by the tool and when loaded by older installations with new binaries.
  The actual number of control points for grass and other tessellated surfaces is preserved.
- The FXAA switch's sampler pipelines are never listed (`#game-anti-aliasing`); everything else is the game's own
  state: the same game and version draw the same states on every PC. Settings that change the game's targets (console
  mode, scene scale) give other states, which the tour lists from runs with each setting (`#how-to-test-it`).

At the start, after this PC's key list is read (`vk_pipe_prewarm.c` `take_union`), the shipped list is read
(`vk_pipe_states.c`; about 2 ms for 2,600 lines) and the pipelines made ahead are the union of the two, each once:
compute first (this PC's, then the shipped list's), then graphics (this PC's in the order they were first made, then
the shipped list's in its sorted order), with the rules of `#made-ahead` (threads, device checks, a record whose shader
cannot be loaded skipped and counted). The log says how many of each list there are and how many of the shipped list's
own were made ahead or skipped. This PC's key list does not take a pipeline the shipped list holds
(`vk_keys_hold_back`): it keeps what the shipped list lacks, as Longshot's runs do.

`--vk-pipeline-states FILE` names the list (default `@assets/pipeline-states/pipeline-states.txt`, in the source
tree); when that default is not there, as in an installation, `pipeline-states.txt` beside the program is read
(`tools/build/build.py` copies it beside each executable). `--vk-prewarm-shipped 0` reads only this PC's list, as
before 2026-12-11.

`tools/gfx/pipe_states.py merge RUN/cache/vk-pipeline-keys-*.bin ...` adds lists (this PC's `.bin`, version 1 or 2,
or text lists) to the shipped one: the union, sorted, each once, each record checked as the runtime checks it, without
the records whose shader keys the static extraction's translations do not have at their stage (read from
`build/sm86/out/shaders-static/shaders.pack`'s index; `--shaders DIR` names others). `check` reads the file as the
runtime does and says whether it is sorted, unique and written as the tool writes it.

What the list of 2026-12-11 holds (2,134 pipelines, 18 compute, 1,476 shader keys, 518,172 bytes): the union of 18
runs on the machine of `build.md` (an RTX 5080), each from an empty key list with the owner's settings, driven through
the menus by a pad script (`docs/dev/game/routes/`, and Free Play routes like `run_court.py`'s) with a screenshot at
each step checked:

| Runs | What they played | Pipelines (new to the union) |
|---|---|---|
| Free Play, singles, Luigi against a random CPU, 150 s | Stadium grass, hard, clay; Academy grass, hard, clay, wood, carpet; Galaxy court (twice, the second with Mario) | 473 to 886 a run (1,748 together) |
| Free Play, Daisy against Donkey Kong | Stadium clay | 593 (114) |
| Free Play, doubles: Peach and Toad against two CPUs | Academy hard | 737 (117) |
| Free Play with `console-mode handheld`, with `game-scene-scale 1`, with `output-lines 2160` | Academy clay | 566 (3), 631 (37), 626 (0) |
| The practice court of a new save (the tutorial's first screens) | | 287 (0) |
| Tournament, the first match (Mushroom Cup) | Stadium grass | 593 (55) |
| Adventure: a new game's opening movie and its captions | | 129 (60) |

Not covered: Academy concrete (third row, middle column of the court list, reserved for the comparison), the courts
still locked on this save (rows 4 and 5, and two of row 6), special matches, the other modes of the
main menu, Adventure past its opening, two players on one PC, online, and 14 of the 18 characters as the player's.
Their pipelines are made at their first draws, as before, and go to the PC's own list; a later merge adds them.

### First visit with the shipped list

On 2026-12-11, revision `0a208e5`, the Windows 11 PC with an i9-11900K and an RTX 5080 (NVIDIA 621.47) ran the
150-second scripted Free Play route at 2560×1440. Each run started with an empty per-PC key list. Each combination
below ran twice, switching `--vk-prewarm-shipped` off and then on in each repetition. “Empty” means the runtime
started without its saved Vulkan pipeline cache file. NVIDIA's own disk cache stayed in place.

| Academy court | Runtime cache file | Pipelines made on the replay thread, off → on | Total replay pipeline time, off → on (ms) |
|---|---|---:|---:|
| Clay (in the tour) | Kept | 626–630 → 3–11 | 54.7–82.8 → 0.1–0.9 |
| Clay | Empty | 651–652 → 0–11 | 470.2–572.9 → 0.0–0.1 |
| Concrete (outside the tour) | Kept | 613–617 → 0–64 | 59.7–69.4 → 0.0–33.9 |
| Concrete | Empty | 611–641 → 3–4 | 456.7–480.6 → 0.1–8.0 |

Each range covers the two runs from boot through play, summing `pipelines` and `pipeline_ms` in the Vulkan frame
table. With an empty runtime cache the first present moved from 0.39–0.40 s to 0.54–0.76 s. From 92 to 145 s on
the game's display clock, the replay thread made 76–100 pipelines with the list off and 0–4 with it on. In that
window the 99th percentile of consecutive host presentation intervals (`shown_ms`) on concrete was 17.07–18.18 ms
with the list off and 17.06–17.56 ms with it on. Clay ranged from 20.23–26.19 ms off and 18.51–22.06 ms on.
The route uses a random CPU opponent. The pipeline counts show a consistent reduction in replay work across both
courts. The presentation intervals overlap, and a first install with a cold vendor cache remains unmeasured.

On 2026-12-17, the same PC ran Free Play on Academy clay for 126 s at native 2560×1440, SMAA High,
with the working tree based on `05e3664`, `--mutex-spin 50 --mutex-spin-handoff 1` and six prewarm
threads. Each run used an isolated folder. The empty folder retained access to the shipped pipeline
list and shader packs, and NVIDIA's driver cache was left alone.

| App cache | Listed | Made ahead | Wall time (ms) | Sum of worker creation times (ms) | Used ahead | Draw waits | Replay pipeline time, frame 1 (ms) |
|---|---:|---:|---:|---:|---:|---:|---:|
| 47,610,491 bytes and 3,594 keys | 4,071 | 4,069 | 179 | 240.6 | 632 | 0 | 0.06 |
| Empty | 2,134 | 2,134 | 551 | 2,687.7 | 632 | 0 | 0.34 |

The local list overlapped 1,657 shipped records. The two local records skipped had the synthetic
vertex and fragment keys from `test_vk.c` (repeated `a1` paired with `b2` or `c3`). Neither run
added any game pipeline keys. Each created one pipeline on frame 1 and none on later frames.
All 732 and 734 shaders used respectively found translations. No draws or dispatches were skipped.
The static pack held 35,044 translations in 654.5 MiB. Only its 1.9 MiB index was needed up front.
These runs give no evidence that loading the entire pack would help this route. Other modes may
still discover new keys. See [Longshot's approach](../../research/pool-mirrors-old-and-totk.md#pipeline-preparation).

For the 30 seconds following the 11.5 s entrance window, the empty-folder run showed 59.98 FPS.
Its 1,799 frame rows had GPU times of 6.53 ms at the median, 8.16 ms at the 99th percentile and
9.23 ms at maximum. The populated-folder run showed 57.89 FPS with 1,737 rows and corresponding
GPU times of 6.13, 7.79 and 8.27 ms. A 524 ms delay between frame completion and the return from
presentation in that run warrants separate investigation. Neither window had any pipeline wait or
creation time. These two runs do not establish a frame rate advantage for either cache state.

## What the console does

NVN has no pipelines: the GPU's state is set by methods and shaders are bound per stage; nothing is compiled at draw
time (the game's shaders are already machine code).

## What we do the same and where we differ

- A first-time pipeline costs CPU on the replay thread. Measured (2026-12-07, RTX 5080, NVIDIA 621.47, route to the
  main menu, i9-11900K):

| Run | Cache | Pipelines | Time in all | Longest | Where |
|---|---|---|---|---|---|
| M4 | 12.5 MB read | 324 | 32.4 ms | 1.1 ms | spread, no frame over 20 ms from pipelines |
| M6 | empty | 324 | 229.9 ms | 11.4 ms | 17 at frame 1 (30 ms), 246 inside the court's load (140 ms), 12 + 12 + 8 later (about 11 ms each, no frame over 20 ms) |

  M6 emptied our cache only; NVIDIA's own shader cache on disk was warm, so a first run on a new PC costs more (not
  measured).
- Shaders: 378 loaded, 0 translated at run time, 0 missing on the route (`vk-shaders.md`).
- Compiling every one of the game's 35,045 shaders' pipelines ahead (as the old project's prewarm did) is not done:
  pipelines depend on draw state only known at run time.

## Options

`--vk-cache-dir DIR` (default `build/cache`); `--vk-cache-autosave 0|1` (default 1: the cache saved during the run;
0: written at the end of the run only, as before 2026-12-08); `--vk-prewarm 0|1` (default 1: the key list read and
written, its pipelines made ahead of their draws; 0: neither, each pipeline made at its first draw, as before 2026-12-08); `--vk-prewarm-threads N` (default 0: half the logical processors less one, 1 to 6);
`--vk-prewarm-shipped 0|1` (default 1: the shipped list's pipelines made ahead too; 0: this PC's list only, as before
2026-12-11); `--vk-pipeline-states FILE` (default `@assets/pipeline-states/pipeline-states.txt`, else
`pipeline-states.txt` beside the program; `#the-shipped-list`); `--vk-skip KEYS` for debugging;
`--vk-unwritten-inputs 0|1` (default 1: a demoted input starts at (0, 0, 0, 1); 0 leaves it undefined, the behaviour
before 2026-12-08).

`--vk-program-libraries 0|1` (default 1) enables the optional library path with `--vk-shader-preload 1`.
`--prepare-graphics` runs the [installer's graphics step](setup-steps.md#graphics-preparation)
without starting a game.

## How to test it

Run `gfx-vk-shader-by-key` with validation. On a fast-link device it checks the complete pipeline
fallback and a successful link. With cache control it also forces a library cache miss. Check the
program, library and pipeline counts separately in the startup and exit logs.

`gfx-vk-spirv` (no GPU, `runtime/tests/test_vk_parts.c`): the variant of a fragment and a geometry module compiled
from GLSL, its demoted input a private variable with the (0, 0, 0, 1) initializer (the array one for each vertex),
none with the option off, none on a demoted output; the position variant of a vertex and a geometry module (one
pushed block, listed in the interface, the moved position stored before each return or emitted vertex, also after
the interface's changes) and the refusal of a geometry module that writes a viewport index. `gfx-vk-viewport-fix`
(`test_vk.c`, a GPU): a vp_fix pipeline drawing through a viewport past the limits (`vk-caps.md#viewport-limits`).
`gfx-vk-replay` makes graphics pipelines (indexed 8-bit, quads,
textured) under the validation layer. `gfx-vk-cache-autosave` (`runtime/tests/test_vk.c`): with the saver's quiet
time made 100 ms, the cache file is written once while the back end still runs and not again with nothing new;
`gfx-vk-window-closed`: the file written when the window closes and taken by the driver at the next start; `rwlock`
(`runtime/tests/test_base.c`): the shared/exclusive lock. `gfx-vk-pipe-keys` (no GPU, `test_vk_parts.c`): records
name their shaders by key and keep no run's ids; a compute record holds its one key and a zero state and is refused with
a graphics stage or a state; a list of both kinds reads back whole; a version 1 list reads whole, converted, and asks to
be written again, with a changed byte refusing that record only; a file of them reads back whole; a cut file, bytes past its count, a
changed byte, a repeated record and each field out of range keep the valid records and ask for the file again;
another magic, version or record size keeps none. `tests/test_gfx_tools.py` checks `tools/gfx/pipe_keys.py` on files
written by Python, and the self-tests' own key files read with it agree. `gfx-vk-pipe-states` (no GPU,
`test_vk_parts.c`): the shipped list's text read into records with each field where `VkGfxKey` has it and the
defaults of the fields a line leaves out, every line written back as it was, the record hashes those of
`tests/test_pipe_states.py` (the same fixture), the depth formats a device without D24 uses, a repeated line kept once,
CRLF line ends, and each bad line (an unknown, repeated or malformed field, a leading zero, a state the key list's
checks refuse, a compute line with a state) refused alone, the header wrong or missing giving none.
`tests/test_pipe_states.py`: the same fixture through `tools/gfx/pipe_states.py`, its field table against the C one,
the merge of key lists written by Python (union, sorted, each once, a record with a changed byte refused, a record
whose key a made-up `shaders.pack` lacks at its stage dropped, a version 1 list), `check` finding order, repeats and
fields out of order, and the committed list reading whole. `gfx-vk-prewarm` (`test_vk.c`): a second
back end over the first one's folder, its cache deleted, its key list without one of the first run's records, makes on
its threads before any draw the union of its key list and a shipped list (that record, one its key list also holds,
and one more whose shader has no files), skipping one record whose shader has no files in each list and one with 64
samples, each counted, and the replay's draws take them with none made on the replay thread and none waited for,
drawing `gfx-vk-replay`'s picture; the key list written at the end does not take the record only the shipped list
holds; also under `--vk-validation 1` (0 messages). The self-tests read a shipped list only in their own folder
(`selftest-states`, `selftest.c`). The
live route under `--vk-validation 1` checks every pipeline the game makes (run L91: 0 messages); a cold run with a new
`--vk-cache-dir` measures creation.

## Known problems

- A pipeline no earlier run made (in neither the key list nor the shipped list) is made on the replay thread at its
  first draw; a scene that makes many at once waits (the court's 246 on a first run, inside its load screen).
- The shipped list is as complete as the runs merged into it (`#the-shipped-list`); a court or mode no run reached is
  not in it.
- A draw that waits for a pipeline being made ahead waits for a below-normal-priority thread; totk-pc-recomp raises
  that thread's priority (`docs/research/pipelines-ahead.md#made-ahead`). Not done: no draw waited in the measured runs (`#made-ahead`).
- A listed record that is skipped (its shader cannot be loaded, the device lacks something) stays in the list and
  is checked again at each start.
- [Program libraries](#programs-from-the-game) cover only compatible state. The driver can discard
  cached work independently of the files retained on disk.

## Game anti-aliasing

When submitted, the full-screen scene composite in 1.1.1 reads one scene texture at fragment binding 1 and writes a single colour
target before the HUD. Its fragment input at location 0 uses screen-linear interpolation. The original FXAA shader
runs by default. With the Graphics switch off, the same draw samples mip zero at the same coordinates, with the
game's sampler, attachment format and scaling. The host identifies the pass by its triangle pipeline, attachments,
fragment interface and guest shader identity. The direct vertex stage must also provide location zero.
A composite tag alone cannot guarantee compatible UVs. The synthetic view fixture deliberately has no
such output, so its own sampler runs even with Method set to Off.

The scene sampler has its own in-memory pipeline key. Existing disk keys keep their original meaning. Switching
back reuses the original pipeline. A driver failure building the scene sampler falls back to the game's shader.

The switch permits the game's FXAA draw. It cannot filter a frame whose commands write the post
pass straight to the output. Check for `scene composite` in that frame's Vulkan trace. Both paths
were seen in the [court comparison](../../research/runtime-review.md#spatial-filters-and-the-shirt-hem).

## Code files

| File | Contents |
|---|---|
| `runtime/gfx/vk/vk_fxaa.c` | identification of the game composite and the host fragment which samples its scene |
| `runtime/gfx/vk/vk_pipe.c` | keys, layouts, graphics and compute pipelines (compute by translation, made ahead or at the first dispatch), the cache file and its saver |
| `runtime/gfx/vk/vk_pipe_keys.c` | the key list: records, the file, its checks |
| `runtime/gfx/vk/vk_pipe_lib.c` | shared graphics library subsets, state checks and draw-time linking |
| `runtime/gfx/vk/vk_program_index.c` | program index validation and lookup of pass roles |
| `tools/shaders/programs.py` | extraction of stage combinations, integer inputs and pass roles |
| `runtime/gfx/vk/vk_pipe_prewarm.c` | the listed pipelines made ahead: the union of the two lists, the threads, the device checks, the counts |
| `runtime/gfx/vk/vk_pipe_states.c` | the shipped list: its text read and written, its depth formats for this device, where it is found |
| `tools/gfx/pipe_keys.py` | the key list read without the runtime |
| `tools/gfx/pipe_states.py` | the shipped list: key lists merged into it, its check |
| `runtime/gfx/vk/vk_spirv.c` | module variants |
| `runtime/gfx/vk/vk_motion.c/.h` | Key normalisation, motion hints and the asynchronous variant compiler |
| `runtime/gfx/vk/vk_spirv_position.c` | the position variant: a pushed viewport correction in the last stage before the rasteriser |
| `runtime/gfx/vk/vk_shader.c` | modules and their variants per translation |
