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
- `vk-present` shows frames (`vk-present.md`).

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
format (`formats_alias`: the game's sRGB and UNORM pair of its final picture).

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

### Counters and render conditions

`vk_exec_counter.c`. Samples passed (`NVN_COUNTER_TYPE_SAMPLES_PASSED`) is a running count on the queue:
`ResetCounter` zeroes it, every draw after it adds the samples that passed the depth and stencil tests, `ReportCounter`
writes the running value. Counted with Vulkan occlusion queries: after a reset the first draw of a pass begins one
(precise where the device has `occlusion-query-precise`), which ends with the pass, or at the next report or reset.
The game resets, draws what it tests, reports: counting stops at a report and starts again at the next reset; once the
game reports twice without a reset between them every draw is counted from then on. The queries closed since the last
report or reset form a segment, posted with the job (`VKP_SAMPLES`): the completion thread reads their results once
the GPU finished it, adds them to the running count (a reset zeroes it) and writes a report's `{count, time}`. A draw
the replay leaves out for a reason of its own while counting (a refused pipeline, a full query ring) makes that count
at least 1, so the object it tests stays visible; a draw the game itself turned off adds nothing, as on the console.
The ring's 4,096 slots are reset from the host by the completion thread (`host-query-reset`, which Vulkan 1.2
requires).

`SetRenderEnableConditional` is decided on the replay thread from the game's memory, not with
`VK_EXT_conditional_rendering` (which compares one 32-bit word with zero; NVN compares the counters at `addr` and
`addr + 16`: mode 0 draws when they are equal, mode 1 when they differ). A report not done yet (recorded earlier in
the same job, or in a job the GPU has not finished) reads as 0 when it is a timestamp's (its counter word is 0) and
as not known when it is a samples-passed count: such a condition, and one whose words are in no pool, draws, which
costs at most the work the condition would have saved. The reports not done yet are found by address in a table of
65,536 entries (the game reports hundreds of counters a frame and conditions on them later in the same submission;
a report missing from it would read an older count). Draws and dispatches under a false condition are not recorded.
Ported from the old project's `vk_exec_xfer.c` (`THIRD_PARTY_NOTICES.md`). The end of a run logs the reports, resets,
queries and the conditions' outcomes; the draws a condition turned off are counted in the `SetRenderEnable` line.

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
- Pipelines are made on the replay thread on first use (`vk-pipelines.md`), not on a worker: with the disk cache the
  practice scene's 324 take 32 ms in all, 230 ms with an empty cache, almost all inside the court's load screen.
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
| `--vk-trace N`, `--vk-trace-pixel` | the frame trace |
| `--vk-serial 1` | each job waited for: names the job a lost GPU failed in (slow) |
| `--vk-skip KEYS` | debugging: draws with shaders whose keys start so are not drawn (logged) |
| `--vk-viewport-fix 0`, `--vk-viewport-max N` | a viewport past the device's limits kept inside them, as before 2026-12-08; the limit taken as N (`vk-caps.md#viewport-limits`) |
| `--vk-occlusion 0` | samples-passed reports write 0 and render conditions are not evaluated, as before 2026-12-08 (default 1) |
| `--vk-indirect-draws 0` | indirect draws not drawn, as before 2026-12-08 (to compare pictures; default 1) |
| `--window`, `--vsync`, `--shots`, `--shot-dir` | presenting (`vk-present.md`) |

## How to test it

- Self-tests (`--selftest`, no game, any Vulkan device; skipped with the reason without one): `gfx-vk-swizzle`
  (the block-linear order both ways), `gfx-vk-replay` (`replay.md#the-self-test`: a synthetic capture of three
  frames drawn, copied and read back, CPU writes between frames, reports and events) and `gfx-vk-import`; without a
  GPU, `gfx-vk-spirv` (`runtime/tests/test_vk_parts.c`, `vk-pipelines.md#how-to-test-it`) and `gfx-vk-indirect`
  (an indirect draw's plan on made-up capabilities: record sizes, strides, ranges, the three forms, refusals) and
  `gfx-vk-counter` (the reports not done yet, the condition, the running count, when draws are counted) and
  `gfx-vk-viewport` (a viewport past the limits: the clip-space correction puts every point where the game's
  viewport does). The gate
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
- A render condition on a samples-passed report the GPU has not done when the replay reaches it draws. In this game
  that is every condition measured (`docs/dev/game/rendering.md#the-pictures-phase-5c`): its report was made earlier
  in the same submission or in one still on the GPU (which of the two was not traced), so no draw is turned off and
  the GPU work the conditions would save is not saved.
  Deciding them needs the comparison made on the GPU (`VK_EXT_conditional_rendering` reading a word a copy or a
  dispatch writes from the query results), not written.
- A `samplerCube` binding over a 2D texture binds the dummy texture.
- Transform feedback is not translated (`sm86-translator.md#known-problems`).
- `?` boxes in a few texts come from the stand-in font (`fonts.md`), not from this back end.

## Code files

| File | Contents |
|---|---|
| `runtime/gfx/vk/vk_backend.c/.h` | the `GfxBackend`, the end of a run |
| `runtime/gfx/vk/vk_ctx.c`, `vk_load.c/.h`, `vk_fns.inc` | instance, device, validation, a lost GPU; loading Vulkan |
| `runtime/gfx/vk/vk_caps.c` | the capability table (`vk-caps.md`) |
| `runtime/gfx/vk/vk_sync.c` | jobs, the replay and completion threads, posts |
| `runtime/gfx/vk/vk_exec.c`, `vk_exec_bind.c`, `vk_exec_xfer.c` | the replay: state, draws, descriptors, transfers |
| `runtime/gfx/vk/vk_exec_indirect.c` | indirect draws |
| `runtime/gfx/vk/vk_exec_counter.c` | samples-passed counts, render conditions |
| `runtime/gfx/vk/vk_viewport.c` | a viewport past the device's limits (`vk-caps.md#viewport-limits`) |
| `runtime/gfx/vk/vk_state.c`, `vk_sampler.c` | NVN state objects; samplers |
| `runtime/gfx/vk/vk_tex.c`, `vk_swz.c`, `vk_astc.c`, `vk_format.c` | textures, block-linear order, ASTC, formats |
| `runtime/gfx/vk/vk_shader.c`, `vk_spirv.c`, `vk_pipe.c` | shaders, module variants, pipelines |
| `runtime/gfx/vk/vk_mem.c`, `vk_pool.c` | device memory, arenas, pools (`vk-memory.md`) |
| `runtime/gfx/vk/vk_present.c`, `vk_gputime.c` | presenting, GPU time (`vk-present.md`) |
| `runtime/gfx/vk/vk_trace.c` | the frame trace |
| `runtime/tests/test_vk.c`, `test_vk_parts.c` | the self-tests (on a device; without a GPU) |
