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

## The end of the run when the window closes

Neither project has this problem in this form: totk-pc-recomp's game never shuts the device down and relies on the
autosave; mkw-recomp saves from its exit path. Here the close was seen on the present thread, which ran the process
exit and so ended the run on one of the back end's own threads (`vk-backend.md#the-end-of-a-run`); the fix is ours.
