# runtime/gfx

(Phase 5a; Vulkan in 5c.) The game's graphics: the runtime is the NVN2 driver the game's `sdk` would talk to
(`docs/decisions/0007-graphics-at-nvn2.md`). The front end (`nvn/`) owns every NVN object and records the game's work;
a back end (`backend/`, `vk/`) executes it; `replay/` plays a capture through a back end without the game.
Reference: `docs/dev/reference/nvn-objects.md`, `frame-pipeline.md`, `gfx-backend.md`, `vk-backend.md` and the
`vk-*.md` pages, `replay.md`.

Layer: above `sdk` and `input`, below `app` (`ARCHITECTURE.md` section 3). The rest of the runtime sees `nvn_front.h`
(registration, procedure counts, frames) and `gfx_backend.h` / `backend/gfx_backends.h` (choosing a back end).

## nvn/: the front end

| File | Contents |
|---|---|
| `nvn_front.h` | What the rest of the runtime calls: register the procedures and the host functions, their counts and kinds, the frames presented |
| `nvn_api.h` | What the front end's files share: argument helpers, `NVN_HOST`, fatal errors, waits that leave the virtual core |
| `nvn_procs.c` | `nvnBootstrapLoader`, `nvnDeviceGetProcAddress`; the kinds D (the driver's own lifted code), H (host), T (trap); the per-run `<log>-nvn.tsv` |
| `nvn_names.inc` | Every procedure of the game's driver, sorted, with its kind (written by `tools/survey/nvn_names.py`) |
| `nvn_ids.h`, `nvn_cmd_sig.inc`, `nvn_cmd.h` | Procedure ids; the recorded commands and their signatures; the record format |
| `nvn_obj.c/.h` | The object model: a tag in the guest object, the record in a host table |
| `nvn_device.c` | The device, device information (the survey's `devinfo.tsv`), timestamps, modes |
| `nvn_pool.c` | Memory pools, GPU addresses, physical and virtual pools and their mapping, `nvn_gpu_to_host`; the GPU window, whose finalized ranges are given out again (`nvn-objects.md#the-gpu-window`) |
| `nvn_descpool.c`, `nvn_intern.c` | Texture and sampler pools; interned texture views and sampler states |
| `nvn_texture.c`, `nvn_layout.c/.h` | Textures and the builder's storage questions; the block-linear layout (ported, `THIRD_PARTY_NOTICES.md`) |
| `nvn_shader.c` | Programs and shaders: checks, keys, the shader dump |
| `nvn_cmdbuf.c/.h`, `nvn_cmdrec.c` | Command buffers, their memory accounting and handles; recording and decoding commands by signature |
| `nvn_stream.c/.h` | Who holds a finished recording's bytes, lending them to the back end, `nvn-share`, the bytes and times of the report |
| `nvn_wide.c` | What the runtime records in a picture wider than 16:9: the films' black bars and a banner's words (`docs/dev/reference/vi.md#wide-pictures`) |
| `nvn_queue.c`, `nvn_sync.c`, `nvn_window.c`, `nvn_work.h` | Submitting, fences and syncs, the window's textures and presents, the work lock |
| `nvn_pace.c`, `nvn_pace.h` | The window's 60 Hz display slots of its presents, placed by the `slot-phase` setting (`frame-pipeline.md#pacing`) |
| `nvn_backend.c`, `gfx_backend.h` | The back-end interface and the active back end |
| `nvn_probe.c/.h`, `nvn_probe_table.c`, `nvn_probe_run.c`, `nvn_probe_int.h` | (installer I2) `mtf-recomp --nvn-probe`: the driver's procedure table and device answers (`procs.tsv`, `devinfo.tsv`) made by running the driver's lifted code: the mode and the files, the table and purity read from `sdk`, the runs over watched pages (`nvn-objects.md#the-probe`) |
| `nvn.h` | NVN types and signatures (h1k421, MIT, unchanged) |

## backend/: the back ends

| File | Contents |
|---|---|
| `gfx_backends.h` | The back ends this build has (`--gpu`) and the capture decorator |
| `gfx_null.c` | No GPU: every submission completes at once; only the effects the CPU can see are carried out |
| `gfx_capture.c` | `--capture N`: everything handed to the back end written to `<capture-dir>/<run>.nvncap`, then forwarded |
| `gfx_overlay.c/.h` | The overlay interface the settings menu draws through (`ui.md#the-overlay-interface`): the list format, the mailbox that hands the newest list to the present path, the null overlay |
| `gfx_upscale.c/.h` | What the settings menu reads of the upscaling engines (`vk-backend.md#the-upscaler-row`): each engine's state, refusal class, version or model and whether it draws, its render size for a quality; the null one, Vulkan's `vk_upscale` |
| `gfx_perf.c/.h` | What the performance monitor reads of the back end (`perf-monitor.md#the-sources`): a frame's GPU time, the pipelines made, the back end's counters (draws, textures, uploads, write-backs, the picture's sizes, the display's pace); the null one, Vulkan's `vk_perf` |

## temporal/: per-view camera mathematics

[temporal/](temporal/README.md) decodes the court camera and supplies unjittered camera vectors, jitter and cut decisions for tests.

## vk/: the Vulkan back end (phase 5c)

Layer: above the front end (`gfx/vk` in `ARCHITECTURE.md` section 3); it includes the front end's headers, never the
other way round (the composition root, `app/main.c`, makes it).

| File | Contents |
|---|---|
| `vk_backend.c/.h` | The `GfxBackend`: guest threads copy and queue; the end of a run (`vk-backend.md`) |
| `vk_int.h` | What the back end's files share |
| `vk_load.c/.h`, `vk_fns.inc` | Vulkan's entry points loaded at run time |
| `vk_ctx.c` | Instance, device choice, validation, a lost GPU's report |
| `vk_caps.c` | The capability table (`vk-caps.md`) |
| `vk_sync.c` | Jobs, the timeline, the replay and completion threads, posts; calls run on the replay thread in queue order, waited for (`vk_sync_on_replay`) or not (`vk_sync_post`) |
| `vk_record.c/.h` | The recorder thread: the replay's `vkCmd*` calls queued in a ring and made by a thread of their own (`docs/dev/reference/vk-backend.md#the-recorder-thread`) |
| `vk_exec.c`, `vk_exec_bind.c`, `vk_exec_xfer.c`, `vk_exec.h` | The replay of NVN commands: the handler table, dispatches and the end counts; descriptors and banks; transfers and reports |
| `vk_exec_draw.c` | Draws: the pipeline key, viewports and scissors (`vk-caps.md#viewport-limits`), the index buffer, the draw and its notes, the draw handlers of the table |
| `vk_exec_state.c` | The state a draw records: dynamic state, rasterization, the vertex buffers and the default attribute buffer, the index buffer's binding |
| `vk_exec_trace.c` | The replay's diagnostics: the recent commands logged at a fault, the trace of draws, of shaders skipped and of draws without a pipeline |
| `vk_view.c/.h` | Per-camera provider lifecycle and the raw 1:1 colour copy |
| `vk_dlss.c/.h` | Probes NGX asynchronously and asks the driver for the selected render size |
| `vk_dlss_internal.h` | Exposes the ready session to its camera implementation |
| `vk_dlss_view.c` | Records one temporal evaluation per eligible camera and retires its history by fence |
| `vk_ngx.c/.h` | Locates the feature library and binds the installed driver's Vulkan ABI |
| `vk_fsr.c/.h` | Probes FidelityFX on a worker, picks AMD's offered version and asks it for render sizes |
| `vk_fsr_internal.h` | Exposes the device session to its camera implementation |
| `vk_fsr_view.c` | One FidelityFX context per eligible camera, created on a worker, dispatched and retired by fence |
| `vk_ffx_storage.c` | Supplies matching floating-point storage formats for the 3.1.6 Vulkan implementation |
| `vk_xess.c/.h`, `vk_xess_internal.h` | Intel XeSS-SR Vulkan ABI, optional library, feature requests, size probes and status |
| `vk_xess_view.c` | Intel per-camera creation, dispatch, reset and retirement |
| `vk_scene.c/.h`, `vk_scene_gpu.c` | Identify the linear scene, camera and cuts, build temporal inputs, publish before post-processing |
| `vk_scale.c/.h` | Render compatible scene attachments at the requested internal resolution |
| `vk_motion.c/.h` | Canonical motion variants, the local warm-up hints and background compiler |
| `vk_program_index.c` | The graphics stages of a program, unsigned inputs and pass roles from the player's shader archives. |
| `vk_objects.c/.h` | Reproject moving solids with their previous position data at equal depth |
| `vk_court.c/.h` | Integrate thin painted geometry in the colour buffer before lighting |
| `vk_post.c/.h` | Shared post-processing images and pipelines |
| `vk_ffx.c/.h` | Locates AMD's loader and upscaler pair and binds the FidelityFX API |
| `vk_vendor_lib.c/.h` | Where a vendor library is looked for (`vendor-libs/`, beside the program) |
| `vk_upscale.c` | The engines as the settings menu sees them (`gfx_upscale.h`), and the capabilities `dlss`, `fsr`, `xess` and `upscale-auto` from their probes (`vk-backend.md#the-upscaler-row`) |
| `vk_view_pass.c/.h` | Recognises scene writers and readers through the present crop on the replay thread |
| `vk_viewport.c` | A viewport past the device's limits: the target's extent and the clip-space correction the program applies (`vk-caps.md#viewport-limits`) |
| `vk_exec_indirect.c` | Indirect draws: what each needs from the device, then the commands that read their arguments from the game's memory |
| `vk_state.c`, `vk_sampler.c` | NVN state objects as the driver lays them out; samplers |
| `vk_tex_source.c` | Bounds a texture read to its pool, gathers disjoint pages and verifies zero contents |
| `vk_tex.c`, `vk_swz.c`, `vk_astc.c/.h`, `vk_format.c` | Textures, the block-linear order, ASTC (ported), formats (`vk-formats.md`) |
| `vk_tex_index.c/.h` | Exact and overlapping storage ranges under the texture lock |
| `vk_tex_gc.c` | Textures given back with their pools: the live pools, the release posted to the replay thread, the images waiting for the GPU (`vk-memory.md#textures-given-back`) |
| `vk_retire.c/.h` | Objects the replay thread lets go during a job, destroyed on the completion thread once that job completed (`vk-memory.md#objects-let-go-during-a-job`) |
| `vk_astc_workers.c` | Shares large ASTC uploads between the replay thread and sleeping decoder workers |
| `vk_tex_prefetch.c/.h` | `--vk-tex-prefetch 1`: compressed textures queued at their registration, their contents prepared by helper threads, their images made by the replay thread within a present's budget (`vk-formats.md#prepared-ahead`) |
| `vk_target_ahead.c/.h` | large depth targets (a court's shadow maps) made on a thread of their own between their description and their first pass; `docs/dev/reference/vk-formats.md#large-depth-targets` |
| `vk_fxaa.c` | Game FXAA pass selection and its unfiltered scene sampler |
| `vk_shader.c`, `vk_spirv.c`, `vk_pipe.c` | Shaders by key, module variants, pipelines and their cache (`vk-shaders.md`, `vk-pipelines.md`) |
| `vk_spirv_position.c` | The position variant: the last stage before the rasteriser moves its position by a pushed viewport correction (`vk-caps.md#viewport-limits`) |
| `vk_spirv_prev.c/.h` | Build the previous clip-position vertex variant for a supplied bank history layout |
| `vk_shader_pack.c` | The pack of a shader folder (`shaders.pack`): its reader (held in memory, or lazily an entry at a time for the big static one), its checks against the loose files, the interface record's decoder (`vk-shaders.md#the-pack`, `#the-static-pack`) |
| `vk_shader_preload.c` | Every translation of the packs loaded at the start on background threads (`vk-shaders.md#loaded-at-the-start`) |
| `vk_pipe_keys.c` | The pipeline key list beside the cache: the pipelines a run made for draws, for the next start (`vk-pipelines.md#the-key-list`) |
| `vk_pipe_prewarm.c` | The listed pipelines made ahead of their draws on background threads at the start: this PC's key list and the shipped list, each pipeline once (`vk-pipelines.md#made-ahead`) |
| `vk_pipe_states.c` | The shipped pipeline list (`assets/pipeline-states/`): its text read and written, its depth formats for this device, where it is found (`vk-pipelines.md#the-shipped-list`) |
| `vk_mem.c`, `vk_pool.c` | Device memory, upload arenas, the game's pools: import, mirrors, copies (`vk-memory.md`) |
| `vk_pool_reads.h` | Reuse mirror reads within a recording without retaining pointers into the import table |
| `vk_pool_int.h` | The pools' table shared by `vk_pool.c`, `vk_pool_lazy.c`, `vk_pool_copy.c` and `vk_pool_small.c`: an import's fields, its states, the table's lock |
| `vk_pool_lazy.c` | Imports not made when the pool was (`--vk-pools-lazy`): at a first use, by the helper, the waits for an import in progress, their counts and end lines (`vk-memory.md#lazy-import`) |
| `vk_pool_small.c` | The small results the GPU writes for the CPU, in copies of ours, so the next picture need not wait (`vk-backend.md#frame-overlap`) |
| `vk_pool_copy.c` | Copy mode (a driver without host import, `--vk-pools copy`): each pool's own buffer, the uploads of written pages and the write-backs (`vk-memory.md#copy-mode`) |
| `vk_pool_import.c/.h` | `--vk-pools-lazy 2`: the helper thread that imports the CPU-accessible pools in the order made, and its queue (`vk-memory.md#lazy-import`) |
| `vk_latency.c/.h`, `vk_reflex.c`, `vk_anti_lag.c` | Driver latency: Reflex and Anti-Lag 2 providers, submit and present ids (`latency.md`) |
| `vk_display_choice.c` | The monitor and the full-screen mode: values, checks, the menu's lists (`window.md#the-monitor`) |
| `vk_present.c`, `vk_present_slot.c/.h`, `vk_present_mode.c`, `vk_window_size.c`, `vk_gputime.c` | Presenting, the present mode picked from the surface's, the window's size (`window.md#the-size`), screenshots, frame statistics, GPU time (`vk-present.md`) |
| `vk_framegen.c/.h`, `vk_fg_pace.c/.h`, `framegen/` | Frame generation: the motion search and the pictures made between two of the game's, how many and when each is shown, the compute programs (`vk-framegen.md`) |
| `vk_present_shot.c/.h` | The presented pictures saved as PNG (`--shots`) |
| `vk_blit.c` | Filtered 2D copies into R11G11B10F colour attachments where direct blits are unavailable |
| `vk_screen.c` | Construction of single-colour host pipelines for copies and overlay draws |
| `vk_overlay.c` | The overlay drawn over the presented picture: its pipeline, buffers and textures (`ui.md#the-vulkan-overlay`) |
| `vk_live.c` | The Advanced settings applied at once: each applier and what it reads back (`vk-backend.md#settings-applied-at-once`) |
| `vk_temporal.c/.h` | Record the temporal census on the replay thread and own its run-local TSV |
| `vk_position_inputs.c` | Identify vertex inputs and constant banks reaching Position in a translated module |
| `vk_trace.c` | `--vk-trace`: one frame's commands logged and its textures saved |

## replay/: captures without the game

| File | Contents |
|---|---|
| `replay.c/.h` | `--replay FILE`: a capture's records through a back end, the front end's part played from the file (`replay.md`) |

## Where one thread waits for another

`ARCHITECTURE.md` section 6 asks for every such wait to be listed here with its reason. The null back end runs on the
calling guest thread. The Vulkan back end has three threads of its own (`vk-replay`, `vk-complete`, `vk-present`,
plus `vk-translate` on a development PC, `vk-cache-save` with `--vk-cache-autosave 1`, up to six `vk-prewarm` at the
start with `--vk-prewarm 1`, `vk-pool-import` with `--vk-pools-lazy 2`, up to seven `vk-tex-prefetch` with
`--vk-tex-prefetch 1`, and `vk-close` once the window is closed); its waits are in the second table.

| Wait | Where | Why |
|---|---|---|
| The work lock | `nvn_queue.c` `nvn_work_lock` (submit, fence, present; `nvnQueueFenceSync`) | calls into the back end that have an order arrive in submission order |
| `nvnQueueFinish` | `nvn_queue.c` | the console's call waits for the GPU; it waits for the back end's fence (at once with the null back end), off its virtual core |
| `nvnSyncWait` | `nvn_sync.c` | the CPU waits for a sync to be fenced and completed, or the timeout, off its virtual core |
| `nvnWindowAcquireTexture` | `nvn_window.c` | a texture still on screen comes back at the slot of the present that replaces it (60 Hz clock) |
| `nvnQueueWaitSync` | `nvn_sync.c` | does not wait: on one timeline a sync fenced later by another queue is passed (noted on first sight; known problem) |

| Wait (Vulkan) | Where | Why |
|---|---|---|
| a fence or sync's value | `vk_sync.c` `vk_sync_wait` (guest threads through `be_wait`; `nvnQueueFinish`, `nvnSyncWait`) | the value completes when the completion thread has seen the GPU finish that job and written its posts |
| the next job | `vk_sync.c` replay thread | waits on `g_queued` until the first item arrives or shutdown starts |
| the recorded calls | `vk_record.c` `vk_record_end`, `vk_record_hold` (replay thread) | a buffer is ended, or given to a vendor's library, only once the recorder thread made every queued call; also when its ring is full |
| the next call | `vk_record.c` recorder thread | polls, then waits on `wake`: up to 2 ms while a part is recorded, until the next part otherwise |
| a submitted job | `vk_sync.c` completion thread | waits on `g_submitted_jobs` until the first submission arrives or replay has drained and stopped |
| the GPU | `vk_sync.c` completion thread, `vkWaitSemaphores` on the job's timeline value (1 s steps; a lost GPU ends the run) | posts (reports, events, copy mode's write-backs) are written only after the GPU's work |
| CPU texel access | `vk_tex.c` `read_texels`/`write_texels` through `vk_sync_on_replay` (a guest thread) | the image belongs to the replay thread: the copy runs there, in stream order |
| a texture filled by a buffer copy | `vk_tex.c` `vk_tex_stale` (replay thread) | the copy's job must complete before memory is read for the image |
| a large CPU-decoded ASTC level | `vk_astc_workers.c`: one mutex for assignments and completion | the replay thread waits for the last strip before submitting the image. Helpers release the mutex while decoding and never acquire another module's lock. |
| a free frame image | `vk_present.c` `free_slot` (replay thread) | all four frame images still waiting to be shown |
| a frame's work and its display slot | `vk_present.c` present thread | a frame is shown after its job completes, at the console slot or the provider display deadline, in every present mode (`vk-present.md#present-mode`) |
| a shader translation | `vk_shader.c` (`--vk-translate 1`: the `vk-translate` worker; 2: the replay thread itself) | the worker sleeps until a key is queued and waits for the translator process; with 2 the replay thread runs the translator and waits for it (replays) |
| the end of a run | `vk_backend.c` `be_finish` | a bounded wait for the queued jobs, then the threads stop (never from the back end's own threads) |
| a pipeline being made, and the cache's copy | `vk_pipe.c`: pipelines are made holding `g_cache_use` shared; the saver (`vk-cache-save`) copies the cache's data holding it exclusive, trying for it in 2 ms steps for about 2 s (put off otherwise); the end of the run queues for it | no pipeline is made into the cache while the driver reads it (Intel's Windows driver crashed on that); a queued exclusive request would hold back the replay thread's next pipeline, so the saver never queues; the copy holds it 0.4 to 0.8 ms (`vk-pipelines.md#saved-during-the-run`) |
| the saver's next round | `vk_pipe.c` `saver_main`: a 500 ms condition wait, ended at once by the end of the run | it saves 5 s after the last new pipeline; the end of the run stops it before its own write |
| the end of a run after the window closed | `vk_backend.c` `vk_backend_window_closed`: the `vk-close` thread runs `on_close` (the process exit, then `be_finish`); the present thread goes on taking frames | the end of a run waits for the present thread and stops it, so it cannot run on it; there it would return before the pipeline cache is written |
| a pipeline being made ahead | `vk_pipe.c` `made_for_draw` (replay thread): a condition wait (`g_made_cond` with `g_made_lock`) | a draw needs a pipeline a `vk-prewarm` thread is making: waiting is shorter than making it again; counted, logged as a hitch past 17 ms (`vk-pipelines.md#made-ahead`) |
| the prewarm's threads at the end | `vk_pipe_prewarm.c` `vk_prewarm_stop` (`vk_pipe_destroy`) | each finishes the pipeline it is making, then the cache is written |
| a translation another thread is loading | `vk_shader.c` `tr_load`: a condition wait (`g_loaded_cond` with `g_lock`) | a translation is loaded once, whichever thread asks first (the replay thread, or a load by key ahead); the loader holds no lock while it reads the files and makes the module |
| a pool's import in progress (`--vk-pools-lazy 2`) | `vk_pool_lazy.c` `vk_pool_wait_import`: a condition wait (`g_import_cond` with `vk_pool.c`'s `g_pool_lock`); the replay thread at a pool's first use (`span_of`), a guest thread finalizing it (`vk_pool_gone`) | the import runs with `g_pool_lock` let go (the helper's, or another thread's first use): a pool is imported once and used or finalized only when whole, and the collection never frees one in the middle; counted, the longest in the end line (`vk-memory.md#lazy-import`) |
| the next pool to import | `vk_pool_import.c` `helper` (`vk-pool-import`): a condition wait (`g_tcond` with `g_tlock`) | nothing queued: it sleeps until a pool the CPU can access is made, or the run ends |
| the helper at the end | `vk_pool.c` `vk_pool_destroy` -> `vk_pool_bg_stop` (the end of a run, a restart of the back end) | it finishes the import it is in and is joined before the pools' table is freed; never from the helper itself (it is one of the back end's own threads) |
| the next texture to prepare (`--vk-tex-prefetch 1`) | `vk_tex_prefetch.c` `helper_main` (`vk-tex-prefetch`): a condition wait (`g_work` with `g_lock`), timed at 2 ms while the oldest queued textures wait for the GPU to complete the jobs queued before their registration (each submission's start wakes them too) | nothing queued, the prepared bytes at the cap, or a registration's earlier jobs not done yet (memory is read only after them) |
| the next large depth target to make | `vk_target_ahead.c` `helper` (`vk-target-ahead`): a condition wait (`g_work` with its `g_lock`) | a view described by a guest thread (`vk_target_ahead_note`), or the end (`vk_target_ahead_stop`, which joins it) |
| a large depth target being made | `vk_target_ahead.c` `vk_target_ahead_take` (the replay thread): a condition wait (`g_done` with `g_lock`) | the helper publishes it or gives it up: one image's creation and binding, no lock held |
| a pool finalized while a texture in it is read | `vk_tex_prefetch.c` `pool_gone` (a guest thread in `be->pool`, holding no front-end lock): a condition wait (`g_done` with `g_lock`) | a helper preparing one of its textures stops at its next strip and lets go; the replay thread making its image or taking its contents lets go once recorded; the game frees nothing being read; counted, with the time, in the end line (`vk-formats.md#prepared-ahead`) |
| Engine calls and shutdown | `vk_dlss.c` `api_lock` serialises menu queries with replay calls after publication. `vk_fsr.c` holds `size_lock` around size queries. Each engine detaches its context under its own lock. | Query parameters remain live during the call. The exclusive NGX probe takes `g_qlock` only for its private submit and releases it before its fence wait. |
| Cached menu sizes | `vk_upscale.c` `g_lock` wraps a size query and `vk_upscale_forget` | The menu can ask every frame and query the engine once per size and quality. |
| Motion variants | `vk_motion.c` holds its lock for the entry table and queue only. It removes an item before doing any driver work. | No cache, layout or GPU lock is taken inside it. Replay reads a completed program by acquire after the worker's release. |
| Post-processing | `vk_post.c` worker owns optional program creation, replay joins it on first use | Shutdown joins any remaining job before `vk_smaa_stop`. The worker does no queue submission. |
| the helpers at the end | `vk_backend.c` `be_finish` -> `vk_tex_prefetch_stop`, after `vk_sync_stop` (the end of a run, a restart of the back end) | each stops at its next strip and is joined before the entries are freed; the replay thread is already stopped, so no image is being made; never from a helper itself (they are the back end's own threads) |

`vk_view_pass.c` owns its frame observations and provider session on the replay thread. It takes no locks: the
provider chosen and the count of evaluations are atomics the menu's thread reads (`vk_view_drawn`). The back end
reads the final counters after replay stops.

Lock order: `vk_sync.c`'s `g_lock` before `g_qlock` (the `VkQueue`: submits and presents); `vk_pipe.c`'s `g_save_lock`
(one save at a time) before `g_cache_use` (shared while a pipeline is made, exclusive while the cache's data is copied),
and its saver's `g_saver_lock` held across neither; its `g_made_lock` (the made table, the layouts) is taken alone and
never held while a pipeline is made; `vk_shader.c`'s `g_lock` (its tables) and a translation's
`var_lock` (its module variants, held while one is rewritten and made: `vk_spirv_change`, `vkCreateShaderModule`) are
never held together, nor across a call into the front end; `vk_tex.c`'s `g_lock` (its tables) is held while an image
is made and filled: inside it `vk_mem.c`'s and `vk_pool.c`'s locks, the front end's `nvn_pool.c` lock (`gfx_gpu_to_host`)
and `vk_tex_gc.c`'s `g_lock` (the live pools, the images waiting for the GPU) are taken, never the other way round;
`vk_tex_gc.c` takes its lock alone everywhere else and calls `vk_tex_detach` and `vk_tex_free` without it;
`vk_record.c`'s `lock` (the recorder's sleep) is taken alone; `vk_retire.c`'s `g_lock` (the objects let go) is taken alone and never held while one is destroyed; the other
Vulkan locks (`vk_mem.c`, `vk_pool.c`, `vk_present.c`, `vk_pipe_keys.c`: its list, released before the file is written)
guard their own tables, are taken alone and never held across a wait or a call into the front end. `vk_upscale.c`'s
`g_lock` precedes the engine lock (`api_lock` for NGX, `size_lock` for FidelityFX). Either NGX
builder can take `g_qlock` inside `api_lock` for its private submit. Release the queue lock before
waiting for the fence. The replay thread joins the builder outside both locks. Shutdown drops
the engine lock before calling `vk_upscale_forget`. `vk_pool.c`'s
`g_pool_lock` (shared with `vk_pool_lazy.c`, `vk_pool_copy.c` and `vk_pool_small.c`; `vk_sync.c`'s completion thread takes it for the small
results, before `g_release`) and `vk_pool_import.c`'s `g_tlock` (the helper's
queue) are never held together: a pool goes into the table under `g_pool_lock` and its ticket into the queue after
`g_pool_lock` is let go; the helper takes a ticket under `g_tlock`, lets it go, then takes `g_pool_lock`.
`vk_pool_lazy.c`'s `g_import_cond` is waited on with `g_pool_lock`, which the wait lets go; with
`--vk-pools-lazy 2` `g_pool_lock` is also let go around the driver's import (the pool is `IMP_BUSY` meanwhile, and a pool
in that state is found again by its start and creation number, the table having moved); with 0 and 1 the first-use
import is made under it, as before. A thread that waits for an import holds no other lock (`vk_tex.c` calls only
`vk_pool_flags` and `vk_pool_serial`, which never wait). `vk_tex_prefetch.c`'s `g_lock` (its entries, queues, pool
table and counts) is taken with no other back-end lock held, and inside it only the front end's `nvn_pool.c` lock
(`gfx_gpu_to_host`) and the memory account's lock are taken, both leaves; `vk_tex.c`, `vk_tex_gc.c`, `vk_pool.c`,
`vk_mem.c` and `vk_sync.c`'s waits are called with it let go (`vk_tex.c` calls `vk_tex_prefetch_take` and
`vk_tex_prefetch_release` from `vk_tex_prepare` without its own `g_lock`). The replay thread never waits for one of its helpers;
a finalize waits on `g_done` holding no other lock, and the helpers and the replay thread it waits for take no lock
of the game's front end but the leaf above.
`vk_target_ahead.c`'s `g_lock` (its list and counts) is held across no Vulkan call and takes no other lock inside. The
replay thread waits for that file's thread with `vk_tex.c`'s `g_lock` held (an image is made under it); that thread takes only
`vk_mem.c`'s lock and calls nothing of `vk_tex.c` that locks.

Other locks (`nvn_obj.c`, `nvn_pool.c`, `nvn_shader.c`, `nvn_intern.c`, `nvn_cmdbuf.c`, `gfx_capture.c`) guard their own
tables only and are never held across a wait.

## How to test

Self-tests `gfx-nvn-pools`, `gfx-nvn-submit`, `gfx-nvn-submit-lifetime`, `gfx-nvn-memory-callback`, `gfx-nvn-programs`, `gfx-nvn-window`, `gfx-capture`,
`gfx-sdk-overrides`, `gfx-nvn-procs` (`runtime/tests/test_gfx.c`); `tests/test_gfx_tools.py` for the capture reader
and the names check; `gfx-nvn-gpu-window` (the window's ranges given out again). Vulkan: `gfx-vk-swizzle`, `gfx-vk-replay`, `gfx-vk-replay-mirror-sync`, `gfx-vk-replay-pools-lazy`, `gfx-vk-import`, `gfx-vk-window-closed`, `gfx-vk-cache-autosave`, `gfx-vk-shader-by-key`, `gfx-vk-view-ids`, `gfx-vk-prewarm`, `gfx-vk-tex-release`, `gfx-vk-mem-holes` (`runtime/tests/test_vk.c`;
`docs/dev/reference/vk-backend.md#how-to-test-it`), `gfx-vk-pools-queue`, `-busy`, `-threads`, `-restart`,
`-same-bytes` (`runtime/tests/test_vk_pools.c`: the pools' imports not made when the pool is, a running back end over
the test's own memory), `gfx-vk-prefetch-same`, `-changed`, `-gone`, `-drop`, `-budget`, `-restart`
(`runtime/tests/test_vk_prefetch.c`: textures prepared ahead, `vk-formats.md#how-to-test-it`), `gfx-vk-spirv` and the
other parts that need no GPU (`runtime/tests/test_vk_parts.c`).

The NGX worker owns the driver during initialisation. Release/acquire publication hands it to the replay thread. Stop joins the worker and drains retired features before destroying the device.
