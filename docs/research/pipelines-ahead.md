# Pipelines ahead of their draws: what was read in mkw-recomp and totk-pc-recomp

(plano-8, batch A.) How two recompilations keep pipeline creation off the frames, and what this project took. Both
are MIT; code may be ported with a `THIRD_PARTY_NOTICES.md` row. Longshot (GPL-3) was not opened: only the ideas
already written in `notes/plano-8-gpu-e-shaders.md` were used from it.

| Project | Commit | Licence | Files read |
|---|---|---|---|
| mkw-recomp | 67e85335 | MIT (Copyright (c) 2026 Adrià) | `runtime/gfx/vk/pipe/vk_pipeline.c` (the cache file, its header check, the size compare before a write), `runtime/gfx/vk/pipe/vk_pipe_keys.c` (the key list and the prewarm), `runtime/gfx/vk/exec/vk_exec_bind.c` (`MKW_BIND_SKIP`) |
| totk-pc-recomp | 1657c6b | MIT (Copyright (c) 2026 Valiantsin Dzerakh) | `runtime/vk_pipeline.c` (`cache_use`, `cache_save`, `autosave_once`, `autosave_main`, `key_hash`, the key file), `docs/performance.md` (the check-mode rule for skipped work) |

## The cache saved during the run

- totk-pc-recomp `runtime/vk_pipeline.c` `cache_save`: only the copy of the cache's data holds `cache_use` (exclusive);
  pipeline builds hold it shared. The reason given there: Intel's Windows driver crashed when a pipeline was built into
  the cache while `vkGetPipelineCacheData` read it (its issue 681), although Vulkan allows it. The autosave never
  queues for the lock: a queued exclusive request on an SRW lock holds back new shared ones, so the drawing thread's
  next build would wait; it tries in 2 ms steps for about 2 s, then saves on its next round. Holding the lock through
  the file write cost a freeze at every autosave there (about 60 ms).
- totk-pc-recomp `autosave_once`: a quiet window (3 s without a new pipeline, 30 s since the last save) on a thread of
  its own at `PLAT_PRIO_BELOW_NORMAL`; the save and the key appends had run on the present thread before, which then
  waited.
- mkw-recomp `pipe/vk_pipeline.c`: the size of the data last written is kept, and an unchanged size writes nothing.

Taken (`runtime/gfx/vk/vk_pipe.c`, written anew in this project's shape): the shared/exclusive lock on every driver,
the copy alone under it, the 2 ms x 1000 try and the put-off, the size compare, a below-normal thread. Different: the
quiet window is 5 s with no minimum spacing (the plan's number; a save costs 0.4 to 0.8 ms of held pipeline making
and 3 to 5 ms of writing on a 4 MB cache here, measured: `vk-pipelines.md#saved-during-the-run`); the file is replaced
atomically (`plat_file_replace`) as before; the platform gained `PlatRwLock` and `plat_thread_background` for it.

## Shaders loaded by key

- mkw-recomp `pipe/vk_pipe_keys.c` loads each listed record's shaders from their prepared files before the guest
  runs (`gfx_shader_prewarm`), by the program key the record holds, and drops a record whose shader is missing.

Taken (`runtime/gfx/vk/vk_shader.c`, written anew): a translation loaded by key and stage alone, on any thread. Ours
splits the translation (one per key and stage) from the game's shaders, which take it when they are made, so a
shader made after its translation was loaded ahead does not read its files again; mkw-recomp keeps one table. The
module variants of a translation got a lock of their own (pipelines are made on more than one thread now).

## The key list

- mkw-recomp `pipe/vk_pipe_keys.c`: a `KeyRec` per graphics pipeline built for a draw: the `VkPipeState` with its
  shader pointers zeroed and the shaders named by their 32-byte program keys; a header (magic, version, record size);
  an open-addressed set of record hashes to drop repeats; records collected by the thread that built the pipeline and
  appended by the present thread's autosave or at exit; a file of another format rewritten, a torn append's whole
  records kept and the file rewritten.
- totk-pc-recomp `runtime/vk_pipeline.c` (`keys_note`, `keys_flush`): the same design (mkw-recomp's is its port),
  `pipeline-keys.bin` beside the cache, appended with a sync after each append.

Taken (`runtime/gfx/vk/vk_pipe_keys.c`, written anew): the record (shader keys, the state with per-run ids zeroed),
the header, the hash set, the cut-file rule, writing from the saver and at the end. Different: each record carries
its own hash, checked when read, and each field's range is checked there too (a record that would make an invalid
pipeline is dropped, not passed to the driver); the list is bounded (32,768 records); the file is written whole and
atomically (`plat_file_replace`) instead of appended (a list of a few hundred records is under 200 KB); one file per
vendor and device; `--vk-prewarm 0` keeps no list.

## Made ahead

- mkw-recomp `pipe/vk_pipe_keys.c` (`vk_pipeline_prewarm`, `pipe_worker`, `workers_start`, `promote`): at boot, before
  the guest runs, each record's shaders are loaded and its pipeline entered as being built under the key a draw
  would compute, queued to a low queue that workers take only when draws' misses are not waiting, at below-normal
  priority; a draw that finds its pipeline queued moves it to the draws' queue, one that finds it running raises
  that worker to normal priority. Workers: a quarter of the logical processors, 2 to 4, one when the PC has under
  14 GiB of RAM (RADV held gigabytes while compiling one of that game's large pipelines).
- totk-pc-recomp `runtime/vk_pipeline.c`: the same two queues (mkw-recomp's is its port), up to 4 workers; draws skip a
  pipeline still being built (asynchronous pipelines).

Taken (`runtime/gfx/vk/vk_pipe_prewarm.c` and the made table in `vk_pipe.c`, written anew): the list's pipelines made
at the start on below-normal background threads, each entered as being made under the key a draw computes, so the
draw finds it. Different: a draw never skips one being made, it waits (the owner's rule: nothing drawn otherwise),
and the wait is counted and logged; the key a draw computes uses translation numbers, since our game shaders do not
exist yet when the prewarm runs; the device's limits and formats are checked before a record is made; the threads
are `clamp(logical processors / 2 - 1, 1, 6)` (the plan's number), with no RAM rule (not measured on AMD); a waiting
draw does not raise the thread it waits for, and a record not yet taken is made by its draw (no queue to move).

## The end of the run when the window closes

Neither project has this problem in this form: totk-pc-recomp's game never shuts the device down and relies on the
autosave; mkw-recomp saves from its exit path. Here the close was seen on the present thread, which ran the process
exit and so ended the run on one of the back end's own threads (`vk-backend.md#the-end-of-a-run`); the fix is ours.

## A draw's state sent when changed: measured, removed

- mkw-recomp `pipe/vk_pipeline.c` `vk_pipeline_set_dynamic(cb, s, last)`: each `vkCmdSet*` recorded only when its value
  differs from the state the command buffer's dynamic state was last set from, kept across pipeline binds because
  every graphics pipeline lists the same dynamic states; a task/mesh pipeline lists fewer, so a change of kind sets them
  all. Its measurement: a race frame on the Steam Deck (2,659 draws) made 19,643 of these calls, 1,385 of which changed
  a value.
- totk-pc-recomp `runtime/vk_pipeline.c` `vk_pipeline_set_dynamic_delta`: the same, with the values the command buffer
  holds per replay thread (a new command buffer, or one whose state something else set, sends everything), the vertex
  bindings included; its `docs/performance.md` asks every "this did not change, skip it" to come with a check mode that
  runs both paths and compares them.

Tried on 2026-12-08 as commit 86863e6 (`--vk-dyn-diff`, reverted on 2026-12-10): the calls made only when the
command buffer does not hold the value, the record emptied at each recording, the pipeline bind and the vertex buffers
included, and a check mode that compared both paths field by field (it found no stale value over the practice,
tournament and adventure routes, and caught a comparison broken on purpose). It left out 87.2 % of the state calls on
the practice court and 90.8-91.0 % on the tournament. The replay thread's CPU time a draw on the practice court,
off-screen, six interleaved pairs on 2026-12-10 (i9-11900K, RTX 5080, NVIDIA 621.47, Windows 11, the tree of
86863e6): off 4.93, 4.93, 5.03, 4.69, 4.85, 4.94 µs; on 4.52, 4.47, 4.38, 4.48, 4.43, 4.72 µs (means 4.90 and 4.50,
lower in every pair); the replay's record time a frame, median, 6.99-7.54 ms off and 6.17-6.79 ms on. The rule set
before these runs (lower in every pair, a pooled gain of 2.5 % or more, no run of one side inside the other's range)
failed on its third part by one run (4.72 on against 4.69 off), and the mean frame time was 17.2-17.7 ms on both sides:
on this PC the game stays at its 60 frames a second either way. Removed, as driver banks built when read below. Worth
measuring again where the replay thread limits the frame rate (a Steam Deck or another slower CPU): there a lower CPU
time a draw could show in the frame time.

## Driver banks built when read: measured, removed

- totk-pc-recomp `runtime/vk_exec_draw.c` `c0_info`: bank 0 is filled only for a binding that reads it, per stage; its
  inputs (the stage's storage slots and the base instance, or the compute dispatch's) are compared with that stage's
  previous bank's, and when they are equal the previous bank's range is bound again: neither the fill nor the copy
  is made. `BiMask` and `BiTest` keep, per pipeline, which slots each binding reads, so a draw rebuilds only the
  bindings whose inputs changed.

Tried on 2026-12-08 and 12-09 as a change that was never merged (`--vk-banks-lazy`): bank 0 built only for the stages
whose bindings read it, once a draw. The replay thread's CPU time a draw on the practice court, off-screen, six
interleaved runs a side (i9-11900K, RTX 5080, NVIDIA 621.47, Windows 11, the tree of 86863e6 with the change): off
4.54, 4.71, 4.50, 4.45, 4.62, 4.71 µs; on 4.47, 4.45, 4.42, 4.42, 4.29, 4.40 µs (means 4.59 and 4.41, lower in every
pair). The rule set before the last three pairs asked for that, a pooled gain of 2.5 % or more, and no run of one
side inside the other's range; the sides overlapped (4.45 off, 4.47 on), and the gain (0.18 µs a draw, about 0.2 ms of
a frame at some 1,100 draws a frame) is smaller than the off side's own spread (0.26 µs). The mean frame time was
17.3 ms on both sides. The tournament route cannot decide it (6.2 to 7.4 million draws a run). Removed: what changes
nothing a player can measure in this game does not stay behind an option.

## A program's shaders kept between draws: measured, removed

- totk-pc-recomp `runtime/vk_pipeline.c` `key_hash`: the pipeline key hashed 8 bytes at a time; its comment says the
  hash byte by byte cost more than the lookup it served.
- Plano-8 (A3.4) asked for the bound program's shaders to be looked up once per program bind instead of under two
  locks at every draw.

Tried on 2026-12-08 as a patch that was never committed (`--vk-key-memo`): the replay kept the bound program's stage
mask, shader keys and vertex shader from its last lookup while a count of the program table's changes stayed the same,
and hashed the key 8 bytes at a time. On the practice court the lookup was skipped at 3.34 of 6.29 million draws
(53 %); under `--vk-validation 1` 0 messages. The replay thread's CPU time a draw, off and on, 3 interleaved runs a
side, off-screen (i9-11900K, RTX 5080, NVIDIA 621.47, Windows 11): practice 4.40, 4.34, 4.38 against 4.34, 4.16, 4.63 µs
(means 4.37 and 4.38); tournament 8.10, 4.91, 6.23 against 4.66, 4.97 µs, inside that route's own spread. No gain
beyond the runs' spread, so it was removed (the owner's rule: what changes nothing measurable in this game does not
stay behind an option); the lookups stay as they were.

## Descriptor sets reused: measured, not done

- mkw-recomp `exec/vk_exec_bind.c` `dc_bind`: a cache of descriptor sets keyed by their descriptors, with the uniform
  buffers' offsets moved out of the descriptors into dynamic offsets so that sets differing only there are equal; the
  bind is not recorded when the same set with the same offsets is bound already.
- totk-pc-recomp `runtime/vk_exec_draw.c`: per pipeline, which bindings each slot feeds (`BiMask`, `BiTest`), so a
  draw builds again only the bindings whose inputs changed, and the fragment stage's set kept apart (`TOTK_FRAGSKIP`).

Plano-8's rule for this one: first count how many graphics draws have the same inputs as the draw before them, and do
it only at 15 % or more. A build of the tree of 2f86fb2 with the state change of the next commit and a counter (not
committed) compared each graphics draw's descriptor writes with the previous graphics draw's in the same job: the same
set layout, the same bindings, the back end's own banks by their bytes (so a bank equal to the one before counts as
equal wherever the arena put it), the game's buffers by buffer, offset and range, textures and images by view and
sampler. Measured on 2026-12-08 (i9-11900K, RTX 5080, NVIDIA 621.47, Windows 11, 2560x1440 in a window; the counts as
logged at the last multiple of 20,000 draws of each run):

| route | graphics draws | same set layout as the draw before | same inputs too |
|---|---|---|---|
| practice (100 s) | 440,000 | 249,742 | 12,845 (2.9 %) |
| tournament (150 s) | 540,000 | 360,645 | 73,720 (13.7 %) |
| adventure (380 s) | 1,880,000 | 909,587 | 170,474 (9.1 %) |

Under 15 % on every route, so the set is not reused: at most one draw in seven would skip its descriptor writes and
bind, and every draw would pay the comparison. Not measured: a cache over all earlier draws (mkw-recomp's), which can
find equal sets the draw before does not have, at the cost of hashing every draw's descriptors.
