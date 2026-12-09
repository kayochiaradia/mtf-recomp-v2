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

## A draw's state sent when changed

- mkw-recomp `pipe/vk_pipeline.c` `vk_pipeline_set_dynamic(cb, s, last)`: each `vkCmdSet*` recorded only when its value
  differs from the state the command buffer's dynamic state was last set from, kept across pipeline binds because
  every graphics pipeline lists the same dynamic states; a task/mesh pipeline lists fewer, so a change of kind sets them
  all. Its measurement: a race frame on the Steam Deck (2,659 draws) made 19,643 of these calls, 1,385 of which changed
  a value.
- totk-pc-recomp `runtime/vk_pipeline.c` `vk_pipeline_set_dynamic_delta`: the same, with the values the command buffer
  holds per replay thread (a new command buffer, or one whose state something else set, sends everything), the vertex
  bindings included; its `docs/performance.md` asks every "this did not change, skip it" to come with a check mode that
  runs both paths and compares them.

Taken (`runtime/gfx/vk/vk_exec.c`, written anew): the calls made only when the command buffer does not hold the value,
the record emptied at each recording, the pipeline bind and the vertex buffers included, and a check mode. Different:
the draw's values come from the very code that makes the calls with the switch off (a sink records instead of calling),
so the two paths cannot compute different values; the check compares field by field, apart from the comparison that
decides, and was shown to catch a broken comparison.
