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

### Loading Vulkan

`vk_load.c` opens the system's loader (`vulkan-1.dll`, `libvulkan.so.1`) at run time and loads the entry points by
name (`vk_fns.inc`), so the executable starts, runs the null back end and its self-tests on a PC without Vulkan. A
missing loader is a clear error only when `--gpu vulkan` is asked for.

### Threads

Guest threads only copy and queue (`vk_backend.c`): a submission's records are copied into a job, a present becomes a
job of its own, objects are noted for the replay thread to make on first use. Every job takes the next value of one
timeline semaphore when it is queued; that value is the front end's fence. Three threads of the back end:

- `vk-replay` records each job into a command buffer, in queue order, and submits it with a signal of its value;
- `vk-complete` waits for the values in order, writes what the CPU must see after the GPU's work (`VkPost`: counter
  reports, timestamps, events, copy mode's write-backs), hands the job's command buffer, descriptor pools and arenas
  back and publishes the value as completed;
- `vk-present` shows frames (`vk-present.md`);
- `vk-close`, only when the window is closed: ends the run (below, "The end of a run");
- `vk-cache-save`, below normal priority: saves the pipeline cache during the run (`vk-pipelines.md#saved-during-the-run`).

Lock order and every wait between threads: `runtime/gfx/README.md`. A back end made again in the same process (the
self-tests make several) starts its queues, counters and its one-shot command buffer from nothing (`vk_sync_start`).

### Replay

`vk_exec.c` turns a job's NVN commands, in stream order, into one Vulkan command buffer: one handler per command (a
table by procedure id; a command without one is logged once by name and has no effect). State commands write the
replay state, which persists across submissions as the console's GPU state does. A draw turns the state into a
pipeline key (`vk-pipelines.md`), a descriptor set and dynamic state, opening a render pass on the current targets
when none is open. A pass closes when the targets change, at a barrier, before a transfer outside it and at the end
of the job, each time with a full memory barrier: coarse ordering that is always correct. At the start of each job
the pools' mirrors or copies are brought up to date (`vk-memory.md#mirrors`).

### State

The game binds NVN state objects by value; their bytes are the console driver's own encoding. `vk_state.c` holds the
table of where each field is, measured by running the game's driver (`tools/survey/nvn_state_layout.py`, which also
checks the table), and maps NVN enums to Vulkan's. Everything Vulkan 1.3 can set at draw time is dynamic state.

### State sent when changed

A draw's state goes to the command buffer as 26 calls (the dynamic state's 25 `vkCmdSet*` and the pipeline bind) and
one vertex buffer bind per stream it reads plus the default attribute's. With `--vk-dyn-diff 1` (the default) the
draw's values are recorded first, through the same code that makes the calls with 0 (`vk_exec.c` `dynamic_state`,
`bind_vertex_buffers`, a `Sink` that records instead of calling), and `send_changed` makes only the calls whose value
the command buffer does not hold already (`VkRec.held`: what this recording sent, empty at its start). That record
stays true because every graphics pipeline has the same dynamic states (`vk_pipe.c`), so binding another one keeps
them; dynamic rendering's passes and barriers do not reset them; a compute bind is another bind point; and only
`vk_exec.c` makes these calls. `--vk-dyn-diff 0` makes every call at every draw, as before 2026-12-08.

`--vk-dyn-diff 2` (check) makes every call as 0 does, takes 1's decisions beside them without making its calls, and
compares field by field what the command buffer would then hold with the draw's state (`held_wrong`, written apart
from the comparison 1 decides with); a draw that 1 would have drawn with a stale value is counted and the first one
logged. Proven on purpose: with the comparison made to say "the same" for every call, 1 drew `gfx-vk-replay`'s pictures
wrong and 2 found 5 draws (2026-12-08). The end of the run logs the calls and how many of them 1 does not make.

Measured on 2026-12-08 (i9-11900K, 64 GB, RTX 5080, NVIDIA 621.47, Windows 11, 2560x1440; this change on
c9eafc9; `tools/gfx/hw_measure.py` routes in a window, `--audio null`, a copy of the save; runs with 0 and 1
interleaved). The replay thread's CPU time (`<log>-cpu.tsv`) over the draws of the run:

| route | state calls at draws with 1 | not made | CPU time a draw, 0 | 1 |
|---|---|---|---|---|
| tournament (150 s, 3 runs a side) | 214.7-220.9 million | 90.8-91.0 % | 4.99, 4.79, 5.18 µs | 4.80, 4.68, 4.96 µs |
| practice (100 s, 2 runs a side) | 192.4-192.9 million | 87.2 % | 4.76, 4.56 µs | 4.31, 4.39 µs |

All runs of a side together: 3.4 % less on the tournament, 6.7 % on the court. The court's third pair ran after the
display went off, which held windowed presents to about four a second, and is left out. A 600-frame replay of the boot
(the intro movie, about 37 draws a frame) left out 92.4 % of 583,303 calls; off-screen without V-Sync its recording
took 437.9 ms with 0 and 434.1 ms with 1 (medians of 5), a difference inside the runs' spread. The replay's frames 100,
300 and 599 were the same pictures in every run with 0, 1 and 2; the route shots differ from run to run with the
game's timing, no more between 0 and 1 than between two runs of one value (mean absolute difference 4.1-8.1 against
6.6-8.6 of 255 on the tournament). The replay with 1 under `--vk-validation 1`: 0 messages. The check (2) over the
practice, tournament and adventure routes, off-screen (`--window 0`, after the display went off), compared 143.1,
180.6 and 89.7 million calls: none that 1 would have left stale.

### Banks and descriptors

`vk_exec_bind.c` makes each draw's or dispatch's descriptor set: the constant banks the translated shader reads
(`sm86-interface.md`), storage buffers, textures and images. The banks the back end makes itself (the driver's banks
0 and 2, the shader's own constants in bank 1, which the front end keeps: `nvn-objects.md#programs`) are written at
record time into the job's banks arena
(device-local host-visible memory first: `vk-memory.md#upload-arenas`), with the values the replay state holds at that
command. The game's uniform buffers (bank 3 + k) and storage buffers (their `{address, size}` read from the driver
bank) are bound as ranges of their pool's buffer: the mirror when the binding only reads, the import when the shader
writes it (`vk-memory.md#mirrors`). A read-only range the device's offset alignment does not allow is copied into the
arena instead; a written one is skipped (logged).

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

### Window origin

NVN's window origin mode decides whether NDC +1 is the top or the bottom row. The device's mode (logged as
`vk: device modes`) is read once; in upper-left mode each viewport is flipped (`y + height`, negative height), which
Vulkan 1.1 allows. NVN's -1..1 depth mode uses `VK_EXT_depth_clip_control` (`vk-caps.md`). A viewport's depth
range outside 0..1 is clamped to it (`VK_EXT_depth_range_unrestricted` is not used).

### Samplers

`vk_sampler.c` makes a `VkSampler` per distinct sampler state on first use. The comparison is on exactly when the
shader samples through a Shadow type (Vulkan leaves a comparing sampler on a colour image undefined). Border colours
use `VK_EXT_custom_border_color` when present (else the nearest standard colour, logged); wrap modes Vulkan lacks
(GL's CLAMP, MIRROR_CLAMP) take the nearest edge mode (logged once).

### Textures

`vk_tex.c` makes a Vulkan image per texture storage (GPU address and shape) when a draw, copy or clear first uses
one of its views, and fills it from guest memory then, block-linear (`vk-formats.md#block-linear-order`) or pitch
linear. ASTC, which desktop GPUs cannot sample, is decoded to RGBA8 on the CPU at upload (`vk_astc.c`, ported:
`THIRD_PARTY_NOTICES.md`). From the moment the GPU writes an image (a target, a storage image, a copy or clear
destination) it is the texture and memory is not read again. A texture the GPU never wrote whose pool the CPU can
write is checked once a submission by a hash of its storage in 64 KiB chunks and changed chunks are uploaded again; a
host write (a movie picture) and a GPU write into its storage through a buffer mark it too. Textures over one storage
(same address, shape and tiling) whose colour formats have the same block size share one image, viewed in each
format (`formats_alias`: the game's sRGB and UNORM pair of its final picture). The views of each texture view id are
kept in pages of 1,024 ids that never move (`id_entry`): the replay thread holds pointers to an open pass's attachment
views while guest threads describe new ids (one array grown by `realloc` before 2026-12-08 freed them under it).

### Transfers, reports and events

`vk_exec_xfer.c`: copies, clears, fills and uniform updates run outside a render pass (the open one is closed), each
followed by a full memory barrier; clears of the current targets stay inside the pass (`vkCmdClearAttachments`).
Counter reports, `ReportValue` and `SignalEvent` are written by the completion thread once the GPU finished the job,
as the console's GPU writes them when it gets there; the front end's syncs only signal after that. Timestamps are the
front end's clock. Every range the GPU writes is told to the pools (`vk_pool_wrote`), which is what keeps mirrors and
copies right (`vk-memory.md`).

### Indirect draws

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

### A lost GPU

A lost device (`VK_ERROR_DEVICE_LOST`) ends the run with a report: the driver's fault addresses and codes
(`VK_EXT_device_fault`), the vendor's binary dump beside the log (`<log>-gpu-fault.bin`; on NVIDIA an Aftermath dump
after a 56-byte header) and, with `--vk-serial 1` (each job waited for after its submission), the job and the
programs it drew with. There is no automatic device rebuild (see "What we do the same and where we differ").

### The end of a run

`be_finish` waits (bounded) for the queued jobs, stops the threads, saves the pipeline cache and logs the run's
numbers: shaders loaded and translated, pipelines made and their time, GPU memory held, GPU work per frame, frame
times, validation messages, mirrors or copies. A fatal error on one of the back end's own threads ends the run without
waiting for the GPU (waiting would wait for itself).

A closed window ends the run from a thread of its own. The present thread sees the close (the window's events are
pumped there) and calls `vk_backend_window_closed`, which starts `vk-close` to run the configured `on_close`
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
  override, no HDR, no frame generation.
- Memory: the console's GPU reads the CPU's bytes directly; here pools are imported host memory, with device-local
  mirrors on a discrete GPU, or device copies when the driver cannot import (`vk-memory.md`), measured on the court:
  ~21 ms of GPU work a frame read in place over PCIe, ~2 ms with mirrors.
- Ordering: a full memory barrier wherever a pass ends: correct, coarser than the console.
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
| `--vk-prewarm-threads N` | threads that make pipelines ahead (default 0: half the logical processors less one, 1 to 6) |
| `--vk-trace N`, `--vk-trace-pixel` | the frame trace |
| `--vk-serial 1` | each job waited for: names the job a lost GPU failed in (slow) |
| `--vk-skip KEYS` | debugging: draws with shaders whose keys start so are not drawn (logged) |
| `--vk-dyn-diff 0\|1\|2` | a draw's state calls made at every draw, as before 2026-12-08 (0); only those the command buffer does not hold (1, the default); 2: as 0, with 1's decisions checked at every draw (`#state-sent-when-changed`) |
| `--vk-viewport-fix 0`, `--vk-viewport-max N` | a viewport past the device's limits kept inside them, as before 2026-12-08; the limit taken as N (`vk-caps.md#viewport-limits`) |
| `--vk-indirect-draws 0` | indirect draws not drawn, as before 2026-12-08 (to compare pictures; default 1) |
| `--window`, `--vsync`, `--shots`, `--shot-dir` | presenting (`vk-present.md`) |

## How to test it

- Self-tests (`--selftest`, no game, any Vulkan device; skipped with the reason without one): `gfx-vk-swizzle`
  (the block-linear order both ways), `gfx-vk-replay` (`replay.md#the-self-test`: a synthetic capture of three
  frames drawn, copied and read back, CPU writes between frames, reports and events), `gfx-vk-import` and
  `gfx-vk-window-closed` (the close asked of the present thread ends the run on a thread that is not the back end's,
  the pipeline cache file exists afterwards and the driver takes it at the next start), `gfx-vk-cache-autosave`
  (`vk-pipelines.md#saved-during-the-run`), `gfx-vk-shader-by-key` (`vk-shaders.md#how-to-test-it`) and
  `gfx-vk-view-ids` (a texture view stays where it is while later ids are described, `#textures`) and
  `gfx-vk-prewarm` (`vk-pipelines.md#made-ahead`) and `gfx-vk-dyn-diff` (the synthetic capture's pictures with each
  value of `--vk-dyn-diff`, calls left out with 1, none found wrong with 2: `#state-sent-when-changed`); without a
  GPU, `gfx-vk-spirv` (`runtime/tests/test_vk_parts.c`, `vk-pipelines.md#how-to-test-it`) and `gfx-vk-indirect`
  (an indirect draw's plan on made-up capabilities: record sizes, strides, ranges, the three forms, refusals) and
  `gfx-vk-viewport` (a viewport past the limits: the clip-space correction puts every point where the game's
  viewport does) and `gfx-vk-pipe-keys` (the pipeline key list's format, `vk-pipelines.md#the-key-list`). The gate
  runs them in both CPU variants and `gfx-vk-replay` again under the validation layer, which must report nothing.
  `--selftest=gfx-vk-replay --vk-pools copy|mirror|import` runs the replay in each pool mode.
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
  and counters read 0. Evaluating them on the CPU was tried on 2026-12-08 (commit 44b2e56, taken out again): every
  condition measured read a report the GPU had not done when the replay reached it, so no draw was turned off and the
  pictures of the three routes were the same (`docs/dev/game/rendering.md#the-pictures-phase-5c`). Deciding them
  needs the comparison made on the GPU (`VK_EXT_conditional_rendering` reading a word a copy or a dispatch writes
  from the query results).
- A `samplerCube` binding over a 2D texture binds the dummy texture.
- Transform feedback is not translated (`sm86-translator.md#known-problems`).

## Code files

| File | Contents |
|---|---|
| `runtime/gfx/vk/vk_backend.c/.h` | the `GfxBackend`, the end of a run |
| `runtime/gfx/vk/vk_ctx.c`, `vk_load.c/.h`, `vk_fns.inc` | instance, device, validation, a lost GPU; loading Vulkan |
| `runtime/gfx/vk/vk_caps.c` | the capability table (`vk-caps.md`) |
| `runtime/gfx/vk/vk_sync.c` | jobs, the replay and completion threads, posts |
| `runtime/gfx/vk/vk_exec.c`, `vk_exec_bind.c`, `vk_exec_xfer.c` | the replay: state, draws, descriptors, transfers |
| `runtime/gfx/vk/vk_exec_indirect.c` | indirect draws |
| `runtime/gfx/vk/vk_viewport.c` | a viewport past the device's limits (`vk-caps.md#viewport-limits`) |
| `runtime/gfx/vk/vk_state.c`, `vk_sampler.c` | NVN state objects; samplers |
| `runtime/gfx/vk/vk_tex.c`, `vk_swz.c`, `vk_astc.c`, `vk_format.c` | textures, block-linear order, ASTC, formats |
| `runtime/gfx/vk/vk_shader.c`, `vk_spirv.c`, `vk_pipe.c` | shaders, module variants, pipelines |
| `runtime/gfx/vk/vk_mem.c`, `vk_pool.c` | device memory, arenas, pools (`vk-memory.md`) |
| `runtime/gfx/vk/vk_present.c`, `vk_gputime.c` | presenting, GPU time (`vk-present.md`) |
| `runtime/gfx/vk/vk_trace.c` | the frame trace |
| `runtime/tests/test_vk.c`, `test_vk_parts.c` | the self-tests (on a device; without a GPU) |
