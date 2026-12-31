# The Vulkan back end

## What it is

(Phase 5c.) The back end that draws the game's pictures: a `GfxBackend` (`gfx-backend.md`) over Vulkan 1.3 that
replays the NVN2 front end's resolved command streams (`frame-pipeline.md#recorded-commands`) into Vulkan command
buffers, on any vendor's GPU that has the rows the capability table requires (`vk-caps.md`). `--gpu vulkan` selects
it; `--gpu null` (the default) stays the no-GPU back end. Its neighbours have pages of their own: memory and pools
(`vk-memory.md`), pipelines (`vk-pipelines.md`), shaders (`vk-shaders.md`), formats (`vk-formats.md`), presenting
(`vk-present.md`), captures replayed without the game (`replay.md`).

## How it works

### Device

`vk_ctx.c` makes the instance (Vulkan 1.3, the window system's surface extension when there is a window,
`VK_EXT_debug_utils` when present) and picks a GPU: `--vk-device N` (its number in `--vk-devices`' list) or, by
default, the first device the capability table accepts in the order discrete, integrated, virtual, software. The log
names the device, its kind, driver and API version and whether the choice was automatic. A device the table refuses
is named with what it lacks. `--vk-validation 1` adds the Khronos validation layer (when installed): its errors and
warnings are counted, the first 400 logged, and the end-of-run line gives the count.

Another program's layer (an overlay, a recorder) can make `vkCreateInstance` fail. The log then lists the layers of the
PC and the instance is asked for once more with `VK_LOADER_LAYERS_DISABLE=~all~`, the environment put back after
(`instance_without_layers`). Not with the validation layer on, nor out of host memory. Not seen on a real broken layer.

### Loading Vulkan

`vk_load.c` opens the system's loader (`vulkan-1.dll`, from System32 only; `libvulkan.so.1`) at run time and loads the entry points by
name (`vk_fns.inc`), so the executable starts, runs the null back end and its self-tests on a PC without Vulkan. A
missing loader is a clear error only when `--gpu vulkan` is asked for.

### Threads

Guest threads only copy and queue (`vk_backend.c`): a submission's records are copied into a job, a present becomes a
job of its own, objects are noted for the replay thread to make on first use. Every job takes the next value of one
timeline semaphore when it is queued; that value is the front end's fence. The threads of the back end:

- `vk-replay` records each job in queue order. Only its last submission signals the job's value.
- `vk-record` makes the Vulkan calls of that recording (below, "The recorder thread");
- `vk-complete` waits for the values in order, writes what the CPU must see after the GPU's work (`VkPost`: counter
  reports, timestamps, events, copy mode's write-backs, small results), hands the job's command buffer, descriptor pools and arenas
  back and publishes the value as completed;
- `vk-present` shows frames (`vk-present.md`);
- `vk-close`, only when the window is closed: ends the run (below, "The end of a run");
- `vk-target-ahead`: makes a court's large depth targets between their description and their first pass
  (`vk-formats.md#large-depth-targets`);
- `vk-cache-save`, below normal priority: saves the pipeline cache during the run (`vk-pipelines.md#saved-during-the-run`).

Lock order and every wait between threads: `runtime/gfx/README.md`. A back end made again in the same process (the
self-tests make several) starts its queues, counters and its one-shot command buffer from nothing (`vk_sync_start`).

The replay and completion queues each have one consumer. Under the same mutex, appending to an empty
queue signals just that consumer. An already queued item guarantees that the consumer will check again.
Fence waiters and callers waiting for a replay function have separate condition variables. Each group
rechecks its own predicate on broadcast. Completion skips the fence broadcast when no thread is waiting.
The count changes under the job lock, including the timeout path. A completed picture goes straight
to the [present thread](vk-present.md#the-frame) after that lock is released.
A posted function has no caller to wake. During shutdown,
replay drains its input and signals completion that no more submissions can arrive. Completion drains
the remaining submitted jobs before returning. `gfx-vk-replay` checks FIFO order across posted and
synchronous calls, an unchanged timeline for both, a zero-timeout wait and the subsequent GPU readback.

### The recorder thread

At more than 144 pictures a second one thread cannot both decide what to draw and make the driver's calls. With
`--vk-recorder 1` (the default) `vk_record.c` puts its own functions in place of the `vkCmd*` pointers of `vk_fns.inc`.
A call into the buffer of the part being recorded is copied into a ring, its arrays included, and `vk-record` makes
the calls in the same order. A call into any other buffer (mirror refresh, one-shot work, the window) is made at once.

- `submit_part` refreshes the mirrors first, then waits until every queued call was made, and only then ends and
  submits the buffer.
- The parts' buffers have a command pool of their own, because the replay thread records the refresh of the mirrors at
  the same time and Vulkan allows one thread at a time in a pool.
- A call the ring cannot take (a structure with a `pNext` chain, more than 512 KiB) waits for the queue, then is made
  by the replay thread.
- A vendor's upscaler records with entry points of its own. `vk_view.c` calls it between `vk_record_hold` and
  `vk_record_release`. Do the same for any other code that is given the command buffer.
- A new command goes into `vk_fns.inc` as `C` (or `EC`, optional). It does not compile without its `put_` and `run_`
  functions.

The thread polls for a short time while a part is recorded and sleeps between parts. `gfx-vk-recorder` replays the
same pictures with it on and off. The end line `vk record` counts the calls and the waits. The ring and its packets are
adapted from mkw-recomp (MIT). Times: [the match at a high frame
rate](../../research/match-frame-rate-20261222.md#the-recorder-thread).

#### Small descriptor packets

The replay pushes descriptors for almost every draw. As whole `VkWriteDescriptorSet` structures each takes 88 bytes of the
ring, and the ring is larger than a core's cache. `--vk-record-compact 1` (the default) queues 32: the binding, the type
and the buffer or image. The recorder writes the structures again before the call. 0 queues them whole. 2 also unpacks each
packet at once and compares it with the call. An array of descriptors, a `pNext`, another type or more than 128 writes
goes whole. The end line counts the small ones. `gfx-vk-recorder` runs the three modes. The gain is not measured yet.

### Early submission

One large recording can delay the start of the GPU's work until much of the frame has passed.
`--vk-submit-draws N` (default 60) hands the GPU what is recorded so far at the first pass boundary after every N
draws, up to eight submissions a job. Zero keeps a single submission. The recorder must be between commands with no
rendering pass open; any object draws for a closed pass are already flushed. A job needs
[per-use mirror refresh](vk-memory.md#mirror-refresh) or imported pools. A traced frame, serial mode, lazy fills
and the other pool modes keep the job together. A GPU write to memory the CPU can see does not: the parts run in
order on one queue, and the game is told of the job once, after its last part.

The recorder counts successful draws in the current job, including indirect draws, as it records them.
This avoids polling global diagnostic counters between commands.

Each part refreshes the mirror granules its commands read. All use the same queue, the same frame
identity and the same slot for descriptors and upload allocations. A new command buffer must
establish graphics pipeline, descriptors, viewport, scissor, vertex and index bindings again. The
game's NVN state persists. Each part measures its own GPU ticks. The total excludes time between parts.
Only the last part signals the timeline, for all of them. Posts, fences, resource
retirement, presentation and object history stay with their original job or frame.

`gfx-vk-replay-mirror-sync` forces a boundary between adjacent strips. It alternates vertex stream 3,
then 0, then 3 with the same program. Check both colours and the untouched red area over a changed
uniform and across the pool modes. See the
[doubles measurements](../../research/rendering-performance-20261217.md#why-the-doubles-introduction-slows-down)
for the machine, route and timing limits, and
[the match at a high frame rate](../../research/match-frame-rate-20261222.md) for the threshold. Only measured on the
Windows RTX PC; AMD, Intel and Linux are not tested.

Parts spread over the whole job (a small first one, then 500 us of recording each, up to 32) were tried on 2026-12-23 and
removed: no gain in frame rate in a match (RTX 5080, NVIDIA 621.47).

### Frame overlap

The game waits for a fence before it uses a picture's memory again. While that fence means "the GPU is done", the game
cannot start its next picture during the GPU's work on this one. With `--vk-frame-overlap 1` (the default) a fence is
reached once the job is recorded and submitted and no longer needs the game's own memory:

- What a job reads through a mirror is copied to staging when it is recorded (up to 8 MiB a refresh; a larger first
  fill holds the job).
- A small read that no mirror serves (up to 64 KiB) is copied to the job's bank arena (`snapshot` in `vk_pool.c`).
  The pool keeps the exact byte ranges the GPU wrote: a read beside them can be copied, a read of them
  uses the game's memory ("Held jobs").
- Small results the GPU writes for the CPU live in copies (`vk_pool_small.c`, below).

Everything else sets a `VK_HOLD_*` reason on the job, and the game waits for the GPU as it did. The game never gets more
than one picture ahead: nothing is released past a picture the GPU still has. `nvnQueueFinish` and
`nvnMemoryPoolFinalize` still wait for the GPU itself (`vk_sync_completed`), because the memory may become something
else. Reports and timestamps of a released job are written at its release, with that moment's clock.

Small results: this game's GPU writes the picture's mean brightness and the lights' visibility into three 4 KiB pages it
also uses for other data. A page written by 30 jobs, each time in ranges inside the page, gets a copy in GPU memory. Every GPU
access inside the page then uses the copy. Before each submission the words the CPU changed go up. At the job's end
the written ranges go to staging, and the completion thread writes them into the game's memory, except words the CPU
wrote later. An access that reaches past the page takes the copy away, and the page needs twice as many jobs to get it
back.

What differs from the console: the game may read such a result one picture later. In the match it reads none of them
before the GPU is done; in the menus one brightness value sometimes. A result not written for 64 jobs is waited for, so
a new scene never starts with the last one's value.

Do not protect the game's pages to catch an early read. That was the first version: the pages were closed until the GPU
was done. Closing a page of a pool the driver imported lost the GPU after ten seconds (`gfx-vk-replay-pools-lazy`, RTX
5080, NVIDIA 621.47); the match did not show it.

Without write tracking (Linux) and in the `import` and `copy` pool modes, jobs are always held. The end line
`vk sync: frame overlap` counts the released jobs and the reasons of the others. `gfx-vk-replay-mirror-sync` replays 48
pictures whose colour is such a result, with CPU writes beside it.

### Held jobs

A held job makes the game wait for all of its GPU work. The end lines `vk hold:` say who holds: the NVN command, the pool,
the bytes, why, and in how many jobs. Reasons that are not a problem: a movie's frames (`CopyBufferToTexture` from the
decoder's pool, hundreds of KiB), and a page's first 30 jobs.

Tried and removed: letting a held job go once its last part that uses the game's memory in place ran, instead of all of
it. In a match (RTX 5080, NVIDIA 621.47, 2026-12-23) that part ended 0.019 ms before the job on average, and was the job's
last part in 1,488 of 1,518 held jobs. There is nothing to gain.

Tried and removed: copying, when the draw is recorded, up to 128 KiB of bytes the GPU wrote once every job that writes them
was done (`--vk-copy-written`). The copies were right: 0 of 4,799 differed from the game's memory. But in a match (the same
PC and driver, 2026-12-23) only 90 jobs were held by nothing else, of 2,336 held by a read and 1,594 by a write: a job that
reads such bytes almost always writes some too, and a write in place holds it whatever it reads. Copying a job's reads
is worth trying again only once its writes no longer hold it.

#### Why the writes still hold

A small write holds until its page has been steady for 30 jobs, and one that crosses a page always does. Neither can be
let go earlier without showing the game older data. Once the job is let go the game may read the bytes, and the GPU has
not produced them. Whether it does read them cannot be known without closing the page, which lost the GPU (above).
Knowing the page's other bytes does not help: they are not the ones that are late. The 30 jobs do not prove it either:
they are where this back end accepts a result one picture late, and a scene's first result is where the game is most
likely to look.

### Time per kind of pass

`--vk-pass-stats 1` (default 0) adds the end lines `vk passes:`, one for each set of render targets (count, depth, layers and
size): passes, draws, replay time from the pass's opening to its close, and GPU time. Depth only with several layers is the
shadow cascades. For passes without colour a second line counts the reports and events recorded while one is open or
between two of them, and the bindings of textures the GPU wrote. Its two timestamps per pass wait for the work before
them, as the full barrier between passes does, but they are not free: do not compare frame rates with it on. A pass
over the 256th of a submission has no GPU time.

For passes with a depth target and 16 draws or more on average a line gives the draws of a frame's first pass of the
kind, second, and so on (the eighth place holds all later ones), and the part of the frame's draws in its largest: a pass is
recorded by one thread, so that part bounds what recording a kind on several threads could save
(`#recording-a-submission-in-pieces-measured-not-built`).

### Recording a submission in pieces: measured, not built

A second replay thread could record some of the heavy render passes (a depth target, 64 draws or more) while the first
goes on. On 2026-12-23 such passes were recorded as pieces that knew nothing of what came before, each with its own command
buffer, memory and copy of the state, all by the same thread, to learn what cutting costs. The code was removed: the
gain left is not worth 1,000 to 1,500 lines and a second thread in the object history and the scene's view.

A match, RTX 5080, NVIDIA 621.47, 2026-12-23, one pair of runs:

| What | Value |
|---|---|
| scene passes a frame, with and without pieces | 5.1 |
| a piece | 428.6 draws; 3.36 pieces a cut submission, 88 % of the draws |
| recording a frame | 6.41 to 6.70 ms: cutting costs 0.29 ms |
| a draw of the scene, the driver's calls left to the recorder thread | 1.66 us |
| the same on a thread that makes them itself | 2.18 us |
| a draw of the shadow cascades, both ways | 0.66 and 0.94 us |

The worker would have no recorder thread, so its draws cost the second price. Estimated from these, not measured:

| Work shared | One thread | With a worker |
|---|---|---|
| the scene's 2nd to 5th pass (the 4th has 57 % of the draws) | 2.47 ms | 1.58 ms |
| the cascades and the two 640x360 passes, only if they are adjacent in the frame (not checked) | 1.01 ms | 0.62 ms |

Less the 0.29 ms of cutting, 0.6 to 1.0 ms a frame remain, before waking the thread, joining, locks and the
processor time taken from the game's threads. The replay must also wait for the worker where the scene's view ends.

What would change the answer:

- the view's evaluation recorded after the pieces are joined, so the replay goes on without waiting: up to 2.3 ms;
- recording, and not the GPU (6.05 ms a frame in that match), limiting the frame rate by a wide margin;
- the scene's draws spread evenly over its passes, or a draw much dearer to record.

A cut must fall only where a pass opens anyway. Commands without a handler (`ResetCounter`, `SetRenderEnableConditional`) do
not close a pass: cutting there made 26 passes of the 5 and recording 1.2 ms slower.

### Replay

`vk_exec.c` turns a job's NVN commands, in stream order, into Vulkan commands: one handler per command (a
table by procedure id; the draws' handlers are `vk_exec_draw.c`'s, the state a draw records `vk_exec_state.c`'s; a command without one is logged once by name and has no effect). State commands write the
replay state, which persists across submissions as the console's GPU state does. A draw turns the state into a
pipeline key (`vk-pipelines.md`), a descriptor set and dynamic state, opening a render pass on the current targets
when none is open. A pass closes when the targets change, at a barrier, before a transfer outside it and at the end
of the job, each time with a full memory barrier: coarse ordering that is always correct (`#barriers` for the ones left
out). At the start of each job
the pools' mirrors or copies are brought up to date (`vk-memory.md#mirrors`).

The draw checks for an open pass before pipeline lookup and again after binding, since a texture upload can
close it. The two checks and attachment clears inline the same condition. An active pass with unchanged
targets continues immediately. Only a closed pass or dirty targets enter `vk_exec_open_pass`, which
allocates the attachment descriptions on the stack. The [comparison](../../research/pool-mirrors-old-and-totk.md#longshot-on-pc)
records the draw and pass counts.

### Kept between draws

Many draws change little of the state the last one used. Three answers are kept instead of worked out again:

| Option | Kept | Until |
|---|---|---|
| `--vk-keep-pipeline` | the pipeline key and the pipeline | a state in the key changes, or another pass opens |
| `--vk-keep-state` | the viewports, with their correction; that depth, stencil and raster state are recorded | one of them changes, the target's size changes, or another pass recorded its own |
| `--vk-keep-textures` | the view of a texture id for a shader's type | the recording ends |

Each takes 0 (off), 1 (the default) or 2: worked out all the same and compared, and the new answer drawn. The end lines
`vk exec: kept between draws` give the answers kept of those asked and, with 2, whether any was wrong.

The handlers of the state commands compare what they are given with the replay's state and count real changes
(`g_changes`), so binding the same state again keeps everything. Code that writes a counted field elsewhere must
count it. What the game does not set is asked at each draw: the viewport correction and FXAA for the pipeline, the target's size and
the shadow scale for the viewports. The scene's scale and jitter change `VkRec.vp` after `viewports`, so a draw that
keeps the viewports starts from the copy made before them. A pipeline that is missing or failed is not kept.

Not kept: the scissors (the scene's scale can begin inside a pass and tells nobody), and the lookup of a texture's pool
entry, which the game may rewrite. Every use of a texture still goes through the staleness check and the scene's notes.

The idea of a texture memo and of a mode that checks every hit is mkw-recomp's (`MKW_TEX_MEMO`); the code is ours. The
gain is not measured yet. `gfx-vk-kept` replays draws whose picture is wrong if a change goes unnoticed, in the three modes.

### Barriers

Every barrier of the replay is the same full one: all writes before it, seen by all accesses after it. With
`--vk-barrier-skip 1` (the default) a barrier of the game is left out when nothing was recorded since the last one, which
most often closed a pass or followed a transfer. 0 writes them all, as a traced frame always does.

It is right by the Vulkan specification, on any device. The barrier already written takes every earlier command and write
in its first scope and every later command and access in its second. A repeat with no command between them has the same
two scopes, so it adds no dependency.

In a match (RTX 5080, NVIDIA 621.47, 2026-12-23) 317,320 barriers were left out and 415,660 written, without a gain in frame
rate. Leaving out the barrier between two dispatches in a row as well (25,861 more) gained none either and was removed: only the
game's own barriers could show that it is safe.

A command that is not listed as state in `vk_exec.c` `table` counts as recording work. Do not mark one `OP_STATE` unless it
records nothing. The end line `vk exec: full barriers` counts the barriers written (by the whole back end) and left out.
`gfx-vk-op-order` checks the classes without a GPU, `gfx-vk-barrier-skip` the pictures and the counts with 0 and 1.

### State

The game binds NVN state objects by value; their bytes are the console driver's own encoding. `vk_state.c` holds the
table of where each field is, measured by running the game's driver (`tools/survey/nvn_state_layout.py`, which also
checks the table), and maps NVN enums to Vulkan's. Everything Vulkan 1.3 can set at draw time is dynamic state.

Each state field indexes its measured byte range directly. The replay thread remembers its last graphics
pipeline lookup by the full key. Within one command buffer it also remembers the bound graphics pipeline,
depth and stencil settings, viewports and scissors. It also remembers the polygon state, topology, discard,
primitive restart, depth bias, blend constants and line width. On a group change, it updates each affected
Vulkan command independently, including front and back stencil values and topology-dependent primitive restart.
The first draw in each command buffer records them all. The Vulkan replay test changes
discard between two otherwise identical indexed draws and checks the pixels read back.

### Banks and descriptors

For each job the replay keeps the last upload of graphics bank 0, each stage's texture-handle bank, and the
viewport correction block. An equal descriptor range and byte-for-byte equal source reuse the arena offset.
The original zero-filled tail is part of that range. Comparisons use ordinary CPU memory. Guest uniform ranges
still go through pool read tracking at every use. The end-of-run bank counters give requests, hits and upload
bytes avoided (including padding, before alignment between allocations).

The graphics pipeline stores the mask of vertex streams derived from its immutable key. Vertex binding
walks its set bits in order. Object motion identification uses the same mask. Buffer addresses, strides,
sizes and the default attribute binding still come from the current draw and device. The mask lives
outside the serialized key. It changes neither pipeline identity nor the warm cache.

Vertex buffers are resolved against the current pool on every draw. Within a command buffer, only slots whose
resolved buffer, offset, size or dynamic stride changed need rebinding. Consecutive changed slots share a call.
The default attribute buffer participates in the same comparison. The vertex counters compare the former
number of single-slot calls with the actual Vulkan calls recorded.

On 2026-12-14 (Windows 11, i9-11900K, RTX 5080, 621.47, Academy clay Free Play, working build on `954ee9d`),
one control and two changed runs used the player settings, split host reservations, 50 µs mutex polling,
2560×1440 and the developer overlay. Wait tracing and mirror-ahead were off. In the changed 126 s runs,
42.49 / 42.76 million vertex slot requests took 11.13 / 11.20 million Vulkan calls. Of 2.60 / 2.59 million
graphics bank requests, 2.51 / 2.50 million reused an upload, avoiding 692.5 / 692.6 MB of arena writes.
No graphics draw or compute dispatch was skipped. The corresponding 33 s match intervals were:

| Measure | Control | Changed 1 | Changed 2 |
|---|---:|---:|---:|
| CPU command recording, mean / p99 (ms) | 8.18 / 9.66 | 7.74 / 9.24 | 8.41 / 9.38 |
| Vulkan presented FPS, mean / reciprocal p99 | 59.98 / 57.18 | 59.96 / 55.21 | 59.98 / 56.02 |
| Presented intervals over 25 ms | 0 | 5 | 0 |

The calls and bytes saved repeated. This comparison did not demonstrate higher 1% lows. The GPU replay
self-test checks a changed vertex offset and range and renders three strips from the same graphics bank,
changing its source bytes for the last strip. Its pixel checks passed with pushed and allocated descriptor sets.

Within one command buffer, draws using the same graphics pipeline layout compare each resolved binding
with the last one sent. Pipelines sharing that layout use the same shader translations, binding order and
push-constant range. A new command buffer or different layout starts with a full set. Push sets receive
only changed entries. An ordinary set can stay bound if all entries
match; any change requires a complete new set. Buffer offsets and ranges, image views, samplers and layouts
participate in the comparison. Texture preparation, write accounting and observation still run for each draw.
Each stage can reuse its last upload of the same shader's inline constants within the job. The end-of-run
`graphics descriptors` line counts writes avoided and draws that reused a complete set.

On the 2026-12-14 Academy clay Free Play route (Windows 11, i9-11900K, RTX 5080, driver 621.47, working build
on `954ee9d`, 2560×1440, 100% scene scale, developer overlay), a complete 126 s run avoided 21,647,083 of
75,778,743 graphics descriptor writes (28.6%) and reused the whole set for 237,408 draws. The renderer
reported zero skipped graphics draws or compute dispatches. The 33 s match sample averaged 59.97 presented
FPS, with 56.24 FPS at the reciprocal 99th-percentile interval. The benchmark did not isolate a descriptor-only
FPS gain. The synthetic GPU replay also checks pixels in both halves of a draw split at a scissor change.
With ahead copies disabled, the complete run avoided 23,434,472 of 82,172,117 writes (28.5%). Its match
sample averaged 60.0 FPS, with 54.63 FPS at the reciprocal 99th-percentile interval, two intervals above
25 ms and no replaced or expired picture.

`vk_exec_bind.c` makes each draw's or dispatch's descriptor set: the constant banks the translated shader reads
(`sm86-interface.md`), storage buffers, textures and images. The banks the back end makes itself (the driver's banks
0 and 2, the shader's own constants in bank 1, which the front end keeps: `nvn-objects.md#programs`) are written at
record time into the job's banks arena
(device-local host-visible memory first: `vk-memory.md#upload-arenas`), with the values the replay state holds at that
command. The game's uniform buffers (bank 3 + k) and storage buffers (their `{address, size}` read from the driver
bank) are bound as ranges of their pool's buffer: the mirror when the binding only reads, the import when the shader
writes it (`vk-memory.md#mirrors`). A read-only range the device's offset alignment does not allow is copied into the
arena instead; a written one is skipped (logged).

On devices with `VK_KHR_push_descriptor`, layouts with at most `maxPushDescriptors` descriptors can record
their bindings directly in the command buffer. Other layouts allocate a set from the job's pool. Both paths
consume the same writes. Texture bindings update bank 2 at the console offsets below. Draws can read handles
directly from that bank. Graphics bank 0 is materialized on its first use within the draw.

### A draw that reads its own target

Some full-screen passes of the game sample the colour target they draw into, at the pixel they write (fragment shader
`06705a2f551c`, the light over a scene with a material that keeps what is there; it draws the blurred background of
menus). The console's GPU returns the pixel as it was before the draw. In Vulkan such a read is undefined: the target may
be compressed and other tiles of it are being written. `own_target` (`vk_exec_bind.c`) finds a sampled view that is
exactly a bound colour target's level and layer, closes the pass and copies the target (`vk_feedback.c`); the shader
samples the copy. The lights of a scene are 24 such draws in a row on the same target; without a barrier, a transfer or
a change of targets between them the console does not promise one the other's pixels, so they share the first one's copy.
Four images are kept, by size and format, and the run's end says how many copies were made. While the scene is
drawn at the upscaler's smaller size the copy is of that smaller target.

Not copied, and logged once per shader where it could matter: a view of several levels of which one is the target (the
environment cube's mip chain, where the shader names the level it reads), and depth that the draw also writes. Depth that
is only tested and sampled is a read on both sides, which Vulkan allows in the layout all images here are kept in
(GENERAL).

### Driver banks

What the console's driver keeps in bank 0 and bank 2, as this back end writes them (from the game's own driver's
code and measurements, `vk_exec_bind.c`):

| Bank | Bytes | Contents |
|---|---|---|
| 0, graphics | 0x110 + 16 k / 0x510 + 16 k | storage buffer k of the vertex / fragment stage: `{address, size}` |
| 0, graphics | 0x610, 0x644 | 2047.0 (measured); the base instance (read as `gl_BaseInstance`) |
| 0, compute | 4, 8, 12, then 0x10 on | group counts; push words, uniform and storage entries, then texture, separate texture, separate sampler and image handles, in the counts the control section gives |
| 1 | the shader's | its inline constants (control +0x3c size, +0x40 offset in the code) |
| 2, graphics | 0x20 + 8 k, 0x120 + 8 k, 0x168 + 8 k, 0x568 + 8 k | texture, image, separate texture and separate sampler handles of the stage |
| 3 + k | | the uniform buffer bound at slot k of the stage |

A texture handle is `texture id | sampler id << 20` into the pools of 32-byte descriptors the runtime writes.

### Render targets

A pass's attachments are the game's targets as views of their images, loaded and stored (`LOAD`/`STORE`), in the
`GENERAL` layout. The render area is the smallest of the targets; its layer count the smallest of theirs, so a
geometry shader can pick a layer (the shadow cascades of one array, `sm86-translator.md#viewport-mask-and-layer`). A
fragment program's output to a target that is not set is dropped, as on the console: the pipeline's module variant
demotes that output (`vk-pipelines.md#module-variants`). A 3D texture used as a target is made 2D-array compatible
and viewed one slice at a time.

### The per-view contract

The graphics method takes effect at back-end start. The [method and mode rows](#the-upscaler-row)
list the adapter-filtered choices. Unknown methods warn and use the default, `game`. The command-line
`copy` diagnostic performs a 1:1 copy with the current scene scale and FXAA setting.

| Input at evaluation | Meaning |
|---|---|
| Colour, depth and output | Borrowed Vulkan image, view, format, aspect, mip and array layer. Each has its own allocation extent and active rectangle in texels. The caller orders the last writer, evaluation in `GENERAL`, and the next reader. |
| Colour domain | Linear before post-processing or after tone mapping. The automatic copy reads the surviving FXAA output. The temporal providers use the linear scene before tone mapping. |
| Depth | The scene writer's compare operation, device viewport depth endpoints, clip convention and a separately declared near-at-zero, near-at-one or unconfirmed direction. A comparison alone cannot establish the projection. |
| History | A stable camera token and view family identify a history, even when writers reuse storage or swap execution order. The cut signal is continuous, first frame after cut, or unknown. A provider needing history requires an identified camera and a known cut signal. |
| Lifetime | Initialisation creates provider state. Evaluation carries the recording job's timeline value. A cut resets only that history before evaluation. Extent, format, domain, depth direction or clip convention changes require a matching instance with fresh history. Absent views retire after their last submission, subject to the one-slot reuse rule below. Stop releases the session. |

Providers declare accepted colour domains, history requirements and surface capabilities. A session holds up to eight
identified views. Copy uses one `vkCmdCopyImage` per view and borrows its destination. It accepts matching active
extents, RGBA8 or BGRA8 with their sRGB interpretations, or RGBA16F. It needs zero additional GPU bytes. Stored values
survive the transfer, including alpha. The existing present slots still own their images and fences.

**Preparing the first camera.** With `--vk-prewarm 1` and scene scale 100 %, the selected engine
can use a valid window extent during menus. [NGX](#ngx-abi) accepts the extent before or after probing.
After a successful probe, FSR and XeSS can start their ordinary camera worker on the first window
present before a supported scene arrives. They receive only the output size and the input size from
their own query. The game uses [linear colour, near at zero and an infinite far
plane](../game/rendering.md) with automatic exposure here. FSR requires the same far-plane mode.
A prepared context owns no scene image and receives no camera identity until an actual view passes
all checks. Only a completed successful creation with matching parameters is adopted. A mismatch,
failure or early arrival retires the prediction and starts ordinary demand creation. An unused
prediction retires at shutdown. A first dispatch always resets the history.

**Brief changes of size.** Under the same prewarming policy, a session can retain one window-sized
scene context for at most 60 presents. This covers the observed 0.60-second cutaway to a smaller
viewport and uses some extra vendor memory during the cutaway. The session holds no borrowed image.
Only a previously evaluated context is eligible. The last submitted work must have completed before
reuse. The camera, family, provider, allocation and active extents, formats, depth, exposure, clip
convention and any required projection mode have to match. The next dispatch forces a reset, even for
a continuous camera. No frame waits for a retained instance. Expiry, incompatible return or shutdown
retires it with the original fence. `gfx-vk-view-history` covers these cases, while `gfx-vk-fsr` and
`gfx-vk-xess` exercise predicted creation, retry and disposal. See the
[practice measurements](../../research/rendering-performance-20261217.md#camera-preparation-and-return).

### Temporal inputs

A provider declares the inputs it consumes. `vk_view_missing` returns one bit for each missing requirement before
the session creates a history. The scene producer supplies a complete current-to-previous motion field including
object motion, its signed conversion factors to render pixels, the applied projection jitter in pixels, confirmed
depth direction, camera identity and cut. Exposure is an explicitly selected automatic calculation or a 1×1 linear
exposure image, with the pre-exposure multiplier used by the renderer. A zero jitter is valid when declared known.
The producer must explicitly identify the colour domain. A temporal output needs a writable storage view. The producer orders accesses to the borrowed subresources and
provides a submission number for retirement. It can query the provider's input size for a given output rectangle.
The stage-3 recogniser (`#recognising-a-view`) establishes none of the motion, jitter, exposure or camera inputs.
The scene producer below establishes the camera, the jitter, the depth facts and the cut of the 3D scene view.

### The scene producer

The live temporal path enables `vk_scene.c` when a provider is selected. GTAO can also observe the
camera without enabling jitter or reconstruction. The replay thread updates observation at presentation
when this setting changes. With no provider, GTAO or diagnostics the hooks reduce to a flag check.
`--temporal-inputs camera` recognises the scene and checks the
camera without changing the picture when no provider is selected. Development views `vectors`, `objects`, `depth`
and `light` publish diagnostic images before the game's post-processing. Keep these out of the settings file.

**The view.** The tone mapper's linear R11G11B10 input and its last depth-attached writer identify the scene
lighting (L) and depth (S) for the next frame. Some courts blend a final layer of light over L without S
attached. The producer retains the association on the same linear view for the observed RGB equation
`src + dst * srcAlpha`. A different view, a copy or a replacement blend drops it. The association lasts only
within that frame and retirement clears it. A fallback follows the FXAA composite to its input's last writer
and requires exactly one depth-attached R11G11B10 source. Ambiguous chains, a retired dependency or a missing
frame invalidate the learned pair. An unrelated texture retirement keeps the current view. The composite also
closes the detection window, excluding the character previews drawn over that background.

| Point | Rule |
|---|---|
| Clear | A clear of S before the view opens gives the clear value the camera's depth needs. |
| Open | The first draw with S attached and depth test and write on. Its device viewport 0 is the view's rectangle (whole pixels inside the target, either height sign) and keeps its signed height, the host's sign after the window-origin flip (`#window-origin`). |
| Inside | Draws with S attached. The first one with L as a colour target gives L's view. |
| End | Before the first draw or dispatch without S that samples L: the first post-processing read. The view is evaluated there, in the same recording, before that read. The game's own copy of the colour is not that read (`#the-copy-inside-the-view`). |
| Abandoned | The composite, the present or a retired texture before the end: no evaluation this frame. Retiring either scene attachment also invalidates the learned pair. A reduced view ended by a retired texture stops standing in for the game's images: when the retired one is among them it just stops (they are being destroyed); otherwise its colour and depth go back to the game's images at the next draw or dispatch, as the early composite's fallback does (`vk_scene_retired`, `restore`; since 2026-12-20: before, later scene draws went on into the reduced images and the composite read only the clear). |

Everything else (shadows, auxiliary passes, the HUD and the 3D inset drawn later on S, menus) is outside the view.

#### Split screen

The game draws the players' views one after another in the same frame, each from start to end: scene, post-processing
and its own composite into its part of the window. All of them use the same scene images, S and L. Until 2026-12-30 the
producer took the first view only, and the composites of the others left FXAA out as well, because the frame counted
as resolved: every view but the first had no anti-aliasing at all.

Now a view that ended is followed by another when S is cleared again and a draw binds S and L after it
(`another_view`). Everything a view carries from one frame to the next is kept per view, by its order in the frame
(`SCENE_VIEWS`, 4): camera, cut, jitter phase, the upscaler's context, the render-size images (`vk_scene_gpu.c`), the
objects' previous positions (`vk_objects.c`) and DLSS 5's model (`vk_neural.c`). The composite leaves the game's
anti-aliasing out only when the view it shows was evaluated (`vk_scene_resolved`); filters over the whole window wait for every
view (`vk_scene_present_resolved`). The memory of the views after the first is released once they are not drawn for
`VK_VIEW_KEEP_FRAMES` pictures.

Seen with two players side by side. Three and four players: not tested.

#### The copy inside the view

For a few frames after a hit the game copies the lit colour to a half-size image and then draws the hit's
effects, still with S and L. That copy reads L without S, so it used to end the view: the effects after it were
drawn at the output size, without jitter, over the upscaler's result. In two frames of a rally these were 14 and 4
draws a view. Its fragment program does nothing but average the colour, and in about 50 traced frames no other program
read L before more scene draws, so `vk_shader.c` marks that program (`scene_copy`) by its hash and the view goes on.
If an update of the game changes the program, the view ends at the copy as it did before. Seen after the change in three frames of
a hit with DLAA: every view evaluated once, the effects right.

#### The reactive mask

No upscaler gets a mask of the transparent surfaces. Measured on 2026-12-30 with FSR 3.1.6 at Performance: the colour was kept
before the view's first transparent draw and AMD's own pass made the mask from the difference (tone-mapped, threshold 0.2,
value 0.9). It marked the sparks on the racket, and the whole net too, because the game blends the net into L like any
other transparent surface. Marked, the net follows the current frame alone: while the camera stood still at the serve, its
pixels changed by 16 to 25 (mean of 255) between pictures, against 2 to 4 without the mask, and the wall seen above it by
1 to 2 against 0.2. The code was taken out again. A right mask needs each effect's own coverage and the net left out by
something the game itself says about the surface, and no such mark was found.

For DLSS, NVIDIA's guide (section 3.15) says the bias mask was not made for the current models and should not be used with
them. XeSS could not be run here.

#### The jitter's sign and the exposure

Checked in the same scene on 2026-12-30, DLSS Performance. With the sign of the offset given to DLSS turned round, the
detail of the wall behind the net fell from 22 to 15 (mean step between neighbouring pixels) and that of the grass from 17.3 to
16.1, so the sign in use is the right one. The camera block's exposure (c5 + 0x3F0) held one value, 2.14, in all 1,984 views of the
match. It is not passed as pre-exposure: that is only for a factor the tone mapper divides out again, which was not
found, and automatic exposure stays.

#### The scene camera

The camera is the VS c5 block (up to 0x400 bytes) of the first draw inside the view that tests and writes depth and
whose position reads c5's first 64 bytes, copied from guest memory when the draw is recorded. The court's first depth
writer is the crowd, whose position reads c13 and whose bound c5 is usually orthographic, so the rule names the
program's position inputs (`vk_position_inputs`), not the first draw ([court camera block](../game/rendering.md#court-camera-block)).
`camera_decode` reads it with the draw's depth facts: the compare operation of its depth state, the clear of S, the
device viewport's depth range and the clip convention of the pipeline (`depth_minus_one`). A view without a camera
has no evaluation, and the next frame no jitter. The reasons, counted at the end of the run:

| Reason | Meaning |
|---|---|
| no c5 writer | no draw of the view tested and wrote depth with its position from c5's first 64 bytes |
| no depth clear | S was not cleared before the view opened (no evidence of the far value) |
| unreadable c5 block | less than 0x170 bytes of the bound c5 could be read |
| not a perspective camera | `camera_decode` refused the block (`#camera-mathematics`) |
| viewport not whole pixels inside the target, scene colour never targeted | the view's surfaces are not usable |

#### Scene jitter

Jitter exists only for a consumer: the upscaler set to a provider that evaluates the scene, or one of the four `--temporal-inputs` image diagnostics.
A frame can be jittered after a consumer took the frame before and its depth was cleared. A known cut on
the first draw cancels jitter. The phase (`camera_jitter`, Halton 2,3, 16 phases at 1:1)
moves on only after a taken frame and starts again at a cut. The offset is added to the origin of every device
viewport of a jittered draw, after the viewport is computed for that draw, so nothing else sees it.

Inside the view every draw is jittered except a screen-space one: a vertex program alone (no geometry or tessellation
stage) whose position reads no resource and no projective matrix, a 64-byte window on a 16-byte step inside a bank's
read interval (the first 1 KiB of the bound range for an indexed read) whose fourth row is not (0, 0, 0, 1). The
court's lighting rectangles (position from c10's second vector) and full-screen passes (position from the vertex index)
are screen-space: jittering them would move the lighting against the G-buffer it reads. A program whose position could
not be analysed, a geometry stage (the grass) and every camera-projected draw are jittered. Draws outside the view
(shadows, HUD, the inset, menus) never are. The end of the run counts each class, and the camera-projected draws whose
matrices are not the camera's view-projection.

#### Scene cuts and history

A view's history is keyed by a camera token made of its family and index (`VIEW_SCENE`, 0), never an image. The
evaluation gets `VIEW_FIRST_AFTER_CUT` when `camera_cut` finds a jump against the previous frame's camera (or there is
none), when the scene surfaces changed, or when the consumer did not take the frame before; then the previous camera is
not used (zero vectors) and the phase starts again. Each view of split screen has its own token and history
(`#split-screen`). Camera motion is tested on unjittered poses.
The decision used when selecting the jitter and the one used for reprojection share the same rule.
An already jittered pass keeps its offset if the camera is discovered after its first draw.

#### The history behind the menu

With the settings menu open the game is out of focus: it draws black and its match stands still (`ui.md#pause`). A
present without a view normally ends the history, so closing the menu used to start DLSS, FSR and XeSS again from one
picture, and the fine detail took about two seconds to come back. Out of focus, and for 60 presents after the focus
returns or until the first view, `vk_scene_history_held` keeps the last camera, the scene surfaces and the provider's
context (`ViewSession.held`). The first view after it passes the same tests as any other: a camera that moved, other
surfaces, another size or a setting changed in the menu still start a new history. The context's memory stays in use
while the menu is open, as it is in play. The first picture back is shown without the provider, because the composite
chain is learned from the picture before.

Measured on 2026-12-23 (court of the tutorial, 2560 x 1440 at native size, 60 fps, RTX 5080; mean absolute Laplacian
of a patch of near grass; before the menu, about 0.2 s after closing, 1 s, 2 s): DLSS 34, 30, 33, 34 before the change
and 34, 34, 34, 34 after it; FSR 43, 32, 41, 43 before and 43, 43, 43, 43 after. With the upscaler off it is 48 in every
picture. XeSS shares the path and was not run.

#### Rendering at the requested resolution

`vk_scale.c` accepts the known four colour attachments, a cleared depth target, a decoded scene camera and a
full, single-sampled viewport. A size query returns the render extent for this output. An unjittered first frame
seeds the history from a full-size scene. When the previous frame was accepted, the renderer substitutes
render-size colour and depth images, sampled aliases, viewports and scissors. It patches the matching reciprocal
dimensions in private constant-bank copies. Guest memory and the post-process viewport keep their original sizes.

`vk_scene_gpu.c` converts the linear lighting into RGBA16F, normalises the depth into a sampled D32F image
and computes current-to-previous pixel motion in RG16F. The producer supplies the decoded depth convention,
a unit motion scale, automatic exposure and unit pre-exposure. A successful dispatch publishes to L using a
compatible attachment view before post-processing. A reduced scene whose resolve fails restores colour
spatially and restores depth before the first reader. Rebind the reader after either path. The HUD, menus
and final SDR transfer stay at the game's output resolution.

A reduced view begins at its first draw, which in a stadium is the crowd, before any draw that reads c5. It is taken
without a camera then, as at native size, and goes back to the game's size if none comes (`vk_scale_compatible`,
`vk_scene_evaluate`). Until 2026-12-22 it was refused, so every quality below native did nothing wherever the crowd
is drawn first: 1 of 1,137 views evaluated on the tournament route with DLSS Quality, 1,197 after the change.

Depth goes back to the game's size by a blit of the depth and stencil aspects (`vk_scale_finish`), which needs
`BLIT_SRC` and `BLIT_DST` on the depth format: optional in Vulkan. The capability table's `depth-blit` row
(`vk-caps.md`) says at the start whether this device has it; without it every quality below native gives the game's
own scene at the output size, without the upscaler's jitter (native is unaffected), and the log says so once. A shader pass that writes the depth (and the stencil, through
`VK_EXT_shader_stencil_export` or one pass per bit) would remove that limit; it is not written, and no driver
without the feature was found or run (review of 2026-12-20, finding 4).

The monitor reads the most recent successful pair of render and output dimensions. Frames without a temporal
result use the stock path. Its filters are suppressed on evaluated scenes so FXAA or SMAA cannot soften the
temporal result again.

### Texture detail in the reduced view

The GPU picks a texture's mip level from the size of a pixel, so a view drawn at 1707x960 reads the levels of 960p and
no upscaler can bring back what they lack. `vk_scale_texture_bias` lowers the level by log2(render / output width) for
the draws into the reduced view, on colour textures with mipmaps; `vk_sampler` adds it to the sampler state's own
bias and keeps one VkSampler per value. Outside the reduced view, and at native quality, it is 0.

Measured on the same patch of near grass at 2560x1440 (mean absolute Laplacian; 47.7 without any filter), 2026-12-23:

| Quality | Without the bias | log2(ratio) | log2(ratio) - 1 |
|---|---|---|---|
| DLSS native (DLAA) | 34.2 | - | - |
| DLSS Quality | 13.0 | 33.5 | 56.5 |
| DLSS Performance | 10.5 | 30.8 | 48.0 |
| FSR native | 43.7 | - | - |
| FSR Quality | 14.1 | 31.1 | 40.5 |
| FSR Performance | 9.6 | 21.4 | 25.8 |

NVIDIA and AMD recommend log2(ratio) - 1; NVIDIA's guide (3.5) gives log2(ratio) as the upper limit and asks for the
clarity of the native picture. The extra level drew a grid pattern into this game's grass and doubled its flicker, so
the runtime uses log2(ratio).

### Camera mathematics

The renderer-independent functions in `runtime/gfx/temporal` describe static geometry and sky for one active view.
The scene producer (`#the-scene-producer`) calls the decode, phase, jitter and cut functions.

**Camera.** Supply the unjittered, record-time c5 bytes from a scene writer *whose position depends on c5*,
the covering clear, compare operation, viewport depth endpoints and clip convention. The grass match has a c13
writer first. The measured byte offsets and the draw selection are in
[the court camera census](../game/rendering.md#court-camera-block).

`camera_decode` loads little-endian binary32 rows into doubles. It checks that the view axes form a right-handed
orthonormal basis and that the stored VP matches projection times view. It accepts rectilinear perspective including
an off-centre frustum. A missing perspective row, inconsistent depth evidence, non-finite used word, singular
matrix or infinity-norm condition number of at least 10 billion fails the decode. The reciprocal-condition floor
leaves about six decimal digits in double before narrowing to shader floats. With view distance `t = -z`,
clip depth after division is `-P22 + P23/t`. Solving at the near and far clip endpoints gives the distances. An
exact zero denominator at the far endpoint means infinity. The angles of the top and bottom rays give vertical FOV
in radians. LESS/LEQUAL with a clear at or beyond the high device-depth endpoint must agree with the matrix's
near-to-far order. GREATER/GEQUAL uses the low endpoint. Map the result to `ViewInput` in `gfx/vk/vk_view.h` using
`VIEW_NEAR_AT_ZERO` or `VIEW_NEAR_AT_ONE`, and `VIEW_FINITE_FAR` or `VIEW_INFINITE_FAR`. World scale in metres
and elapsed frame time require independent evidence.

**Motion.** `camera_reprojection` composes previous VP times inverse current VP in double using a pivoted inverse.
Its shader ABI is seven consecutive float4 rows (112 bytes). Four encode the geometry transform. Three encode
previous clip X, Y and W for a direction obtained by inverse-projecting the current ray. A direction has homogeneous
world W zero, so the clear pixel has no translation even with a finite far plane. Rotation and a changed lens
still affect that ray. Equal cameras produce exact identity.

Bind the view's sampled depth aspect at binding 0, a scene-sized RG16F storage output at 1, and the rows as a
uniform buffer at 2, all in set 0. The push constants give the depth image's active top-left pixel, viewport width
and signed height, current jitter in render pixels, depth range, clear and clip mode. Dispatch 8 by 8 workgroups
rounded up over the active extent. Check storage-image format support and the module's extended-storage-formats
feature before dispatch. The worktree includes the source and offline-compiled word array. The GPU dispatch and
vendor coverage await integration.

**Requirements on the integration (a wrong one gives ghosting that looks like a quality problem).**
Device depth is converted to clip Z as `z = (d - min)/(max - min)`, then `2z - 1` for a -w..w clip range, `z` for 0..w.
The driver applies the -1..1 convention through `VK_EXT_depth_clip_control` or the last stage
[converts clip depth](vk-caps.md#clip-depth) before the viewport transform. Both store the same window-depth
convention, so the camera keeps the original projection and the viewport range stays `min..max`.
`signed_height` is the host viewport's
height with its sign as recorded after the window-origin flip: negative means NDC +Y is the image's top row (the grass
match's viewport zero). Pass the same sign to `camera_motion`, `camera_jitter` and the shader.

The reference takes view-local pixel centres after subtracting the current viewport jitter. The shader makes that
subtraction itself before reconstructing clip coordinates. Both convert device depth through the viewport range
and clip mode, then return previous minus current in render pixels, +X right, +Y down. No previous jitter enters
the vector. Scale is (1, 1). A pixel behind the previous eye or outside finite RG16F vector range receives zero.
The CPU reference returns failure there. Add object motion before declaring `VIEW_CURRENT_TO_PREVIOUS` complete.

**Jitter.** Phase zero uses Halton index one, bases 2 and 3, each centred by subtracting 0.5. The fallback cycle
is `max(16, ceil(8 * (output_width / scene_width)^2))`, giving 16, 18, 32 and 72 phases at 1x, 1.5x, 2x and 3x.
A nonzero provider count takes precedence. Add the render-pixel offset to the device viewport origin and pass the
same offset through `ViewInput.jitter`. In clip space, add `w * (2*jx/width, 2*jy/signed_height)` to XY. The court
uses a negative viewport height, so a positive pixel Y moves geometry down.

Conventions and their sources, checked on 2026-12-12 against the documents themselves (the DLSS guide dated 31 March
2026, the FSR 3 upscaler manual page):

| Convention | Source |
|---|---|
| Motion vector = previous position minus current ("current location + vector = previous location") | Confirmed against NVIDIA *DLSS Programming Guide* section 3.6; AMD *FidelityFX Super Resolution 3 – Upscaler* (motion vectors: current to previous, its example is `previous.xy/w - current.xy/w`) |
| Units: pixels at render resolution, origin upper left, so +X right and +Y down | Confirmed against the DLSS guide, section 3.6.1 (items 1 and 2); FSR: scale `renderWidth`, `renderHeight` for NDC input |
| Vectors carry no jitter | Confirmed against the DLSS guide, section 3.7.3 (jitter reported separately), and FSR (“should not have jitter applied” without the cancellation flag) |
| Jitter offset in render pixels, within ±0.5, same axes as the vectors, 0 meaning none | Confirmed against the DLSS guide, section 3.7.3 (items 1, 2 and 4) |
| Clip offset `+w*(2*jx/width, -2*jy/height)` for an upward NDC Y, so a positive pixel offset shifts geometry right and down | Confirmed against the FSR page, “Camera jitter” (`jitterX = 2 jx / renderWidth`, `jitterY = -2 jy / renderHeight`). The DLSS guide shows only a projection-matrix example in its own matrix convention (section 3.7.2); the direction of a positive offset is not verified against the DLSS document |
| Halton (2,3) and the phase count 8 × ratio² | DLSS guide sections 3.7.1 and 3.7.1.1 (table: 18, 32 and 72 phases at 1.5, 2 and 3; 8 at 1.0). The floor of 16 at 1.0 is this project's choice, not a document's |

The FSR page was read through a summarising fetch; its formulas were reported verbatim but the page was not read in
full. Live SDK accumulation with this producer is unverified.
[NVIDIA guide](https://github.com/NVIDIA/DLSS/blob/main/doc/DLSS_Programming_Guide_Release.pdf)
and [AMD manual](https://gpuopen.com/manuals/fidelityfx_sdk/techniques/super-resolution-upscaler/#camera-jitter).

**History.** The caller keeps the last evaluated camera and phase per stable view. Pass a null camera for a gap
or failed decode, and signal a change to any active/allocation size or format. A provider change invalidates its
previous camera. On a cut set `VIEW_FIRST_AFTER_CUT`, emit zero motion and restart the phase. Without a camera also
suppress jitter. Advance phase only after evaluation. On a continuous pair use `VIEW_CONTINUOUS`.

| Cut when any test passes | Threshold and basis |
|---|---|
| Eye displacement | More than 10 times the smaller near distance, about 1 world unit on this route. The near plane supplies a scale available in both cameras. This exceeds two steps of the largest smooth displacement (0.1675 per step). |
| Rotation, including roll | More than 1 degree from the trace of the relative rotation unless the turn continues as described below. Always reset above 5 degrees. |
| Vertical FOV | More than 0.25 degrees unless a zoom continues as described below. Always reset above 1.5 degrees. |
| Projection | A coefficient changes by more than 4% of `max(1, abs(previous coefficient))`, or either finite plane by more than 4% of the smaller distance. A change of clip convention, device depth order/range or finite/infinite far mode resets immediately. |

Of 119 steps in the grass match, median/p95/maximum eye deltas were 0.00965/0.15042/6.59814 world units.
Rotation was 0/0.00527/12.41784 degrees. FOV was 0/0/3.00001 degrees and the largest normalized projection delta
was 12.465%. The first frame and three transitions reset: frame 6373, and the two consecutive frames 6405 and 6406.
They moved the eye by 6.598, 0.461 and 4.045 units and rotated it by 12.418, 1.498 and 10.953 degrees, respectively.
Their FOV steps were 3.000, 0.360 and 2.640 degrees. The remaining 116 pairs stayed continuous.

Frame 6373 is a one-frame jump (eye, rotation, FOV and projection all at once) followed by ordinary tiny deltas: a hard
camera cut, such as the switch between serve and point cameras. Frames 6405–6406 are a two-step change that ends in a
held camera (all deltas exactly zero from 6407): a camera transition, not plain motion. Over the 116 unflagged pairs
the largest values were 0.1675 world units, 0.00539 degrees, FOV 0 and projection 0, so the margins are 6 times (eye;
3 times for a 30 fps double step) and 185 times (rotation) against the thresholds, and unbounded for FOV and
projection, which never moved. The weakest flagged step, 6405, passes on rotation (1.5 times the threshold, 280 times
the largest smooth step) and FOV (1.4 times), not on eye distance. No threshold flagged plain motion in this capture.
A separate Free Play entrance contains a smooth 41-frame turn, peaking at 4.37 degrees per
frame. An isolated displacement still uses the thresholds above. To recognise sustained motion, the
producer retains the preceding unjittered pose as well. The preceding and current changes of the camera
basis must differ in Euclidean norm by at most half the smaller change for an above-threshold rotation.
The corresponding signed differences in FOV have the same test for a zoom. If both are above threshold,
both must pass. The change in eye velocity must also be at most half the larger of the near scale and
the shorter eye step. The eye limit, projection and depth guards apply independently. A turn over
5 degrees or a zoom over 1.5 degrees always resets. No extra pose is used across missing views, a
changed attachment or a failed evaluation. See the
[entrance and point results](../../research/rendering-performance-20261217.md#camera-movement-during-player-entrances).

**Verification.** Build with `uv run python tools/build/build.py --no-game`. Run `--selftest=gfx-camera-decode`,
`gfx-camera-motion`, `gfx-camera-depth-motion`, `gfx-camera-world-points`, `gfx-camera-jitter` and `gfx-camera-cuts` on
the self-test executable. These use synthetic cameras only. `gfx-camera-world-points` projects world points through each
camera's own VP bytes (near 0.1, infinite far, both clip ranges, a negative-height viewport) and requires the module to
return previous minus current, including a hand-computed 100 pixel pan. They check analytic pan, roll, zoom and dolly within 0.01 render pixel through
3840×2160, exact stationary vectors, finite-far sky, reversed depth, both clip ranges, signed viewports,
phase values and slow double-step pans. Offline sampling of the 119 captured pairs at two geometry pixels and one
sky pixel per pair differed from an independent double reference by at most 0.000872 and 0.000102 pixels,
respectively, before RG16F rounding. Shader compilation and validation commands are in the
[module README](../../../runtime/gfx/temporal/README.md).

### Temporal census

**What it records.** Advanced → Diagnostics → **Trace from frame** (`--vk-temporal-facts N`, restart) starts on
present-numbered frame N and records `--vk-temporal-frames` frames (default 600, about ten seconds at 60 fps),
then writes the footer, closes the file and stops all work; at the end of a shorter run the footer comes at
shutdown. Zero is the default and means off. To see two intervals of one route, run twice. The Vulkan replay
thread writes `<run>-temporal-facts.tsv` beside its log. A console draw consumes the current bindings, viewport
and depth state. The PC records those inputs while building the existing command buffer. It issues no GPU
commands for the census. Each replay hook tests one flag before doing any diagnostic work: off, nothing is
locked, allocated or called.

**Cost when on.** Replay thread only, synchronous, in the recorder's own time and with no lock: a draw row of
about 250 bytes, then for each depth-attached draw up to four `bank` rows (c5, c6, c7 and c13). A bank is copied
only when its bound range is at most 8 KiB (`MAX_BANK_BYTES`); a larger one reads `unknown`. A repeat of the
previous literal in the frame is a short `@D` reference, so the c5 camera block (0x400 bytes, 2 KiB of hex)
is written about once per frame; c6 and c7 are written in hex only in the first 32 frames. Writes go through a
1 MiB stdio buffer and each `present` flushes: one write of the frame's rows. Expect on the order of 0.3 to
0.6 MB per frame with about 1,000 draws, so 600 frames are below 400 MB; a 115 s run (about 6,900 frames) would
be several GB, which is why the count is capped (estimate, not yet measured on the game).

**File format.** The reader accepts all three UTF-8 TSV headers. The two older versions recorded the path-exact slice only. Empty cells are inapplicable. A frame has one `draw` row
per successfully recorded NVN draw command, including each indirect command once. A `bank` row belongs to the
preceding draw. A `clear` row records an effective depth clear. Each `present` seals and flushes a frame, including
an empty one. Normal shutdown writes `end`. Keep the TSV private in the run log folder. It contains guest bytes.

| Columns | Meaning |
|---|---|
| `event frame pass draw` | Event, one-based frame, Vulkan rendering-pass serial, one-based NVN draw ordinal in the frame. Present records the draw count. |
| `rect scissor colors color_fmt depth depth_fmt extent` | Signed Vulkan viewport(s) and scissor(s), in device pixels. Multiple rectangles are separated by a vertical bar. Each colour slot gives its NVN view ID and run-local texture/mip/layer identity. Formats are Vulkan numbers. Depth is the bound NVN view ID. Extent gives common width, height and layers. A present puts the window view ID in `colors` and its requested crop in `rect`. |
| `test write compare clear range clip blend` | Depth test and write enables, Vulkan compare operation, clear value, viewport depth endpoints, clip convention and blend-enable mask for colour outputs with writable channels. Clear rows give the affected rectangle and layer interval. The report associates a clear with a draw only where the latest overlapping clear on its depth view covers the active region. |
| `program vs fs last_stage composite` | Run-local program ID, vertex and fragment shader keys, last pre-raster stage and the existing FXAA compositor identification. |
| `vs_banks` | Hex mask of uniform/word banks declared in the vertex interface, including banks used by other outputs. |
| `position_banks attributes builtins` | Hex masks of constant banks, generic input locations and built-ins reaching the vertex Position stores. Built-in bits 0–4 denote VertexIndex, InstanceIndex, BaseVertex, BaseInstance and DrawIndex. Zero is a resolved empty set. An unresolved slice reads `unknown`. A later geometry or tessellation stage leaves the final motion class unknown. |
| `position_reason` | On draw rows, `ok` for a resolved vertex Position or the blocker described below. The report identifies a reason missing from the original header as `unrecorded`. |
| `position_ranges` | Comma-separated bank byte intervals. `c5=32..48` covers bytes 32 through 47 inclusive. One interval encloses all fixed reads from a bank, including gaps. `c7=*` covers the whole bank. A known empty set has an empty cell. |
| `position_resources` | Hexadecimal mask of vertex descriptor bindings (bits 0–63) for sampled textures, images or other external buffers that may feed Position. Bank descriptors are represented in `position_banks`. |
| `position_exact_banks position_exact_attributes position_exact_builtins position_exact_reason` | The previous lane-by-lane slice's three masks and its own success or failure reason. These masks can be smaller than the possible inputs. |
| `geometry vb ib sampled` | NVN mode, vertex/index count, instance count and direct/indirect form. For a clear, geometry holds first layer and layer count. Used vertex streams with GPU addresses, index address, and resolved sampled texture/mip/base-layer identities follow. These IDs compare within this run. |
| `bank address size bytes` | Stage and bank, hexadecimal guest GPU address, decimal bound byte size and a record-time host snapshot in memory byte order. `@D` reuses this bank's literal from draw D of the same frame. An unavailable snapshot is `unknown`. A dash denotes metadata-only capture. |

On depth-attached draws the writer takes the bound VS c5 camera candidate. It also takes bound c6 and c7, and c13 when the
position slice reads it or is unresolved. C5 and c13 keep bytes throughout the capture. C6 and c7 keep bytes in
the first 32 frames and addresses and sizes thereafter. A fragment program binding c5 contributes its first word,
including on the last writer sampled by the compositor. Snapshots follow the complete declared range across mapped guest pages.
Use the CPU snapshot to test what was in a block at record time. A GPU write ordered ahead of a draw may change
what the shader ultimately reads.

**Reading a route.** Select an interval whose screen was identified in the route or a matched local screenshot.

```
uv run python tools/gfx/temporal_facts.py <run>-temporal-facts.tsv --family tournament-serve --frames 5500:5531
```

The summary groups by pass kind, ordered colour formats, depth format and extent (including layers).
Draws/frame divides by all selected presents, including frames without that family. The position distribution
counts the actual VS masks. The unknown percentage uses the family's draws. Use `--details` for camera,
motion and history candidates. History still compares individual viewports and scissors.
The marked FXAA draw and the last colour-only writer it samples form the composite. Earlier colour draws that
share depth with a writer feeding that source form the main scene. Later writes to the composite surface or
present view form the UI family, including depth-tested insets. Surface identities allow the present view to
have a different format from the FXAA target. The court's 1024-square D24 depth-only maps (one or four layers)
form the shadow-cascade family. Other depth-only, auxiliary depth and auxiliary colour passes stay separate.
These labels describe observed topology. Supply `--family` to name the screen after identifying the interval.
Use `--unknown` to rank unresolved VS draws by family, NVN program, program/vertex key, vertex key,
declared VS banks, position attributes, last pre-raster stage and analysis reason. Each program/vertex row includes its banks,
attributes and reason so the next capture can identify which shader to inspect. The 90% row gives the minimum
number of NVN programs and the draws they cover. The recorded-range count tests for coincident oversize VS snapshots.
Use a simultaneous one-frame `--vk-trace` and `frame_passes.py` when transfers, aliases or several writers
could change the source. Compare bloom, tone-map and window rectangles before selecting an integration point.

The analysis reads the translated vertex entry before viewport correction. It builds a dependency graph for the
entry and each function it calls, then follows edges backwards from every possible Position store. Visiting a node
once computes the fixed point even when a phi, memory store or call refers back to an earlier node.

- An SSA result includes all data operands, including every input to a phi. Literal shuffle lanes, image operand
  flags and block labels are decoded separately from IDs. Vector operations conservatively include all input lanes.
- In a forward selection where every edge leads towards the merge, definitions in the arms and phis at the
  merge include the selector. For loops, early exits and other control flow, all stores, definitions and returns
  in the function include the selector. A callee inherits the conditions at each call site. This keeps the choice
  between precomputed values and can widen results around loops or early exits.
- Loads from Function, Private or Output storage include all stores to the root variable and its initializer.
  Access chains and pointer copies keep the root and index dependencies. A pointer with several possible targets
  includes candidate variables in its storage class. Function locals can belong to the current invocation or
  one of its transitive callers. Locals in a sibling call have a different lifetime. A direct store to a different
  varying contributes no Position edge.
- Calls include every argument and every possible return. Formal parameters collect arguments from all call sites.
  Sharing a helper's graph between calls can widen its result. Uncalled functions contribute no stores.
- A bank read includes the bank and the subscript's inputs. Constant struct offsets, array and matrix strides,
  row/column order and the loaded type give a byte interval. A computed subscript or unproved layout requires the whole bank. A sampled
  value includes the binding, coordinates and extra image operands such as explicit LOD. External writes whose
  aliases cannot be bounded leave a reason.

These are possible inputs across defined executions. A resolved set can include overwritten stores and unused
lanes. The analysis does not establish that the shader writes a defined value on every path. The exact evaluator
still follows one path, individual lanes, direct pointer copies and pure single-block scalar/vector helpers.
Use `--positions` for draw counts per program and vertex key, ranges, binding mask, exact masks and the mask of
extra possible banks. In this report older files populate the exact columns and show `unrecorded` for possible
inputs. The original summary and `--unknown` use the recorded masks in all versions.

| Position reason | Meaning |
|---|---|
| `ok` | The interface inputs are known, including a possible empty set. |
| `no-module`, `invalid-module`, `allocation` | Missing words, an invalid module structure or operand, or insufficient analysis memory. |
| `entry-point`, `function-call` | No single identified vertex entry, or a call with unrecognised target, parameters or result. The exact pass also requires a read-only leaf. |
| `loop`, `branch`, `phi` | The exact pass encountered control flow outside its single path. |
| `pointer`, `dynamic-index`, `memory` | Unresolved pointer or memory effect, including memory without an identified writer. The exact pass can also refuse a variable read or index. |
| `resource` | The input or descriptor cannot be mapped to the recorded vertex interface. |
| `unsupported-value`, `incomplete-position` | An unmodelled value or possible side effect, or missing Position writes. |

The detailed report counts distinct vertex keys for each position input signature.
C7, c6 and c13 are **candidates** for skinning, placement and a separate camera. The corresponding fractions use
all draws in the row as denominator. Compare the candidate counts with program keys and scene evidence before
assigning an object role. Single-instance triangle commands with a bank-free vertex interface and position of 3, 4 or 6 vertices are full-screen
candidates. Blend-enabled draws without effective depth writes are transparency candidates. Coverage and CPU vertex
animation need an independent check. The raw draw row provides the geometry and render state for that check.

A VP candidate needs a position read from the bank and a finite, nonsingular row-major matrix with a spatial W row
at offset zero. Separate view and projection matrices remain unknown. Confirm the combined matrix by reprojection
during a pan. For previous-frame candidates the report compares changed 64-byte slots at aligned offsets in
consecutive frames. The first solid draw in the view and pass family supplies c5. The buffer/program/ordinal match supplies
object banks. A match is evidence to check across a moving sequence, and a stationary or missing comparison stays
unknown. For object identity, compare the repeat counts for the tuple of used vertex streams, index address,
program and ordinal with unique c6/c7 address tuples in the same view and pass family on the previous frame. The report counts
address collisions separately. Repeated addresses alone cannot prove that a reused allocation holds the same object.

**Verification and limits.** `--selftest=gfx-vk-temporal-facts` exercises the writer and position analysis.
`uv run python -m unittest tests.test_temporal_facts` checks a synthetic frame pair and the offline report.
Use the seven-frame `gfx-vk-view-replay` fixture with the flag at 0 and 1 to compare presented pixels. Game route
predictions and family coverage are in [Rendering](../game/rendering.md#temporal-census-by-screen-family).
Multi-viewport commands keep every rectangle in one row because replay cannot attribute individual primitives to
one viewport. Missing host bytes, an unresolved pass chain and unknown input slices require further investigation.
The reader rejects a missing footer and reports any partial final frame omitted at normal shutdown.

**Code.** `runtime/gfx/vk/vk_temporal.c/.h` owns the file, copied banks, frame boundaries and shader cache.
`vk_position_module.c` reads the interface and layouts, `vk_position_inputs.c` follows possible dependencies, and
`vk_position_exact.c` follows the original single-path slice. Hooks are in `vk_backend.c`, `vk_exec_draw.c`,
`vk_exec_bind.c`, `vk_exec_xfer.c` and `vk_trace.c`. The report is `tools/gfx/temporal_facts.py`.

### Previous position vertex variant

`vk_spirv_previous` takes a valid translated vertex shader (words and binding metadata), the possible-input
facts for those exact words, a mask of explicitly shared banks, previous descriptor bindings and a free output
Location. It returns heap-owned SPIR-V words or a reason with an empty result. A successful bank-free shader
sets `is_static`. Its attributes, built-ins and resource values still come from this draw.

Supply one row per live descriptor view of each non-shared possible bank. The row identifies the NVN bank,
its original binding in set zero, and the destination set and binding. A uniform block and a read-only word
buffer for the same bank need separate destinations backed by the same previous bytes. Explicit sharing lets a
caller reuse the current camera while supplying previous object transforms. Inputs and other resources retain
their original declarations.

A new entry function calls the original body, then its clone. The original functions, including their Position
arithmetic, stores and precision decorations, are copied verbatim. The clone has its own reachable functions,
labels, SSA results, Function storage and Private globals. Position writes go to a standalone float32 vec4,
including writes through a component or a member of the built-in output block. The new Location inherits
Position precision and invariance. Other output stores disappear from the clone, including transform feedback,
point size and clip distances. Its retained arithmetic keeps the original precision decorations.

Cloning whole functions costs an extra copy of their live instructions, plus declarations and the entry
wrapper. Expressions used only by removed stores drop out. A forward two-way choice with empty arms and no
live merge phi can take a constant edge. These rules let unrelated banks be read only by the original body.
If retained control flow or local memory would still require a second read of such a bank, the rewrite refuses.

Other refusals include unknown provenance, missing or colliding bindings, identifier or interface overflow,
an occupied or unsupported output layout, a whole-block or unresolved Position pointer, a live read from
another output, and unmodelled memory effects, instructions or module semantics. The supported input is
the translator's vertex dialect. The caller owns device-specific descriptor, output-component and pipeline
limits. Binding numbers must also fit the runtime's 16-bit binding representation.

**The current position.** The new entry calls the original entry function, unchanged, before the clone. The
module-level declarations and every original function are copied word for word (so are their `NoContraction`,
`RelaxedPrecision` and `Invariant` decorations, in the same order); the tests compare the words, and the trial
compares them on every cached module. What this guarantees: the instructions that compute the current position
are the ones the original program has. What it does not: the driver compiles the new module as a whole and may
schedule, fuse or order the same instructions differently from the original program. Vulkan promises equal results
between two programs only for an output decorated `Invariant` in both with the same expression. The translator
declares no `Invariant` on Position in any of the 6,915 cached vertex modules (it declares `NoContraction` on 6,782
of them, which stops fused multiply-add changes), so a depth-EQUAL draw of this variant against the original's
depth is a hypothesis for a GPU to confirm, not a guarantee. If it fails on a vendor, the remedy is to decorate
Position `Invariant` in the translator for both programs, not to change this rewrite.

**What is cloned.** The call tree from the entry. Constants, types, `Input` variables, built-ins, resource
descriptors and non-previous banks are shared. `Private` variables and everything inside the functions are copied
with their initialisers. A write the clone would make to anything other than its own `Private` and `Function`
variables or the new output is a refusal (a store to storage or an image, an atomic, `OpCopyMemory`) or is dropped
(a store to another output). A call that is passed an `Output` pointer is refused. Whole-block stores and loads of
`gl_PerVertex` are refused. A function pointer or a selected pointer in the clone can only reach clones of
`Function` variables.

**What is unverified (needs the GPU).** Measure, on each vendor, with the variant drawn depth-EQUAL against the
original program's depth over a real frame: (1) the count of fragments that fail the EQUAL test (must be zero;
compare against the same count for the original program drawn twice); (2) the same under the validation layer;
(3) the vector for an animated object against its known motion; (4) the draw's cost (the clone doubles the vertex
arithmetic and adds bank reads; the module is about 57 % larger); (5) behaviour on AMD, Intel and the Steam Deck
profile: none was tested. A nonzero `facts.resources` means that Position reads a texture or storage
buffer whose previous contents are unknown. The motion compiler refuses such a variant.

**State within one motion batch.** Every motion variant uses dynamic viewport, scissor and vertex
strides. The first solid sets all of them. Consecutive solids compare the exact variant, viewport and
scissor. A new variant or viewport refreshes the fragment constants. Vertex bindings compare buffer,
offset, range and stride for each active stream, including the default attribute. Each solid still
binds its own descriptor set, preserves draw order and tests equal depth. The pass invalidates the
graphics state on exit. `gfx-vk-pipe-keys` tests isolated changes to each binding component. See
[the measured command counts](../../research/rendering-performance-20261217.md#motion-pass-state).

**What the integration provides.** The `VkShader` words and bindings exactly as the pipeline uses them, the
`vk_position_inputs` facts of those words (`may.reason` must be `POS_OK`), the previous descriptor rows, a free
output Location below the device's limit, the shared-bank mask, and the draw: depth EQUAL, writes off, the
variant's two positions turned into a vector in the fragment stage. A specialization constant in the position
code, a unit of module semantics the rewrite does not know (execution modes other than transform feedback) and a
module whose analysis is not `POS_OK` come back as a reason.

**How to test.** `--selftest=gfx-vk-temporal-facts` builds synthetic modules, compares the original instructions
and evaluates the dependency graph independently at Position and at the new Location (`vk_position_output_inputs`, the same analysis with a standalone output Location as its sink; only the checks use it). Distinct labels for previous
bindings detect reads of the current bank in the clone. Every program of the analysis' soundness attacks is also
offered to the rewrite, which must return a proven module or a reason. Cases with their own tests: a callee
writing Position through a pointer parameter, Position written twice, a `Private` global with an initialiser changed
before the position, a bank read whole and by a runtime index, two entry points, an execution mode, a binding
collision (a bank view, a texture), a specialization constant, SPIR-V 1.4 interface lists, a bank value carried
through two helper levels by a pointer, a store to or copy from `PointSize`. With `spirv-val` installed,
`build/` scripts of the developer can validate the outputs; no gate step needs it. Trial (CPU only, the
development PC, 2026-12-12, on the commit that adds this rewrite): all 6,915 cached vertex modules rewritten with a
synthetic table, 0 refused, 6,915 re-analyses equal to the expected set (previous bindings plus shared inputs),
6,915 `spirv-val --target-env vulkan1.3` passes, original bodies and declarations verbatim in all, no write outside
the clone's own variables in any; size +57.3 % in total (+61.3 MB over 106.9 MB), median +5.5 KB (+51.6 %); the
rewrite itself 0.95 s summed over all modules (about 0.14 ms each). The background motion compiler now calls the rewrite for eligible vertex programs.
### Object history

**What it is.** Per-object motion vectors need, for each solid scene draw, the previous frame's bytes of the constant
banks its vertex Position depends on (c6 and c7 for the object matrix and the bones, c13 for the crowd). The camera
bank (c5) is per view; the object banks are per object. `runtime/gfx/temporal/object_history.c/.h` keeps those bytes
for one frame, per object, per view. The Vulkan replay thread supplies these snapshots through `vk_objects.c`.

The read-only vertex descriptors already resolve the guest's uniform bank addresses. For the lifetime of a
single draw, `vk_scene_vertex_bank` exposes their host spans to the camera, projection test and object
snapshot. `vk_scene_bind` drops the entire mask even for a dispatch or a draw without this bank. If a span
does not cover the binding, the reader follows the individual pages as before. Private copies used to adjust
the scaled render size do not replace the original projection. Motion compares the two recorded object
slices in the history. Rereading the guest for that comparison could see an update for another subdraw.
The camera bank still contributes to the previous transform and cannot by itself trigger an object draw.
`gfx-vk-scene-recognition` checks reuse, partial spans and invalidation. `gfx-object-history` includes guest
rewrites both with and without an actual change to the saved pose.

**Which key is "the same object".** Measured with `tools/gfx/temporal_facts.py <census> --identity` on one
120-frame match census (119 consecutive pairs, 61,181 solid scene draws whose Position reads c6, c7 or c13; recorded
2026-12-12 on the owner's machine, base commit c2da22d). Matched: the key exists in the previous frame of the same
view. Unique: no other draw in the frame has it. Plausible: the previous draw has the same program, vertex count and
pass family (counted only where the key is unique in both frames).

| Candidate key | Matched | Unique | Plausible |
|---|---|---|---|
| address of the bound object bank | 94.66 % | 40.51 % | 21,555 of 21,557 unambiguous |
| vertex buffers, index buffer, program, ordinal among equal triples in the pass | 99.77 % | 100 % | 61,020 of 61,038 |
| program, draw ordinal in the pass | 95.47 % | 100 % | 57,641 of 58,407 |
| the buffer key plus pass family and the whole geometry tuple | 99.51 % | 100 % | 60,880 of 60,880 |

The bank address is the weakest: the guest reuses one allocation for many objects. The buffer key is the best
evidence of an object. Its 99.97 % same-count rate is independent evidence, because the count is not in the key. The
last row, the one the store takes (`ObjectKey`), adds the pass family and geometry as guards; its "plausible" column
is true by construction (program, count and family are in the key), so read it as "a guarded key never pairs
different programs", not as extra proof. It trades 0.26 points of matches for refusing the 61,038 - 60,880 = 158
pairs whose geometry or family changed.

**The 0.5 % unmatched** (301 draws): 210 of them are the camera cuts of the census (63 on the first frame of one cut,
132 and 15 on the two frames of the next), where new objects are expected and the store's cut flag pairs nothing; 80
of the 119 frame pairs have none; the other 91 are a handful of draws per frame (at most 5), of 36 different
programs, almost all the first of their key: objects that appear (effects, spawned things).

**The ordering risk.** The ordinal pairs the n-th draw of equal buffers in one pass. If the game sorted equal-mesh
draws differently from one frame to the next, the ordinal would silently pair different instances (the 250 crowd
members share a mesh). The census holds the bytes of the first 64 bytes of c6, c7 or c13 of each draw. Among 9,066
draws with two or more instances of the same key in both frames, the previous frame's draw of the same ordinal is the
strict nearest one (smallest summed float difference) in 7,714 (85 %); in 1,178 (13 %) several instances have
identical bytes, so the census cannot tell; in 174 (1.9 %) another instance is nearer, which is either a wrong
pairing or an object that moved more than its neighbour. 6,846 draws have byte-identical banks. So the draw order is
stable in this census, with at most 2 % doubtful. **What the census cannot show:** which instance really is the same
in the 13 % ties and the 2 %, other scenes (replays, crowds in other courts), and whether a pairing the metric calls
nearest is the same object. That needs a GPU check mode later: draw the previous-frame position into a debug image
and look for motion on an object that did not move.

**The store.** Two generations of a fixed arena per view, allocated at creation; `put` copies into the current one,
`end_frame` swaps. Nothing is allocated or freed after creation. Each generation has small slot
headers and a separate key array. Only the headers need clearing. Keys with no bank head are ignored.
Consecutive banks of the same draw share the current slot and, on first request, a lookup of the
previous slot. The fast path compares the entire supplied key with the saved key, including its ordinal.
A different key takes the normal path including stream normalization and collision checks. This cache
expires at every `begin_frame`. The search counter in `gfx-object-history` checks both reuse and invalidation.

- Key: `ObjectKey`, compared exactly (the hash only picks the probe sequence). Streams outside the mask are zeroed
  on entry; a mask above 16 bits is invalid.
- `begin_frame(frame, cut)`: `previous` pairs only when the last ended frame is exactly `frame - 1` and `cut` is
  false. A cut in one view drops only that view (each view has its own store). A skipped frame number, a frame never
  ended or no frame before answers "none" with the reason counted.
- `put(key, bank, first, bytes, size)`: copies the object's range of one bank. The current put fixes the range: a
  previous slice of another size or start returns "none" (`range`).
- `previous(key, bank, changed)`: the previous frame's bytes or NULL. If requested, `changed` compares
  both saved byte ranges on a match and is false on a miss. The pointer is valid until the next `begin_frame` of
  this view; copy it, do not keep it. Never older than one frame, never of another size.
- Duplicates: the same key and bank twice in one frame marks the object as duplicate, in this frame and when it is
  the previous one: it answers "none" (`duplicate`). The ordinal in the key should make this rare; it is counted.
- Each generation holds up to 3,072 objects, 9,216 bank records and 2 MiB of payload. Metadata for both
  generations fits in 2 MiB. The first exhausted limit stops further access for the frame. The next frame
  starts with a fresh budget. A doubles run on 2026-12-17 reached 2,087 objects and 1,178,576 bytes. The earlier
  768-object practice estimate missed large crowds and the extra players.
- Counters per frame: objects, bytes, refused puts, key searches, lookups by result (match, absent, cut, frame gap, range,
  duplicate, budget, invalid) and the lifetime high-water mark.

**Threads.** Not thread-safe by design: one owner calls `begin_frame`, `put`, `previous` and `end_frame` for a view,
the thread that records that view's draws, the Vulkan replay thread, where the census snapshots the banks
(`#temporal-census`); no lock. `vk_objects.c` starts a generation on the first eligible solid draw and ends it at present.
It pairs previous position-bank ranges and replays moving solids at equal depth into a private motion target
before their job-local buffers expire. The variant selects a free varying for the previous position. The compute
pass uses the camera's reprojection wherever a reliable object match is unavailable. Late overlays, depth-writing
fragment programs, indirect and unsupported geometry remain outside this replay. The log records eligibility,
matching, submissions, drops and peak object and payload counts.

**Not verified.** The pairing on other scenes, on other camera moves and on a console-faithful run; the 13 % tie
and the 2 % of the ordering analysis; the budget in a split-screen match (each view has its own store and arena since 2026-12-30); and the isolated cost of clearing the per-frame table on the replay thread.

**How to test.** `--selftest=gfx-object-history` (presence in consecutive frames, new object, skipped frame,
size change, two views, cut in one view, duplicates, exact keys, abandoned frame, every cap and 600 frames of 250
objects with a flat high-water mark); `uv run python -m unittest tests.test_temporal_facts` for `--identity`.

**Code.** `runtime/gfx/temporal/object_history.c/.h`; the measurement is `tools/gfx/temporal_facts.py --identity`.

### The store in draw order

`--vk-object-store` selects who keeps those bytes for `vk_objects.c`: 0 the object history above, 1 (the default)
`vk_objects_store.c`, 2 both, compared at every draw. The answers are the same: the same key, ordinal, limits, cuts and
frame gaps. Only the order in memory differs. The history puts each 176-byte key in a random slot of a table, twice a
draw, and `vk_objects.c` does it a third time to count ordinals.

- A generation is filled front to back: the keys of the meshes, the objects, their banks and bytes. Only the table of
  4-byte slots is cleared at a frame's start.
- A mesh (the key without the ordinal) is stored once. Its draws are a list by ordinal, and the store counts the ordinal.
- The mesh is looked for first right after the last one found in the previous frame, then in the table. Its next draws
  follow its list and compare no key.
- The camera bank has the same bytes for most draws. They are kept once, and `vk_objects.c` uploads the previous
  frame's once a job. The budget still counts every slice, so it refuses the same draws.
- `vk_objects_bind` leaves out draws with a geometry or tessellation stage, which `vk_objects_draw` refuses anyway.
  The shadow cascades are such draws: they never reach the history.

With 2 a difference is logged once and counted in the end line `vk motion: object store`, and the history's answer is
drawn. That line also gives the meshes found in draw order, the slices shared and the uploads saved. The gain is not
measured yet. `gfx-object-store` plays the same 400 frames into both: reordered, new and missing draws, cuts, skipped and
abandoned frames, missing banks, full budgets.

### FidelityFX Vulkan

The console game has no FSR. On PC, **Game original** is the default. The game's back end starts FSR's device probe
on a worker at every start, independently of the selected method (`#the-upscaler-row`). The Windows runtime loads the signed FidelityFX API from AMD's FSR SDK 2.4.0. It asks
for the device's upscaler count, then reads the names and opaque IDs together. It prefers the highest listed 4.x
version and otherwise takes the highest listed 3.1.x. Equal versions preserve AMD's order. A 64×64 device probe
context verifies creation and the active provider ID before replay can ask for a render size. It never dispatches.
The log records the offers, verified version and the reason for a 3.1 selection. Only AMD decides device eligibility.
[ABI and sources](../../research/fidelityfx-vulkan.md)

**Installation and options.** `vk-fsr-path` selects an absolute directory containing both
`amd_fidelityfx_loader_vk.dll` and `amd_fidelityfx_upscaler_vk.dll`. Its default, `auto`, checks
`vendor-libs/` under the executable directory, then beside the executable. The installer records licence acceptance
for the pin before fetching anything, checks sizes and hashes, and preserves any different file found there.
`LICENSE-AMD-FSR-SDK.md` belongs beside the DLLs. The runtime opens local files. AMD publishes no Linux runtime at
this pin. [Installer manifest](../../../assets/vendor-runtimes.json)

`upscale-quality` takes `native` (1:1 AA, default), `quality`, `balanced`, `performance` or `ultra-performance`.
The selected provider computes the render size for the actual output size. `upscale-sharpness` runs from 0 to 100
percent, with zero disabling sharpening. Both menu settings apply on restart.

**Producer contract.** Submit one scene before its next reader. Route the consumer to the new output only
when `vk_view_scene` returns success. Without a matching prepared context the first eligible frame
schedules creation on a worker. Pending
frames draw the original, with no borrowed image held by the worker. The first successful dispatch resets history.
Each camera keeps its own context. A cut resets just that camera, a size or projection-mode change recreates its
context, and retirement waits for both outstanding creation and its last GPU submission.

| Scene inputs | What the provider consumes |
|---|---|
| Scene colour and domain | Sampled RGBA16F scene-linear HDR, or confirmed perceptual sRGB after tone mapping in RGBA8 UNORM or RGBA16F. Creation declares HDR or non-linear input. Non-linear dispatch specifies sRGB. |
| Depth and projection | Sampled D32F at render size. Declare near-at-zero or near-at-one, a positive physical near distance, a finite far distance or explicit infinity, vertical FOV in radians and meters per view-space unit. Inverted depth swaps the API's plane endpoints. Infinity uses the SDK sentinel at the far endpoint. |
| Motion and jitter | Sampled RG16F or RG32F current-to-previous motion at render resolution including moving objects and excluding projection jitter. Signed X/Y scales convert it to pixels, right/down positive. Provide the actual two-axis projection offset in render pixels, including an explicitly known zero. |
| Exposure and masks | Supply positive pre-exposure and either automatic exposure or a 1×1 R32F exposure image. Optional reactive and transparency/composition masks are sampled render-size R8 UNORM, both absent (`#the-reactive-mask`). |
| Time and history | Positive elapsed milliseconds for this camera, stable camera identity and family, continuous or first-after-cut. |
| Output, bounds and lifetime | Separate storage image matching the input colour format at the requested output size. Every surface is a dedicated identity-view 2D image with one mip, layer and sample. Its active rectangle covers the allocation from (0,0). Split-screen producers must isolate packed rectangles. Record outside rendering, order the producer and next reader, and supply the submission timeline value. |

AMD receives image handles and creates its own views. The adapter transitions sampled images from GENERAL to
shader-read-only, orders writes to the GENERAL storage output, and restores the borrowed layouts on return.

| Condition | What happens |
|---|---|
| Missing RGBA16 UNORM storage capability | The capability row names the device requirement. The original scene is used. |
| Vulkan rejects optional FSR device features | Reports the Vulkan result and retries the ordinary device configuration for original rendering. |
| Pair unavailable, bad explicit directory, DLL load or missing export | The status identifies the path problem, failed library or entry point. |
| Version query failed, no eligible offer or unexpected active ID | The device probe reports the query result, missing family or ID mismatch. |
| AMD offers 3.1 without 4 | The report names the verified 3.1 version and the device/driver eligibility result. The API supplies no finer exclusion reason. |
| Context creation or dispatch refused | The status reports the operation and FidelityFX return code. The caller uses the original frame. |
| Temporal data missing or creation pending | No evaluation. No camera is allocated for incomplete input. The end report separates a missing input from a pending context. |
| Size query invalid, render extent mismatched, unsupported surface or crop | No dispatch into the output. The original scene remains available. |

**Tests and known limits.** Build with `uv run python tools/build/build.py --no-game --jobs 4`. Run the self-test
executable with `--selftest=gfx-vk-fsr` for the driver double or `--selftest=gfx-vk-fsr-real` for a local
device and library; `--selftest=gfx-vk-fsr-storage-format` checks the 32-bit float formats its storage images get. The latter prints a skip reason when the pair is absent. `gfx-vk-view-replay` compares all
seven synthetic presented frames against Original when FSR is refused. On Windows, RTX 5080 driver 621.47,
the device passed the storage requirement. The installed pair selected 3.1.6 on this RTX.
FSR 4 did not appear in the device query. On 3.1.6, Vulkan validation found incompatible component widths
between typed storage instructions and their image views. `vk_ffx_storage.c` supplies matching 32-bit float
storage images and views through the context's Vulkan function table, after checking device support. It does
not patch the vendor binary or replace entry points outside that context. The corresponding output is RGBA32F.
This consumes additional device memory. See [the tests](../../tested/settings.md).

### NGX ABI

The console game has no DLSS. On PC, every start of the game's back end starts a helper which initialises the
installed NGX core and probes super sampling (`#the-upscaler-row`). The renderer continues on the original path during initialisation and whenever a view is
ineligible. The Stage 3 copy diagnostic observes the final composite. DLSS accepts linear scene light before
post-processing. The producer calls `vk_view_scene_size` for the output rectangle and passes the resulting
scene to `vk_view_scene` before its first consumer. Only success permits the consumer to use the
separate output. HUD and video stay on the original path. Each split-screen or inset camera gets its own handle.
When a camera leaves or changes size, release waits for its last submission to complete.

**First camera.** With `vk-prewarm 1` and scene scale 100, the selected provider gets the first
nonempty menu extent before a scene. No picture or camera state goes with the hint. The NGX API lock
orders this handoff and publication of readiness. If the extent arrives first, the probe uses it.
If the probe finishes first, a separate builder handles the extent. Only one of them requests
the render size and records creation on a private graphics command buffer. It takes the queue
lock for submission only and waits on its own fence. Join before using the result or draining
the device. The
first complete scene takes that unused feature with history reset only when render size, output size,
depth convention and exposure all match. A mismatch, no hint or a failed optional preparation leaves
creation to the real scene. Unused resources are released before NGX shutdown. The device probe has
exclusive API access until ready. A mutex serialises subsequent size queries and rendering calls.
See [the court measurements](../../research/rendering-performance-20261217.md).

**Feature discovery.** An explicit absolute `vk-dlss-path` selects one file. A bad explicit path gives a refusal.
With the default `auto`, the loader searches `vendor-libs/`, beside the executable, then the legacy `libs/` directory. The expected filename
is `nvngx_dlss.dll` on Windows and `libnvidia-ngx-dlss.so` on Linux. NGX receives the chosen directory in its
feature search list. Windows locates the driver core through the installed NGXCore registry entry. Linux opens
`libnvidia-ngx.so.1`. The installer pins the optional Windows download to 310.9.16, 58,956,912 bytes, SHA-256
`d00b5b0ab29c3ca101b70c3a5ecb3a01b7ef33766a3383a28a18623083e6123e`. On Linux the installer fetches the versioned release file
and installs it as `vendor-libs/libnvidia-ngx-dlss.so`. Both platforms keep `LICENSE-NVIDIA-RTX-SDKs.txt` beside
the model. The installer owns download verification. [Pins](../../../assets/vendor-runtimes.json)
SDK headers, static libraries, model DLLs and driver binaries are excluded from source control and packages.

**Interface.** The 64-bit C declarations cover extension discovery, project-ID initialisation, capability and
per-camera parameters, feature creation, evaluation, release and device shutdown. The resource descriptor carries
the actual image, view, format, mip, layer, aspect and allocation extent. NGX subrectangle parameters carry each
surface's independent origin and the render dimensions. The output view must support storage writes. Input views
must support sampling and the producer must order shader reads and writes in GENERAL layout outside rendering.
The motion field is RG16F or RG32F, includes object and camera motion, excludes jitter, and points from the current
pixel to its previous position. Render-space X increases rightwards and Y downwards. Exposure can use a 1×1 R32F
image or NGX auto-exposure with the declared pre-exposure multiplier.

Declarations were compared to DLSS 310.9.16, NGX API 1.5 (0x15). The raw driver exports differ from NVIDIA's
static wrapper. In particular `Shutdown1` takes the device and an output pointer for the remaining reference count.
The real probe checked exports, feature search, initialisation and the parameter interface for size queries.
[Sources and ABI checks](../../research/ngx-vulkan.md)

| Condition | Result in the log |
|---|---|
| Ineligible adapter | Non-NVIDIA device, before opening the driver core |
| Feature file absent or wrong explicit path | Missing feature DLL or the path error |
| Driver core absent or incomplete | Missing NGX core or the missing Vulkan export |
| NGX extension unavailable | Instance or device extension name, or Vulkan's device creation error |
| Old driver | Update required by capability parameter or NGX out-of-date result |
| Unsupported GPU | NGX reports super sampling unsupported |
| Other NGX refusal | Operation and numeric result, including feature denial, or unavailable with no failure code |
| Size unavailable or mismatched | Mode and output size refused, or actual scene and required render size |
| Temporal data unconfirmed | No supported scene with motion and jitter, followed by each missing input |

**Modes.** The Graphics mode setting `upscale-quality` applies on restart; its `native` is DLAA, which requires the
queried size to equal output. Quality, Balanced, Performance and Ultra Performance use the driver's optimal settings
callback on the output rectangle. `dlss-model` accepts `default` (omit the model hint), `j`, `k`, `l` or
`m`. The SDK marks E and F as deprecated: they are not offered, and a settings file that still names one gets the
driver's default, said in the log. Sharpening is off: this SDK has none (`#the-upscaler-row`).

**Testing and known problems.** Run either no-game executable with `--selftest=gfx-vk-dlss` for the fake driver or
`--selftest=gfx-vk-dlss-real` for the installed driver. `gfx-vk-dlss-warm` uses a fake NGX driver with a real
Vulkan queue to test reuse, a changed depth convention, an unused camera, disabled prewarming and retry. The real probe prints a skip reason when the DLL is absent.
`gfx-vk-view-replay` compares all seven original, copy and refused-DLSS frames byte for byte.
On Windows, i9-11900K, RTX 5080, driver 621.47, 2026-12-11, the no-game probe from the integration in `a967089` at 1920×1080 returned 1920×1080,
1280×720, 1114×626, 960×540 and 640×360 in the above order. The December 11 shutdown stalled in driver telemetry. On December 17 the installed DLL
completed starts, active court evaluations, multiple resolution changes and shutdown on the RTX 5080. The
game now reserves its guest address range before optional GPU libraries initialise. Physical AMD, Intel,
Linux and Deck hardware have not been tested.

**Code.** `vk_ngx.c/.h` binds the driver ABI. `vk_dlss.c/.h` owns the worker and capability parameters.
`vk_dlss_view.c` owns camera features and retirement. `vk_view_pass.c/.h` exposes the scene producer seam.

### Intel XeSS

The Windows x86-64 provider binds the XeSS-SR subset of the [Intel SDK](https://github.com/intel/xess/releases/tag/v3.0.2)
from the installed `vendor-libs/libxess.dll` or an explicit absolute `--vk-xess-path` directory. `vk_xess.c`
checks the required instance and device extensions and features before creating its probe context. An optional
feature failure retries the base device. Quality, Balanced, Performance, Ultra performance and Native AA use
the SDK's size query. Native AA requires equal input and output dimensions.

`vk_xess_view.c` initialises the camera off the recording thread, including the optional
[preparation before play](#the-per-view-contract). It requires complete linear colour, D32F
depth, pixel-space RG16F vectors and a distinct storage output. Dispatch takes the current jitter, unit exposure
scale and reset after a cut. A retiring camera waits for both its worker and the last submission that used it.
`gfx-vk-xess` covers the ABI with a double, `gfx-vk-xess-real` checks an installed runtime. The menu offers XeSS on
any GPU whose probe succeeds (since 2026-12-20; before, Intel's only). Run: on an RTX 5080 through the diagnostic
replay (2026-12-17) and from the menu's choice in a match (2026-12-19: 2,882 of 2,882 views evaluated, 0 validation
messages; `../../tested/settings.md#temporal-methods-and-turning-aa-off`); on AMD and Intel GPUs: not tested.

### The upscaler row

Method, Mode, DLSS model and FSR sharpening share the Graphics tab's Anti-aliasing and upscaling section.
All four apply at restart. See [the menu](ui.md#the-upscaling-rows) for the conditional controls.

| Option | Behaviour |
|---|---|
| `upscaler` | `game` (default), `off`, `auto`, `dlss`, `fsr` or `xess`. The separate `copy` diagnostic is command-line only. |
| `upscale-quality` | `native` (default), `quality`, `balanced`, `performance` or `ultra-performance`. |
| `dlss-model` | `default`, `j`, `k`, `l` or `m` with NVIDIA selected. |
| `upscale-sharpness` | 0 to 100 %, default 0, with FSR selected. |

The selected adapter determines which optional runtimes to probe. The live menu requires NVIDIA for DLSS (NGX is
part of NVIDIA's driver) and a successful runtime check on any GPU for FSR and XeSS: their own probes ask the
device for what they need, so the maker does not decide (`vk_upscale.c` `vk_upscale_allowed`, AGENTS.md "Every
GPU"). Automatic uses the adapter maker's engine and appears only after that probe succeeds. Diagnostic replay can explicitly request another
vendor's technically compatible library. Probe status comes from `gfx_upscale()`. The player sees only
available choices and status lines. The log retains refused probes and the detailed reason.

A saved unsupported method remains in the file. The game uses the original picture, and the menu projects
the default into the row and all dependent controls until that choice becomes available again.
The static launcher exposes the portable values Game original, Off and Automatic.

| Class | DLSS refusals | FSR refusals |
|---|---|---|
| Not installed | the feature DLL missing under `auto` | the AMD pair missing under `auto` |
| Files | an explicit path wrong, a load or export failure | an explicit directory wrong, a DLL or export failure |
| GPU | a device that is not NVIDIA's, super sampling unsupported, NGX 0xbad00001 | no RGBA16 UNORM storage, no upscaler or neither FSR 4 nor 3.1 listed |
| Driver | NGX core missing or incomplete, an NGX extension unavailable, update required, NGX 0xbad0000c, no size callback | Vulkan rejecting FSR's device features |
| System | | no AMD runtime for the system (Linux at this pin) |
| Other | any other NGX result | a context or query refused, the active version not the one chosen |

The menu's words for each state are `ui.md#the-upscaling-rows`.

**Sizes.** `vk_dlss_mode_size`, `vk_fsr_mode_size` and `vk_xess_mode_size` answer a quality's render size for any output from the
engine's own query (NGX's optimal settings callback on the capability parameters, AMD's size query on the probe
context), under a lock shared with the engine's stop. `vk_upscale.c` keeps up to eight answers per engine until its
stop, so the menu, which draws every frame, asks each quality and output once. Before an engine is ready the menu
uses the makers' documented shares (`ui.md#the-upscaling-rows`). On 2026-12-11 NGX gave 1920 × 1080, 1280 × 720,
1114 × 626, 960 × 540 and 640 × 360 for a 1920 × 1080 output (`#ngx-abi`): the DLSS shares round to the same sizes.

**Restart.** The provider can require Vulkan extensions and device features at startup. Each camera
context also keeps its mode, model and sharpening parameters until retirement. The file can be updated
while a frame is running. A restart applies the new selection to a fresh context.

**No DLSS sharpness.** DLSS 310.9.16's `nvsdk_ngx_defs.h` marks its sharpening flag deprecated, "Sharpness is not
supported" (`ngx-vulkan.md`), so Sharpness is FSR's row only.

**Filtering.** `vk_live_settings` watches the selected method so a settings-file load after registration
also applies Off. The restart row keeps the active session stable. Off masks FXAA and both SMAA paths,
leaving the saved filter levels intact. Game original enables the normal live filter controls. An evaluated
temporal frame bypasses the game's FXAA pass and both SMAA paths. The game's composite and HUD still run.

**Old names.** `vk-view-provider` (the Advanced tab's provider row of 2026-12-11) is an old name of `upscaler`
(`settings.md#old-names`): `off` is `game`, `dlss` and `fsr` are themselves; its `copy` is none of the row's values, so
a file's `copy` is not used and leaves the file at the next save (`--upscaler copy` gives it). `vk-dlss-mode`,
`vk-fsr-mode`, `vk-fsr-sharpness` and `vk-dlss-preset` have no old name: a file's line of one is "not a setting of this
version", kept and not used. Two old mode keys cannot become one setting (a later alias line would override an earlier
one), a percentage alias would list 101 values, none changed the picture at that time, and they
existed one day without a release.

**Tests.** `gfx-vk-dlss`, `gfx-vk-fsr` and `gfx-vk-xess` test probes and per-camera lifetimes.
`gfx-vk-view-replay` checks the fallback frames. `settings-values-a-pc-may-lack`, `ui-upscale`,
`ui-appliers` and `ui-menu-fit` cover saved choices, restart, capabilities and layout.

### Recognising a view

Replay observes resolved draws and sampled bindings in submission order until present. A writer and its sampled alias
must name the same Vulkan image, mip and array layer. Image dimensions and guest addresses alone cannot establish
that link. A depth-only prefix can be a shadow. A candidate scene writes colour with depth test and write, a subsequent
colour pass samples that scene, and the recognised FXAA fragment program samples that pass into the window. Multiple
chains may reuse their intermediate colour storage. Each depth region must survive until evaluation. The present must
read the same window subresource. Its crop must be covered exactly once by the composite rectangles, with no overlap
or gap. All regions are checked before the first provider command is recorded.

The device viewport gives raster bounds. The current recogniser accepts a single integral viewport within the scissor
and render area. It cannot derive shader sampling coordinates or prove the nonblack content of a downstream texture
from that viewport. In the measured handheld doubles serve the first window reader's target and viewport are 960×540
and its picture occupies 720×405. A full-target provider input there would include the unused margin.
[Scene and presentation measurements](../game/rendering.md#doubles-framing-and-the-first-window-read).

A read from the composited window, a later window writer (including a smaller depth-writing inset), a different
sequence, unresolved or extra attachments and bindings, transfers, dispatches, image retirement and incompatible
crops or formats leave the complete present on its original path. The end report counts matched scene composites and
distinct late inset depth regions, copies, provider-owned bytes and untouched frames by reason. A composite identifies a rendering
pattern shared by several screens. Replay supplies an anonymous camera and an unknown cut for that pattern.

**Where an earlier consumer needs a refactor.** Replay submits each job before the later jobs and present crop are
known. By present, HUD pixels can cover the inset and the original scene, and another camera can have reused the
source allocation. The automatic path can copy only views whose colour and depth survive. For layered integration,
retain an ordered frame plan of subresource writers, active regions, readers, transfers and clears. Validate the
whole plan before redirecting the first consumer, while preserving the visibility of per-submission fences, reports
and CPU reads. Evaluate each identified view before its input is overwritten and bind its output to that consumer.
Camera identity and the first frame after a cut need evidence independent of viewport size. The scene producer must confirm
projection and depth conventions, apply jitter only to the 3D scene and establish camera and object motion vectors.

**How to test.** `gfx-vk-view-replay` uses synthetic NVN submissions and a synthetic shader marked as the composite
in the fixture. It compares every presented PNG between off and copy, checks RGBA and depth readbacks, changes the
crop, and exercises alias reuse, shadows, window reads and later writes. One frame supplies its entire pass order
in the fixture. There the next draws sample three actual provider copies before HUD composition. This exercises the
earlier consumer boundary independently of automatic recognition. `gfx-vk-view-history` supplies two camera tokens
to a counted provider and checks cut, disappearance, resize, retirement fence and restart.

**Game acceptance pending.** Compare the same deterministic replay with copy off and on, frame by frame, and record the
copy and refusal counts alongside the picture comparison. An identical frame with zero copies proves fallback only.
In doubles check court corners, players, inset, scoreboard and the first half-size window read. Across the point replay
check the first frame of the camera cut. In character select check the depth-tested preview and its subsequent window
composite. During the intro check the movie planes and overlays. A changed pixel, layer order or crop fails the 1:1
check. [Measured screens and pass order](../game/rendering.md#scene-post-processing-and-the-presentation-crop).

### Window origin

NVN's window origin mode decides whether NDC +1 is the top or the bottom row. The device's mode (logged as
`vk: device modes`) is read once; in upper-left mode each viewport is flipped (`y + height`, negative height), which
Vulkan 1.1 allows. NVN's -1..1 depth mode uses [clip control or shader conversion](vk-caps.md#clip-depth). A viewport's depth
range outside 0..1 is clamped to it (`VK_EXT_depth_range_unrestricted` is not used).

### Samplers

`vk_sampler.c` makes a `VkSampler` per distinct sampler state on first use. The comparison is on exactly when the
shader samples through a Shadow type (Vulkan leaves a comparing sampler on a colour image undefined). Border colours
use `VK_EXT_custom_border_color` when present (else the nearest standard colour, logged); wrap modes Vulkan lacks
(GL's CLAMP, MIRROR_CLAMP) take the nearest edge mode (logged once).

Vulkan checks [depth comparison support](https://docs.vulkan.org/refpages/latest/refpages/source/vkCmdDrawIndexed.html#VUID-vkCmdDrawIndexed-None-06479)
on the view even when a shader selects between several lookups. On 2026-12-17, the Academy clay
entrance on Windows (RTX 5080, 621.47) produced ten reports of `VUID-vkCmdDrawIndexed-None-06479`
before the validation layer stopped repeating it. A frame trace showed the same GPU-written 1024×1024
RG16 handle at binding 74 (`sampler2DArrayShadow`) and 82 (`sampler2D`) of one fragment program,
and again at binding 65 of another program. A colour view cannot provide the first comparison.

`make_view` rejects only the shadow view when its aspect lacks depth. The ordinary view of the same
storage remains usable. Missing and incompatible shadow bindings use a zero-cleared D16 image of the
requested shape, with comparison still enabled. This defines a fallback for an otherwise invalid
descriptor. The trace cannot establish the console result if a shader actually uses that comparison.
Valid shadow maps retain their original depth image. The fallback images are allocated on first use
per dimension and aspect. Their views are cached by view type, including array and cube views.

The repeat on the same PC and route (126 s, native 2560×1440, SMAA High, validation on and Reflex off)
reached the court with zero validation messages, missing shaders, skipped draws or skipped dispatches.
At frame 4890 the trace showed the fallback at 74 and the original handle's colour view at 82.
The captured rally at frame 5270 showed player and court shadows, the net, ball effect and score.
Validation changes the frame rate, so captures at equal frame numbers showed different poses.
This was a visual check of two pictures, not a pixel comparison with the console.

On 2026-12-30 the log names the shaders ("compares with zero depth at binding"): in the first match of the Mushroom Cup they
are two of the lights (`fff47359f08a`, `7061afb1bcf0`) in the players' introduction, and none in the frame of play traced.
`fff47359f08a` has the same RG16 handle at 82 as a colour texture. The pictures of the introduction look right.
A test build then cleared the fallback to depth 0 and 1 on alternate frames of one introduction: over seven groups of three
frames in a row the middle one's mean brightness stayed within 0.11 of 255 of its neighbours' mean, so no light went on and
off with it. The camera moves there, so a change confined to a few pixels would not have been told apart. The fallback stays.

The log's "overlaps a GPU-written ... one of another shape" was read out in the same runs, every time and not only the first:
48 pictures of 128x128 with their depth, and about a dozen targets, made in memory that a screen-sized target had left. No
sampled texture was among them that expected the old one's pixels.

### Court lines

With the camera moving in Academy doubles, markings on an adjacent court can land between all
pixel centres in a row. This happens on the unfiltered path too. These are triangles. Widening
Vulkan line primitives would have no effect. The PC default `--court-lines 1` integrates their
colour before lighting, independently of the AA mode. Use `--court-lines 0` for the original
single centre sample. This option does not control ambient occlusion.

The pipeline lookup matches the full vertex and fragment identifiers from the shipped pipeline
list, an opaque four-target G-buffer with a single sample and the game's D24S8 depth as this device holds it
(D32F_S8 where the capability table's `d24s8` row is off, `vk_format_device`; before 2026-12-20 such a device
silently lost the effect). Only direct
indexed lists with known mesh and instance counts and LESS depth writes qualify. The player's
own grass can satisfy every one of those tests. Both vertex programs read a row-major affine
matrix at the start of c6. Require a complete matrix with finite horizontal translation away
from the origin. The two grass draws must have the same horizontal translation. This keeps the
player's grass and paint at their original coverage across camera cuts. Leave other passes,
corrected viewports, unsupported layouts and unmatched pairs alone. The occasional
extra pipelines use the same shader stages, descriptors and vertex layout. Build all the
variants needed for a draw before touching its state. Two floor constructions need different
treatment.

- The white stripe and grass tile the ground. Remember the stripe only until the next draw
  in the same pass and command buffer. Require a matching turf viewport and scissor. Keep the
  original pair as sample zero. Draw the pair at ten other offsets with a running mean of RGB
  in linear light. Ordinary descriptor sets are job-local. For push descriptors copy the entire
  writes and pointed-to values before the changed-slot filter. The last sample restores both
  vertex streams, indices and the original turf descriptors.
- On the blue surface the base is already present. Blend the coverage of the painted geometry
  at eleven offsets before its centre draw, which then writes everything except albedo RGB.
  A constant weight of 0.103 per hit approximates coverage. The effective opacity for `n` hits
  is `1 - 0.897^n`. A wide stroke can have a softer peak. This is limited to that mesh.

The offsets are symmetric permutations of eleven equally spaced positions per axis. The
intervals span 1.2 physical pixels on turf and 0.8 on paint. Subpixel draws keep the original
stencil test with a zero write mask. Use LESS_OR_EQUAL with a small bias toward the camera to
cover the slope of the ground (a constant of one depth unit: 2^-24 with D24, and with D32F also 2^-24 from depth 0.5
to 1, where the court lies, less nearer; not run on a device without D24S8). Never write displaced depth, alpha,
normals or other targets.
Re-emit dynamic state before the next ordinary draw. Every member of a pair keeps the original
projection jitter. No history or motion pass sees an additional object.

Run `gfx-vk-court-lines` without the game to check dispatch guards and sample symmetry. For a
title run, check for `vk court: grass markings` and `vk court: painted markings` and compare the
same moving camera with the option off and on. With AA off, require an identical foreground
in grass albedo and lower variation on the adjacent court. Check before lighting because the
finished image can change slightly over a wider area. Verify the backing addresses of views
in a final dump. Storage for normals can already hold the tone-mapped scene at that point.
See [court tests](../../tested/courts.md).

### Optional scene quality

All four switches default to off. They recognise resources and draws independently of the mode name.
The replay thread reads `gtao`, `smaa` and `smaa-scene` once a frame, at their first use, and keeps that choice up to
the frame's picture (`vk_smaa.c` `choose`, `vk_quality_frame_end`): the scene composite and the present of one frame
agree when the menu changes a setting between them, so a frame gets SMAA once, before the interface or on the picture.

- `texture-af` requests up to 4x anisotropy for ordinary colour sampler2D views with mipmaps,
  linear minification and magnification, repeating or mirrored coordinates and a positive LOD range.
  Keep higher requests from the game. Keep comparison, reduction, integer, depth, single-level and
  unsupported cases on the original path. The sampler cache distinguishes the two variants.
- `shadow-hd` uses the current run's value when creating a candidate texture. At that point the
  settings file has loaded and pending restart changes still affect only the saved value. Test a full
  off/on/off cycle with `ui-appliers`. For single-sample 1024 by 1024 DEPTH24 arrays with four layers
  and one level, try a 2048 by 2048 image within format and framebuffer limits. This costs about
  48 MiB extra at four bytes per texel. Keep the original game storage description for alias matching.
  Double physical viewports, scissors and clear rectangles. If the image or its allocation fails,
  retry the original size. Run `gfx-vk-scene-quality` to check clipping at the edges.
- `gtao` tracks the HDR attachment and depth of full-size geometry with normal depth (LESS, 0 to 1).
  The HDR target is attachment 2 in the four-target pass and 0 in later passes. Preserve the image
  identities across submissions until a matching depth clear or presentation. At the recognised
  post-process triangle, binding 65 must read the tracked HDR image. Resolve the depth view again
  and check its identity, aspect and size before sampling. An unmatched scene gets no occlusion.
  Read the [program index](vk-pipelines.md#programs-from-the-game) for pass roles. In a matching
  ambient volume pair, reuse the first draw's colour-masked pipeline for the second. Keep both
  draws' dynamic depth and stencil operations. This requires a matching layout and masked key,
  active stencil, no depth writes, the tracked attachments, usable depth and a ready GTAO target.
  A failed pair keeps the native colour and prevents a second occlusion pass on that scene. Count
  the shared blur, wide AO and SSAO roles separately. Shared blur is also used by other effects,
  so the renderer leaves it intact. With GTAO off the original volume draws run unchanged.
- `smaa-scene` moves SMAA to that post-process draw when a preset is active. The colour pass
  requires a full viewport and scissor, a single-layer RGBA8 destination and the recognised HDR input.
  The movie path uses a different shader. See [spatial anti-aliasing](vk-present.md#spatial-anti-aliasing).

The compute passes operate on a copy of the encoded colour bytes. GTAO uses three slices and four
horizon samples per side. For a matched full-size depth image, use the current camera's perspective
when centred, near at zero, with an infinite far plane and horizontal and vertical focal lengths
agreeing within 1% in pixels. The width of a pixel at unit distance is 2 / (height × projection[1][1]).
Limit the 2.2% depth-relative radius to 0.30 scene units, expressed in near-plane distances.
This keeps a distant painted stripe from sampling occluders well beyond its local neighbourhood.
Without a match, retain the earlier 1 / height estimate and relative radius. Log the fraction of
composites with a validated camera. Both paths lack information about hidden geometry.
Run `gfx-vk-ao-camera` for the projection, radius, incompatible depth images and camera fallbacks.
Reconstruct each tangent from both
sides of the pixel for small depth differences. The shorter one-sided difference alone can invert
the slope on a raised marking and falsely occlude a whole row at once. Smoothly return to that
one-sided estimate between 0.9% and 1.8% relative depth change to keep silhouettes separate.
On receding surfaces, sample both axes one eighth of the projected search radius to either side.
Clamp that distance between height / 240 and height / 180, round to pixels and take at least two
(six to eight at 1440p). This covers more of a nearby marking without extending the search across
distant edges. Blend towards the wider normal as the vertical reciprocal-depth slope
rises from 0.30 to 0.72. Fade that weight back to zero as the largest relative second difference
rises from 1.3% to 1.8%. On the resulting plane, ramp each horizon sample's contribution from
zero to full between 0.3% and 0.5% normal separation relative to view depth. Shallow turf and
paint then contribute less while larger steps retain their contact shadows.
Stop a horizon ray at the edge of the depth image. Clamping its next tap can make the pixel
itself or an unrelated sample along the border act as an occluder.
The first dispatch stores an 8-bit
occlusion value and the upper 24 bits of the reciprocal distance in one RGBA8 mask. A compute barrier
separates this from a 5 × 5 bilateral filter. The separable spatial weights per axis are 1, 0.78 and
0.38 at distances 0, 1 and 2. Depth weights fall between 0.9% and 2.5% relative difference, around the
2.2% horizon radius. The second dispatch reads neighbours only from the mask. Each invocation applies the
filtered shadow to its own encoded source pixel, once, leaving alpha and the sky alone. A missing filter
pipeline skips the whole effect. See the [noise measurements](../../research/rendering-performance-20261217.md#occlusion-on-the-grass).
The optional SMAA
passes follow the shading. Both finish before the game's interface. The source copy takes four bytes
per pixel and the additional GTAO target four more. A resize or a switch turned off lets those images go
with the last job that used them ([objects let go during a job](vk-memory.md#objects-let-go-during-a-job)): nothing
waits for the GPU. Allocation failure leaves the original scene or any available independent effect.
Use `--vk-trace-shots 1` with `--shots` to check individual frames for `scene post`. An activation
message alone only establishes that the effect ran at least once.

### Textures

`vk_tex.c` makes a Vulkan image per texture storage (GPU address and shape) when a draw, copy or clear first uses
one of its views, and fills it from guest memory then, block-linear (`vk-formats.md#block-linear-order`) or pitch
linear. ASTC, which desktop GPUs cannot sample, is decoded to RGBA8 on the CPU at upload (`vk_astc.c`, ported:
`THIRD_PARTY_NOTICES.md`). From the moment the GPU writes an image (a target, a storage image, a copy or clear
destination) it is the texture and memory is not read again. A texture the GPU never wrote whose pool the CPU can
write is checked once per submission. Changed 64 KiB chunks are uploaded again. A
host write (a movie picture) and a GPU write into its storage through a buffer mark it too. Textures over one storage
(same address, shape and tiling) whose colour formats have the same block size share one image, viewed in each
  format (`formats_alias`, including the game's sRGB and UNORM pair of its final picture). Pages of 1,024 ids hold the
  descriptions. The first use of an id allocates its Vulkan views alongside its image. Their addresses stay valid
  while an open render pass references them, even when a guest thread describes more ids. An
image lives until the game finalizes its storage's pool; its views then leave their entries between two jobs on the
replay thread, and the image is freed once the GPU is past them (`vk-memory.md#textures-given-back`).
With `--vk-tex-prefetch 1` (the default) a compressed texture's image may be made before its first use, from contents
helper threads prepared when the game registered it, and the first use reads memory again when it changed meanwhile
(`vk-formats.md#prepared-ahead`).

For a directly mapped texture of at least 64 KiB in mirror mode, `vk_pool_texture_clean` can skip the hash
after a baseline check. It needs the same live pool serial, the entire storage range, no GPU writes to the
covered granules and a successful read-only query reporting no CPU writes. The query includes the pages at
both ends. Explicit dirty ranges still trigger uploads.

The mirror and texture checks share a lock and a page buffer. When a mirror clears the host's written-page
bits, `mirror_written` records the generation of each affected 64 KiB region. Every overlapping texture
compares those generations to its own last check. The table has 65,536 slots, so addresses 4 GiB apart
can force an extra hash. A failed reset invalidates all older stamps because some reservations may already
have been reset. A texture query never resets the host bits.

The fallback and prefetch checks hash each chunk with eight independent 64-bit accumulators, combine them
in order and include any trailing words and bytes. The checksum lives only in memory. `gfx-vk-hash-chunks`
tests individual byte changes across a chunk boundary, an unaligned base and a short final chunk. For the
total time spent checking for CPU writes, add the page-check time and the hash time in the two `vk tex` lines.
See the [measurements](../../research/pool-mirrors-old-and-totk.md#texture-change-detection-and-mirror-fills-2026-12-17).

### Texture addresses

The texture lock protects a compact array sorted by storage start. Equal addresses keep the most
recent description first. A lookup still checks the complete shape, format compatibility and tiling.
Each entry records the last byte it covers and the largest last byte seen so far. Binary search for
the first prefix reaching a write finds even a long earlier range that spans several smaller images.
Stop at the first start beyond the write. A new image, a write and a pool release use the same index.
Host writes extend the dirty interval without resetting an outstanding GPU sequence.

Only index entries move. Images and their view pointers stay at stable addresses. A pool release
unlinks each eligible entry before the completion thread can free it. Ranges still owned by another
pool stay live. `gfx-vk-tex-index` checks the searches against a direct scan through insertion and
removal, including overlapping, equal, empty and end-of-address-space queries. Run
`gfx-vk-tex-release`, `gfx-vk-view-ids` and the prefetch tests for the Vulkan lifetime checks.

### Transfers, reports and events

A first full-colour `ClearTexture` can transition its backing image directly from undefined to general
without gathering guest pages, hashing or uploading them. The region must start at the origin and
match the exact XY extent, with all colour channels. A copy view describes a single layer, so the
command's layer count is compared with the **storage**. This path requires a fresh single-level 2D
colour image, matching format, base level and layer zero, every layer covered, no pending write,
no decoded ASTC and transfer-destination support. The normal clear and its barrier still run.
`gfx-vk-first-clear` reads back nonzero data after full, partial, layered, subview and mip tests.
[Measurements](../../research/rendering-performance-20261217.md#first-clear-of-a-texture).

Blits convert pixels using the NVN source and destination view formats. Vulkan takes images for this operation,
so when a view reinterprets the backing image, the transfer uses an image in the view's format and copies the
affected region as raw bits before reading or after writing. Each texture retains its transfer image for reuse.
The same source handling applies to frame traces and presentation. The Adventure prologue uses this to copy
its sRGB frame to a packed R11G11B10F pause background on storage previously used for sRGB.

The `r11-blit-dst` capability checks optimal tiling before a conversion to R11G11B10F. When the
format lacks `BLIT_DST`, `vk_blit.c` draws a triangle over the destination rectangle with blending off.
The copy views have identity swizzles. Sampling the source decodes sRGB where appropriate. The colour
attachment packs the result into the original storage. The filter and signed rectangles preserve scaling
and mirroring. The attachment loads the existing image. The copy invalidates cached graphics state,
so the next draw restores its pipeline, descriptors, dynamic state and vertex strides. The replay thread
owns the pipeline and samplers until shutdown. Descriptor sets belong to the submission.
This path requires distinct, single-sample 2D colour subresources at the views' base layers, a filterable
source for linear copies and a renderable destination. Unsupported shapes are logged and skipped.

Run `gfx-vk-replay` with `--vk-validation 1`. Check sRGB decoding, packed RGB unit values, a scaled
and mirrored partial copy, untouched neighbours, a one-pixel conversion back to RGBA8 and the first
textured draw after the copy. Check `vk caps: r11-blit-dst` to see which route ran.

`vk_exec_xfer.c`: copies, clears, fills and uniform updates run outside a render pass (the open one is closed), each
followed by a full memory barrier; clears of the current targets stay inside the pass (`vkCmdClearAttachments`).
That call writes all eight stencil bits. The game clears the stencil of a court's scene with mask 0xF0, so the four low
bits must stay: `vk_stencil_clear.c` draws the rectangle with the stencil replaced under the mask, in a pass of its own.
A layered target still has all bits cleared (logged once; the game does not do it).
Counter reports, `ReportValue` and `SignalEvent` are written by the completion thread once the GPU finished the job,
as the console's GPU writes them when it gets there; the front end's syncs only signal after that. Timestamps are the
front end's clock. Every range the GPU writes is told to the pools (`vk_pool_wrote`), which is what keeps mirrors and
copies right (`vk-memory.md`).

### Indirect draws

Direct indexed draws, indirect indexed draws and converted index lists share the index binding recorded in
the current command buffer. Resolve the index span first so pool read tracking and alignment checks still run.
Emit `vkCmdBindIndexBuffer` whenever the resolved buffer, byte offset or index type changes. The first indexed
draw in each new command buffer always binds. The end-of-run `index buffers` line counts repeated bindings
and total requests. The GPU replay checks a direct uint16 draw, an indirect draw at a different offset and
a direct uint32 draw at that same offset by reading back three separately drawn strips.

In a 126-second Free Play run at 2560×1440 on Windows (i9-11900K, RTX 5080, 2026-12-14), counting before
enabling reuse found 1,041,818 identical requests out of 9,459,543 (11.0%). Each hit avoids recording one
Vulkan command. This count covers the whole route from startup through the match.
With reuse enabled the same route skipped 1,059,523 of 9,781,013 requests. During 33 seconds of play,
recording averaged 7.53 ms (7.95–8.01 ms across three controls). Presentation averaged 59.97 FPS with one
expired or replaced slot (59.98–60.00 FPS and zero in the controls). The one enabled run establishes how
many commands were saved. It does not establish an improvement in frame pacing.

`vk_exec_indirect.c`: `DrawArraysIndirect`, `DrawElementsIndirect` and the `MultiDraw...IndirectCount` forms go
through the same draw path as the direct ones (pipeline, descriptors, dynamic state) and end in
`vkCmdDraw(Indexed)Indirect(Count)` on the game's memory: the GPU reads the arguments, and the number of draws, where
the game or an earlier dispatch of the same submission wrote them. NVN's records (`NVNdrawArraysIndirectData`,
`NVNdrawElementsIndirectData`) are Vulkan's `VkDrawIndirectCommand` and `VkDrawIndexedIndirectCommand` word for word.
The ranges are bound as a read-only binding is (`vk_pool_read`): the mirror, or the import where the GPU wrote
(`vk-memory.md#mirrors`), so arguments a dispatch wrote are read where it wrote them; the index buffer runs to the
end of its pool (the count is the GPU's). The vertex program reads the base instance as `gl_BaseInstance`
(`sm86-interface.md`), so a record's own base instance reaches it. What a draw needs from the device is decided first
(`vk_indirect_plan`): quads (their indices are rebuilt on the CPU) and 8-bit indices without `index-uint8` are not
drawn and logged once; without `multi-draw-indirect` each record is its own command; without `draw-indirect-count`
the count forms are not drawn (`vk-caps.md`). Ported from the old project's `op_draw_idx_ind` and
`op_draw_ind_multi` (`THIRD_PARTY_NOTICES.md`). The end of a run logs the indirect draws, the records at most, those
with a GPU count and those not drawn.

### The frame trace

`--vk-trace N` logs what the back end did with each command of frame N (each draw's shaders, targets, viewport,
vertex count and attributes, which view each sampler binding read and its sampler state; copies, clears, reports)
and, at its present, saves every texture the frame used as PNG under the shot folder
(`<run>-trace-fN-vID-<use>.png`, alpha and depth separately); a GPU timestamp at each pass, dispatch and draw gives
the 20 longest intervals. `--vk-trace-pixel x,y[,key]` adds one pixel's colour and depth after every draw, and the
uniform banks of the fragment shader whose key starts with `key`. Debugging only: the traced frame is slow.

For a camera cut, `--shots 600-620 --vk-trace-shots 1` records commands, view dimensions, formats and guest
storage alongside each selected final screenshot. Use `frame_passes.py RUN.log --frame 612` to inspect one present.
`--vk-trace N` adds the individual texture PNGs, GPU timestamps and optional pixel history for frame N.

`uv run python tools/gfx/frame_passes.py RUN.log` prints a TSV of the first traced frame through its present.
Consecutive draws with the same logged colour slots, depth attachment, rectangles, extent, composite role and
reported write/test state share a row. Use `--per-draw` to see reads within such a group. The draw bindings appear
before their draw in the log.
The table gives depth tests and sampler reads, colour slots with an enabled write mask, depth writes and texture
transfer endpoints. Storage image bindings have their own column because the trace gives no access direction for them.
The extent is the render area for draws, the view size for transfers and the workgroup counts for dispatches.
The viewport is the guest's first viewport, without scissor clipping. The device viewport and scissor columns give
slot zero as recorded on the Vulkan command buffer. A negative viewport height flips Y. The role column marks the
recognised game scene composite using the same shader check as the FXAA option. Older traces leave these columns
empty. A draw's geometry, depth and stencil can further restrict the pixels it writes.

For each possible write the final column identifies the next later row with an observed read of the view. A candidate
alias is marked `alias?` when two dumped views have identical guest storage ranges, extents and first layers. The
colour dumps omit the complete mip range. The first four colour slots, the limited set of dumped views and the
absence of per-pixel coverage, stencil operations and blend reads bound what can be inferred from an older trace.
Several draws may contribute to the same later read. An empty link means the log gives no later matching read.

### A lost GPU

A lost device (`VK_ERROR_DEVICE_LOST`, or `VK_ERROR_UNKNOWN`, which AMD's Windows driver answers after it reset a hung
GPU) ends the run with a report: the driver's fault addresses and codes
(`VK_EXT_device_fault`), the vendor's binary dump beside the log (`<log>-gpu-fault.bin`; on NVIDIA an Aftermath dump
after a 56-byte header) and, with `--vk-serial 1` (each job waited for after its submission), the job and the
programs it drew with. There is no automatic device rebuild (see "What we do the same and where we differ").

### A submission refused for memory

`vkQueueSubmit2` can answer that the device or the PC is out of memory; the submission's commands, semaphores and fence
are then as they were. `vk_submit` makes it again every 20 ms for up to five seconds, as the work already on the GPU gives
memory back when it ends, and logs how long it took. Any other error is returned at once. The method is mkw-recomp's (MIT,
c4e7219f), seen there on AMD cards of 6 to 8 GB; here only the self-test has run it (`present-submit-retry`).

### Settings applied at once

Six of the back end's settings can be changed from the settings menu while the game runs (`ui.md`); each has an
applier (`settings.md#appliers-and-capabilities`) that sets the copy its module reads at each use, so the change
takes effect at the next use, and logs the module's counter at that moment ("so far ..."), which the end of the run
gives again:

| Setting | Applier, copy | From when | Counter (change line, end of run) |
|---|---|---|---|
| `present-mode` | `vk_present.c` `on_present_mode`: `g_o.present_mode`, and the swapchain made again with the mode it picks | the next picture shown | `vk present: swapchain ..., MAILBOX` (or `FIFO`, `FIFO_RELAXED`, `IMMEDIATE`) with the setting and why (`vk-present.md#present-mode`) |
| `fullscreen` | `vk_present.c` `on_fullscreen`: the window's mode, changed on the present thread | the next picture shown | `vk present: the window is full screen ...`, then the swapchain's extent (`vk-present.md#full-screen`) |
| `vk-indirect-draws` | `vk_live.c` -> `vk_indirect_set` (`vk_exec_indirect.c`) | the next indirect draw recorded | indirect draws, not drawn |
| `vk-viewport-fix` | `vk_live.c` -> `vk_viewport_fix_set` (`vk_exec_draw.c`) | the next draw's viewports | draws past the limits fixed, kept inside them |
| `vk-mem-trim` | `vk_live.c` -> `vk_mem_trim_set` (`vk_mem.c`) | the next sweep | upload arena chunks and blocks given back |
| `vk-serial` | `vk_live.c` -> `vk_sync_serial_set` (`vk_sync.c`) | the next job | jobs waited for at once |

What a change leaves as it was: a draw already recorded keeps its plan; NVIDIA's diagnostic checkpoints
(`vk_caps.c`) exist only when the run started with `vk-serial` on. `vk-device`, `vk-unwritten-inputs`,
`vk-pools-lazy` and `vk-tex-prefetch` need a restart (the device, programs already compiled, pools already imported,
the helpers started with the back end). `vk-translate` and
`vk-validation` have no menu row since plano-23 (tools of a development PC: `settings.md#the-advanced-tab`); they
are read once at the start, from the command line or the environment. Each change's proof in a game run:
`docs/tested/settings.md`.

### The end of a run

`be_finish` waits (bounded) for the queued jobs, stops the threads, saves the pipeline cache and logs the run's
numbers: shaders loaded and translated, pipelines made and their time, GPU memory held, GPU work per frame, frame
times, validation messages, mirrors or copies. A fatal error on one of the back end's own threads ends the run without
waiting for the GPU (waiting would wait for itself).

A closed window ends the run from a thread of its own. The presenter observes the [close flag](window.md#window-thread)
and calls `vk_backend_window_closed`, which starts `vk-close` to run the configured `on_close`
(`app/main.c`: the process exit, as `--seconds` ends it). So the end of the run never runs on `vk-present`: from there
it would be on one of the back end's own threads and return before the pipeline cache is written. That was the case
until 2026-12-08: 9 of 9 runs the owner ended by closing the window saved no cache, and the next start made its 775
pipelines again (4.6 s; `docs/dev/symptoms.md`). `vk_present_close()` asks the same close with no window (the
self-test `gfx-vk-window-closed`).

## What the console does

The game records NVN commands into command memory and its driver turns them into the GPU's methods; the GPU executes
them in order against the console's unified memory, where the CPU's bytes and the GPU's are the same bytes. Reports
and events are written by the GPU as it reaches them; the display shows a presented texture at the next 60 Hz slot.

## What we do the same and where we differ

- Same: stream order, state persistence, the driver's bank layout, the moment reports and events become visible
  (after the work before them), the game's own resolution (2560x1440 here) and picture: no upscaler, no resolution
  override, no HDR; frame generation only when the player turns it on (`vk-framegen.md`).
- Memory: the console's GPU reads the CPU's bytes directly; here pools are imported host memory, with device-local
  mirrors on a discrete GPU, or device copies when the driver cannot import (`vk-memory.md`), measured on the court:
  ~21 ms of GPU work a frame read in place over PCIe, ~2 ms with mirrors.
- Ordering: a full memory barrier wherever a pass ends: correct, coarser than the console. Between dispatches only where
  the game asks (`#barriers`).
- Pipelines earlier runs listed are made on background threads at the start, before their draws
  (`vk-pipelines.md#made-ahead`); the others on the replay thread on first use: with the list the practice route's
  replay thread spent 7-15 ms on pipelines, 186-381 ms without it and with an empty cache (2026-12-08).
- A lost GPU is reported, not recovered: `ARCHITECTURE.md` section 8 asks for one automatic device rebuild, not
  written in this phase.

## Options

| Option | What it does |
|---|---|
| `--gpu vulkan` | this back end (`null` without a GPU) |
| `--vk-devices` | lists the Vulkan devices and the table's verdict on each, then exits |
| `--vk-device N` | draws with device N of that list (-1: automatic) |
| `--vk-validation 1` | the Khronos validation layer (slow) |
| `--vk-pools auto\|import\|mirror\|copy` | how the GPU reads the game's pools (`vk-memory.md`) |
| `--vk-shaders`, `--vk-translate` | where translated shaders are and what a missing one does (`vk-shaders.md`) |
| `--vk-cache-dir` | the pipeline cache's folder (`vk-pipelines.md`) |
| `--vk-cache-autosave 0` | the pipeline cache written at the end of the run only, as before 2026-12-08 (default 1: also saved during the run, `vk-pipelines.md#saved-during-the-run`) |
| `--vk-prewarm 0` | no pipeline key list read or written and no pipeline made ahead, as before 2026-12-08 (default 1: `vk-pipelines.md#made-ahead`) |
| `--vk-shader-preload 0\|1` | read the shader packs and load every translation at the start on background threads (default 1; `vk-shaders.md#loaded-at-the-start`) |
| `--vk-prewarm-threads N` | threads that make pipelines ahead (default 0: half the logical processors less one, 1 to 6) |
| `--vk-prewarm-shipped 0` | only this PC's key list made ahead, as before 2026-12-11 (default 1: the shipped list's pipelines too, `vk-pipelines.md#the-shipped-list`) |
| `--vk-pipeline-states FILE` | the shipped pipeline list (default `@assets/pipeline-states/pipeline-states.txt`; `pipeline-states.txt` beside the program when that is not there) |
| `--upscaler game\|dlss\|fsr\|copy` (old name `--vk-view-provider`, whose `off` is `game`) | the game's own picture (default), DLSS or FSR for verified scene inputs, or the 1:1 diagnostic, after restart; with `--upscale-quality`, `--dlss-model`, `--upscale-sharpness` (`#the-upscaler-row`) |
| `--temporal-inputs off\|camera` | development: the scene producer (`#the-scene-producer`); default off |
| `--court-lines 0\|1` | [integrate coverage of thin court markings](#court-lines), default on |
| `--vk-trace N`, `--vk-trace-pixel` | the frame trace |
| `--vk-serial 1` | each job waited for: names the job a lost GPU failed in (slow) |
| `--vk-skip KEYS` | debugging: draws with shaders whose keys start so are not drawn (logged) |
| `--vk-viewport-fix 0`, `--vk-viewport-max N` | a viewport past the device's limits kept inside them, as before 2026-12-08; the limit taken as N (`vk-caps.md#viewport-limits`) |
| `--vk-indirect-draws 0` | indirect draws not drawn, as before 2026-12-08 (to compare pictures; default 1) |
| `--window`, `--present-mode` (old name `--vsync`), `--shots`, `--shot-dir` | presenting (`vk-present.md`) |

## How to test it

- Self-tests (`--selftest`, no game, any Vulkan device; skipped with the reason without one): `gfx-vk-swizzle`
  (the block-linear order both ways), `gfx-vk-replay` (`replay.md#the-self-test`: a synthetic capture of three
  frames drawn, copied and read back, CPU writes between frames, reports and events), `gfx-vk-import` and
  `gfx-vk-window-closed` (the close asked of the present thread ends the run on a thread that is not the back end's,
  the pipeline cache file exists afterwards and the driver takes it at the next start), `gfx-vk-cache-autosave`
  (`vk-pipelines.md#saved-during-the-run`), `gfx-vk-shader-by-key` (`vk-shaders.md#how-to-test-it`) and
  `gfx-vk-view-ids` (view addresses across later ids, independent colour and shadow lookups, and
  the depth fallback's array and cube views, `#textures` and `#samplers`) and
  `gfx-vk-prewarm` (`vk-pipelines.md#made-ahead`) and `gfx-vk-viewport-fix` (a vertex program alone drawing through
  a viewport past a limit set to 64: the quad where the game's viewport puts it, off the target with the correction
  off, `vk-caps.md#viewport-limits`); without a
  GPU, `gfx-vk-spirv` (`runtime/tests/test_vk_parts.c`, `vk-pipelines.md#how-to-test-it`) and `gfx-vk-indirect`
  (an indirect draw's plan on made-up capabilities: record sizes, strides, ranges, the three forms, refusals) and
  `gfx-vk-viewport` (a viewport past the limits: the clip-space correction puts every point where the game's
  viewport does) and `gfx-vk-pipe-keys` (the pipeline key list's format, `vk-pipelines.md#the-key-list`) and `gfx-vk-caps` (the capability table's answers on made-up devices, `vk-caps.md#how-to-test-it`). The gate
  runs them and `gfx-vk-replay` again under the validation layer, which must report nothing.
  `--selftest=gfx-vk-replay --vk-pools copy|mirror|import` runs the replay in each pool mode.
- The scene producer without a GPU: `gfx-vk-scene-recognition` (`runtime/tests/test_vk_scene.c`) draws frames shaped
  like the court's (shadow, crowd on c13, camera on c5, a geometry stage, the lighting rectangle on c10, a full-screen
  pass, transparents, bloom, tone map, composite, a HUD on S) through the hooks: nothing in the frame that learns, the
  camera from the c5 draw and not the crowd, the host's negative viewport height, no jitter without a consumer or in
  the consumer's first frame, then exactly the crowd, camera, geometry and transparent draws jittered (never the shadow,
  the rectangle, the full-screen pass, post-processing or the HUD), the phase sequence, a small move continuous and a
  turn a cut, a history kept behind the menu, a step without a picture left out of the view, a valid camera without
  clip control and each refusal (no clear, no c5 writer, a retired texture)
  keeping the picture.
- The reduced view's arithmetic without a GPU: `gfx-vk-scale-maths` (`runtime/tests/test_vk_scene.c`): a scissor of
  the output in the render's pixels (the whole output the whole render, past the edges clamped, each edge to the
  nearest pixel, a 64-bit right edge, neighbours still touching, the same size unchanged) and the camera's reciprocal
  size (the display's becomes the render's, within 1e-5; another's stays), and the texture bias. `gfx-vk-scale-camera`: a view is taken with
  its camera known or still to come, refused with an unusable one, another layout or nothing to reduce.
- A replay of a 600-frame capture (`replay.md`).
- The live route to the main menu (`docs/dev/game/routes/main-menu-vk.txt`, about 80 s):
  `docs/dev/game/boot.md#routes`. Under validation the game runs about half as fast:
  `docs/dev/game/routes/main-menu-vk-validation.txt` waits for it.
- Devices and results: `docs/tested/README.md`.

## Known problems

- The practice court's grass (the shell program, right since the EXIT fix, `sm86-translator.md#exit`) has blades that
  look smeared along the court's depth axis next to the old project's picture. Open
  (`docs/dev/game/rendering.md#known-problems`).
- Render conditions (`SetRenderEnable` by a counter) and samples-passed counts are not evaluated: every draw is drawn
  and counters read 0. Evaluating them on the CPU was tried on 2026-12-08 (commit ce49f6c, taken out again): every
  condition measured read a report the GPU had not done when the replay reached it, so no draw was turned off and the
  pictures of the three routes were the same (`docs/dev/game/rendering.md#the-pictures-phase-5c`). Deciding them
  needs the comparison made on the GPU (`VK_EXT_conditional_rendering` reading a word a copy or a dispatch writes
  from the query results).
- A `samplerCube` binding over a 2D texture binds the dummy texture. In a match (2026-12-30) the game does so for its table
  of the lighting, a 256x256 texture, where it has set no environment cube, and only in draws into a 640x360 side view; the
  court and the players have their real cube. What the console reads there is not known, so black stays.
- Transform feedback is not translated (`sm86-translator.md#known-problems`).

## Code files

| File | Contents |
|---|---|
| `runtime/gfx/vk/vk_backend.c/.h` | the `GfxBackend`, the end of a run |
| `runtime/gfx/vk/vk_ctx.c`, `vk_load.c/.h`, `vk_fns.inc` | instance, device, validation, a lost GPU; loading Vulkan |
| `runtime/gfx/vk/vk_fsr.c`, `vk_fsr_view.c`, `vk_ffx.c/.h`, `vk_vendor_lib.c/.h` | FSR device negotiation, per-camera dispatch and local library discovery |
| `runtime/gfx/vk/vk_upscale.c`, `runtime/gfx/backend/gfx_upscale.c/.h` | the engines' status, sizes and capabilities for the menu (`#the-upscaler-row`) |
| `runtime/gfx/vk/vk_caps.c` | the capability table (`vk-caps.md`) |
| `runtime/gfx/vk/vk_sync.c` | jobs, the replay and completion threads, posts |
| `runtime/gfx/vk/vk_blit.c`, `vk_screen.c` | packed colour copies using a host graphics pipeline |
| `runtime/gfx/vk/vk_feedback.c` | the copy of a colour target its own draw samples |
| `runtime/gfx/vk/vk_stencil_clear.c` | a stencil clear that keeps the bits outside its mask |
| `runtime/gfx/vk/vk_exec.c`, `vk_exec_bind.c`, `vk_exec_xfer.c` | the replay: the handler table, state commands, descriptors, transfers |
| `runtime/gfx/vk/vk_exec_draw.c`, `vk_exec_state.c`, `vk_exec_trace.c` | the replay's draws (key, viewports, the draw); the state a draw records; its diagnostics |
| `runtime/gfx/vk/vk_view.c/.h`, `vk_view_pass.c/.h` | per-view provider lifecycle and copy, replay recognition through present |
| `runtime/gfx/vk/vk_xess.c/.h`, `vk_xess_internal.h`, `vk_xess_view.c` | Intel provider, device requirements, size queries and cameras |
| `runtime/gfx/vk/vk_scale.c/.h`, `vk_post.c/.h`, `vk_objects.c/.h`, `vk_ffx_storage.c` | Scene resolution, post-process resources, previous-position motion and FidelityFX format handling |
| `runtime/gfx/vk/vk_scene.c/.h`, `vk_scene_gpu.c` | the scene producer: view, camera, jitter, cuts; its GPU work (`#the-scene-producer`) |
| `runtime/gfx/vk/vk_court.c/.h` | [court markings](#court-lines) during geometry recording |
| `runtime/gfx/vk/vk_exec_indirect.c` | indirect draws |
| `runtime/gfx/vk/vk_viewport.c`, `vk_spirv_position.c` | a viewport past the device's limits; the position variant that corrects it (`vk-caps.md#viewport-limits`) |
| `runtime/gfx/vk/vk_state.c`, `vk_sampler.c` | NVN state objects; samplers |
| `runtime/gfx/vk/vk_tex.c`, `vk_swz.c`, `vk_astc.c`, `vk_format.c` | textures, block-linear order, ASTC, formats |
| `runtime/gfx/vk/vk_tex_index.c`, `vk_tex_index.h` | ordered texture storage and write range queries |
| `runtime/gfx/vk/vk_shader.c`, `vk_spirv.c`, `vk_pipe.c` | shaders, module variants, pipelines |
| `runtime/gfx/vk/vk_mem.c`, `vk_pool.c`, `vk_pool_lazy.c`, `vk_pool_copy.c`, `vk_pool_int.h` | device memory, arenas, pools; imports not made when the pool was; copy mode (`vk-memory.md`) |
| `runtime/gfx/vk/vk_present.c`, `vk_gputime.c` | presenting, GPU time (`vk-present.md`) |
| `runtime/gfx/vk/vk_trace.c` | the frame trace |
| `runtime/tests/test_vk.c`, `test_vk_parts.c` | the self-tests (on a device; without a GPU) |
| `runtime/tests/test_vk_scene.c`, `test_vk_scene_spv.h` | the scene producer's self-tests and their vertex programs |
