# NVN objects

## What it is

The NVN2 front end (`runtime/gfx/nvn/`): the runtime is the game's graphics driver
(`docs/decisions/0007-graphics-at-nvn2.md`). It hands the game an address for each of the driver's 726 procedures,
keeps the objects that need host state (device, memory pools, textures, descriptor pools, programs, queues, syncs,
windows, command buffers), records commands, and gives a back end plain data only (`gfx-backend.md`). How recorded
work becomes frames is `frame-pipeline.md`.

## How it works

### Object model

The game allocates every NVN object with its SDK's sizes and passes its address. Two kinds (`nvn_obj.h`):

- **Plain data** the driver only formats: builders, state objects (blend, channel mask, color, depth-stencil,
  multisample, polygon, vertex attribute and stream), texture views, `NVNbuffer`, `NVNevent`, `NVNsampler`, the DLSS
  and dirty-tile-map parameters. The game gets the driver's own lifted procedures for them (kind D), so their bytes
  are the console's.
- **Host objects**: device, memory pool, texture, texture pool, sampler pool, program, queue, sync, window, command
  buffer. The guest object holds an 8-byte tag `{magic, id}` at a fixed offset (+0; +0x48 in a command buffer, whose
  +0 and +8 are the command cursor and end that the game's inlined SDK code reads; +0x210 in a window). The record
  lives in a table of the runtime (`nvn_obj.c`), so it never outgrows the SDK's object size, and a copy of the object
  (engines copy textures by value) still reaches it. A finalized object's id is stale and fatal.

Besides the tag, a host object writes the driver's fields that the driver's own code reads elsewhere: a memory pool's
flags (+0x10), GPU address (+0x18), CPU mapping (+0x30) and size (+0x38), read by the D procedures of `NVNbuffer` and
`NVNevent`; a window's native window, crop, counts, interval, HDR metadata and textures (`frame-pipeline.md#presenting`);
a device's flags at +0x8.

### Procedures

`runtime/gfx/nvn/nvn_names.inc` lists every procedure of the driver, sorted, with its kind:

| Kind | Count | What the game gets |
|---|---|---|
| D | 381 | the driver's own lifted function in `sdk` (its address from `procs.tsv`, `#the-probe`) |
| H | 272 | a host function `nvn_h_<name>` of the front end (`NVN_HOST(...)` in a `.c` file, or a command recorded by its signature, `nvn_cmd_sig.inc`), counted per call |
| T | 73 | a trap: a host function that ends the run with the procedure's name and its caller |

`tools/survey/nvn_names.py` writes the file from the survey and the sources by fixed rules (H: a host function exists;
D: a pure procedure of a plain-data family, or one of the listed procedures of host objects whose driver code reads
only its arguments; T: the rest) and `--check` (a gate step) fails when the file is unsorted, a host function is not H,
or a kind differs from the rules. `nvn_procs.c` serves `nvnBootstrapLoader` (an SDK override, `loader.md#sdk-overrides`)
and `nvnDeviceGetProcAddress` from the table: the address of a name, NULL for a name the driver does not have (the
console's answer). At exit `<log>-nvn.tsv` lists every procedure, its kind, whether the game asked for it and its host
calls.

The T procedures: ray tracing (acceleration structures, `DispatchRays`), DLSS networks and `EvaluateDlss`, mesh
shaders, device commands (`Begin/End/SubmitDeviceCommands`), the device message buffer's reading procedures, shading
rate images, exclusive scissors, workload priorities, compute and copy enables, program subroutines, GL sync interop.

### The driver's procedure table

On a Switch 2 the driver is compiled into the game's `sdk`. The game program's probe (`#the-probe`) and the
developer's survey `tools/survey/nvn_driver.py` find its table the same way: a pool of
NUL-terminated names without the `nvn` prefix (found from `"QueueFinish"`), a sorted table of u32 offsets into that pool
right after it, and a parallel run of relocated pointers to the functions (the one that `adrp`+`add` code references,
not the second table of trampolines of the same length). It writes `build/game/<version>/nvn/procs.tsv` (name, offset
in `sdk`, purity) with the `sdk` build id in its header; the runtime refuses a table of another build, and refuses
to start without one (`nvn: ... procs.tsv is missing`: the build or the setup's NVN step makes it).

### Pure accessors

A procedure is pure when every path from its entry ends in a return without a call, a system register, a global data
access or a tail call (`is_pure`): it computes from its arguments and the module's constants only. 452 of 726 are. Pure
procedures of plain-data families become D.

### Driver code the runtime runs

Five driver procedures that do call other code are still D, because running them over several inputs shows
they touch only their arguments: `nvnMultisampleStateGetSampleLocationsGrid`, the builder forms
`nvnTextureBuilderGetRawStorageClass`, `GetZCullStorageSize`, `GetSparseTileLayout`, and
`nvnQueueBuilderGetQueueMemorySize`, which may read the device's +0x8, +0xb4, +0xbc, +0x10c and +0x1dc0 (the host
device writes the builder's flags at +0x8 and leaves the rest zero, the driver's state without its debug layer). A read
of any other device field, of `.bss`, or a write outside the stack and the outputs fails the probe (and the survey).

### The device

`nvnDeviceInitialize` keeps a record and the builder's flags (`nvn_device.c`); a debug layer asked for is logged and not
run. Timestamps are host nanoseconds from the run's start (`GetCurrentTimestampInNanoseconds`; counter reports write
the same clock, so differences hold). Window origin and depth modes are kept for their getters. Fast-clear
registrations are counted and logged: they are a compression hint with no effect on results. The handle procedures
(texture, image, sampler, uniform-buffer handles) are the driver's own code: arithmetic on their arguments.

### Device information

`nvnDeviceGetInteger` answers from `build/game/<version>/nvn/devinfo.tsv`, which the probe writes by running the
driver's own `nvnDeviceGetInteger` for every item over a zeroed device: 180 items, API version 231.30. 163
are driver constants. 17 read the device object, which the console's driver fills from the GPU at run time; a binary
cannot give those, so they keep the values NVN1 gave (mkw-recomp's NVN1 table; an assumption, listed under
"Known problems"): items 0x17 (2), 0x18 (256), 0x2b (262144), 0x2d (2048), 0x37 (128), 0x38 (32), 0x3a (65536),
0x3d (16384), 0x3e (134217728), 0x3f (2048), 0x40 (16384), 0x41 (16384), 0x62, 0x7d, 0x87, 0x99, 0x9a (0).

### The probe

`mtf-recomp --nvn-probe[=DIR]` writes `procs.tsv` and `devinfo.tsv` into DIR (default `<game-dir>/nvn`) and exits: 0
when both are written and every check holds, 70 when not (a fatal runtime error: the log says which check;
`build.md#running`). A player's preparation has neither Python packages nor an emulator, so the tables come from the
game program itself, running the driver's lifted code; `tools/build/build.py` runs it, and so does the installer's
step runner (stage I3). It takes 0.2 s, boot included (2026-12-11, i9-11900K, the 1.1.1 copy).

**How it starts without the tables it makes.** The runtime reads the tables when the NVN front end's registrar runs
(`ovr_bind` in the boot) and refuses to start without them. In this mode `runtime/app/main.c` branches off before the
services, the GPU, the menu and `nvn_front_register`, so no registrar reads them; `boot_run` (`runtime/core/boot/boot.h`)
loads, links and seals the ExeFS modules and builds the dispatch table as for the game, and the main guest thread runs
the probe (`nvn_probe.c`) instead of `nn::init::Start`. No module initializer and no game code runs; only the driver
procedures the probe calls, each with `rt_call`.

**What it does**, in the survey's order with the survey's rules, so both reach the same table:

1. The table (`nvn_probe_table.c`): the names, the pointer table and purity read from `sdk` as loaded. A RELATIVE
   relocation's addend, which the survey reads from the file, is the word the loader wrote minus the module's base; the
   relocations are the module's own RELR, RELA and PLT tables in memory.
2. The run checks and the device information (`nvn_probe_run.c`) over the survey's made-up pages, allocated in host
   memory: a zeroed 64 KiB device object, an argument page, a result page. The survey sees memory accesses through
   Unicorn's hooks; the probe through watched pages (`plat_watch_begin`, `runtime/platform/platform.h`): around each
   recorded call the device's pages are closed to every access, the argument page and every other module's `.data`
   and `.bss` to writes, `sdk`'s `.data` and `.bss` to every access. A fault on a watched page is noted (a device field
   read, a `.bss` read, a write), the page opened for that one instruction with the processor's trap flag set, and
   closed again by the single-step trap that follows (Windows: a vectored handler ahead of the runtime's; Linux:
   SIGSEGV and SIGTRAP handlers that pass on what they do not claim). Everything else is the survey's: the same calls,
   arguments and setters in the same order, the same allowed device fields, NVN1's values for the items that read the
   device.
3. The names against the runtime's list (`nvn_names.inc`), as the survey's `--check`: a difference fails the probe,
   since the runtime would refuse to start.

Both files are written whole and then put in place (`plat_file_replace`). Their headers name
`tools/survey/nvn_driver.py`, the format's reference: the probe writes the survey's bytes exactly, so either can stand
for the other and `cmp` compares them.

**Evidence.** On 2026-12-11 (commit `10cc295` with stage I2's changes, the 1.1.1 copy, Windows 11, i9-11900K) the
probe's two files were byte for byte the ones the survey had written on 2026-12-07 and the ones it wrote again that day
(726 procedures, 452 pure accessors, 5 checked by run; 180 items, 17 device fields). With the allowance of
`nvnQueueBuilderGetQueueMemorySize`'s device fields removed for one run, the probe named exactly the five fields the
survey allows (+0x8, +0xb4, +0xbc, +0x10c, +0x1dc0) and exited 70. The gate compares the two whenever the copy, a game
build and Unicorn are present (`tools/survey/nvn_probe_check.py`).

**Where it differs from the survey.** The calls run on the main guest thread's stack, not a fresh page. A read of
another module's memory is not a finding (the survey's emulator maps only `sdk` and its pages and would stop there).
A watched page is closed and opened per access, so a string instruction is reported once per element.

### Memory pools

A pool maps the game's memory into the GPU's address space (`nvn_pool.c`). The builder is read at the driver's
offsets: flags +4, memory +0x10, size +0x18.

- **CPU-visible pools**: the GPU address is the memory's own address (guest address equals host address, decision
  0001).
- **CPU_NO_ACCESS pools**: an address in a window nothing maps (from `0x8000000000`, 64 GiB, 64 KiB aligned), so a CPU
  access through it faults as on the console; `nvnMemoryPoolMap` returns NULL. The window's ranges are given out and
  taken back as below (`#the-gpu-window`).
- **Sparse pools**: a PHYSICAL pool is storage with no GPU address (64 KiB aligned); a VIRTUAL pool is a GPU range in
  the window with no storage and a 64 KiB page table; both flags together are refused. `nvnMemoryPoolMapVirtual`
  takes requests `{physical pool, physical offset, virtual offset, size, storage class, pad}` (0x28 bytes); every
  request is checked first (pools, 64 KiB alignment, ranges) and a bad one changes nothing and returns false; then the
  pages point into the physical pools' memory (a NULL physical pool unmaps) and the back end is told (`GfxMap`).

A table sorted by GPU address turns a GPU address back into host memory (`nvn_gpu_to_host`, through a virtual pool's
pages where the address lies in one); the null back end and the capture read GPU memory through it. Mapped-range flush
and invalidate (pool and buffer) are no-ops on coherent host memory, after checking the range.

Each reader can keep 128 successful translations. An entry contains a GPU interval, the corresponding
host base and an epoch. A virtual hit stops at that mapped page even if adjacent pages point to
contiguous memory. The cache holds no page-table pointer. A range with another start inside it
uses the locked search. Creation, removal, remapping, unmapping and a packaged write invalidate
prior entries under the table lock before changing anything. Concurrent lookups can still precede
a change. The guest owns the bytes for the same lifetime as after an ordinary lookup.
`gfx-nvn-pools` checks the bounds, reuse on either side of the original address, remapping to another
physical page and removal. [Doubles profiles](../../research/rendering-performance-20261217.md#measured-overlap-and-cpu-samples)
explain why repeated lookup matters here.

#### The GPU window

The console's driver gives a pool without CPU access a GPU virtual range from the GPU's memory manager and takes it
back at `nvnMemoryPoolFinalize`. The runtime's window (64 GiB from `0x8000000000`, `nvn_pool.c`) does the same for
`CPU_NO_ACCESS` and virtual pools:

- a new pool takes the first free range that fits (whole 64 KiB pages), else the window grows from its end;
- a finalized pool's range is free again once the back end completed the work queued before the finalize
  (`GfxBackend.fence` at the finalize, `completed` at the next pool's initialization): until then a job queued
  earlier may still name the old pool's addresses, and the next pool at the same place must not be mistaken for it.
  Freed neighbours join;
- the back end gives the old pool's texture images back at the same point of its own queue
  (`vk-memory.md#textures-given-back`), so a texture made at the same addresses later is the new pool's.

Until 2026-12-10 the window only grew: every court load of the tournament took about 2 GiB more of it (LONG-1, 7
loads: 15.3 GiB used), so a long session would have stopped with "GPU window full" after about 30 loads. The end line
`nvn: GPU window:` gives the high-water mark, what is in use and how many ranges were used again; a log line follows
the high-water mark at each further GiB. `--tex-release 0` keeps the old behaviour.

#### Pool memory is resident

The console pins a pool's pages for the GPU from `nvnMemoryPoolInitialize` to `nvnMemoryPoolFinalize`. The runtime
commits the game's heap and alias pages on first touch (`memory.md#physical-memory`), so the initialization commits
the pool's whole range first (`mem_guest_ok`) and only then tells the back end (`GfxPool.mem` is committed host memory
for the pool's life). Memory that is not mapped guest memory (an unmapped alias page) stops the run with the pool's
range named, as the console's driver refuses it. Why it matters: the Vulkan back end imports the pages
(`vk-memory.md#pools`), and NVIDIA 621.47 on Windows refuses an import of reserved but uncommitted pages with
`VK_ERROR_OUT_OF_DEVICE_MEMORY` and then refuses every later host-visible allocation and import of the process
(measured 07/12/2026 by the self-test `gfx-vk-import`; `symptoms.md`). A pool in host memory (the replayer's) is not
guest memory and is left as it is.

### Descriptors

Texture and sampler pools are descriptor tables in pool memory (`nvn_descpool.c`). Registering a texture, an image or
a sampler writes the runtime's own 32-byte descriptor (a magic and an interned description id) at the place the GPU's
would go, so a copy of pool memory made by the game copies descriptors, and a back end reads pool memory at draw time
like the GPU (a texture handle is `texture id | sampler id << 20`). Entries never registered keep the game's bytes.
A description names memory and a format, not an object (`nvn_intern.c`): one id per distinct texture view and sampler
state for the run, handed to the back end once. Descriptor pools in a virtual memory pool are refused (not implemented).

### Textures

`nvnTextureInitialize` reads the builder at the driver's offsets (`nvn_texture.c` lists them), checks the storage lies
inside its pool, and keeps the description; packaged texture data (builder +0x60) is copied to the storage through the
GPU address, so it also lands in a sparse texture's mapped pages. The texture's getters answer from the record. The
texture forms of the builder-only storage questions run the driver's own code on the texture's builder. CPU texel
reads and writes go to the back end (the null back end reads zeros).

### Texture storage

Storage size, alignment, block height per level, and the offset of a level or layer follow the GPU's block-linear
layout (a GOB is 64 bytes x 8 rows): `nvn_layout.c`, ported from mkw-recomp (from MacNativeGames' d2r_gfx, from
deko3d; `THIRD_PARTY_NOTICES.md`). The packaged layout comes from the builder (+0x54). The console's driver asks the
GPU's memory manager for the memory kind; the model reproduces the sizes mkw-recomp validated on another NVN2 game.

### Programs

A program is up to 8 stages, each `{code GPU address, control section pointer}` (`nvn_shader.c`). Each stage is
checked (control magic `0x98761234`, stage at +0x56, code size at +0x44, code inside a pool). A shader is kept once
per distinct content, named by its key, the SHA-256 of the 0xd8-byte control section and the code cut where the game's
padding starts; it gets a run-unique id and goes to the back end once; each program goes as `{serial, stage mask,
shader ids}`. A shader's own constants (bank 1: +0x3c their size, +0x40 where they start in the code area) lie past
the cut, where the padding is; they are copied from the code area the game's size (+0x44) covers and handed on beside
the code (`GfxShader.c1`), outside the key (`sm86-shaders.md#the-key`); constants that do not fit in the area are
logged and not kept. Until 2026-12-08 they were cut off with the padding: 107 of the 1,628 shaders of a tournament run
read zeros for them, jump tables among them (`docs/dev/symptoms.md`). The end of a run logs the shaders with constants
and those whose constants lie outside their area. With `shader-dump` on, a new shader is written to
`<shader-dir>/<key>.ctl`, `.code` and, when it has constants, `.c1`; the files are the game's and stay under
`build/`.

## What the console does

The driver writes GPU methods into the game's command memory, allocates GPU virtual memory through the GPU's memory
manager, fills device information from the GPU, and compiles nothing (shaders come compiled). Its objects hold the
driver's state in the game's memory.

## What we do the same and where we differ

- Same: every name the driver has, with the same NULL for others; object sizes are the game's; plain-data objects are
  formatted by the driver's own code; the pool, window and device fields the driver's code reads are written as the
  driver does; device information is the driver's except 17 items; storage sizes follow the block-linear model.
- Different: host objects keep their state outside the object (a tag inside); GPU addresses of CPU-visible pools equal
  their CPU addresses (the console's GPU addresses are its own); timestamps are host nanoseconds; descriptors are the
  runtime's own 32-byte form, not the GPU's.

## Options

| Option | Variable | Default | Meaning |
|---|---|---|---|
| `shader-dump` | `MTF_SHADER_DUMP` | 1 | write each new shader to `<shader-dir>/<key>.ctl`, `.code` and `.c1` (its own constants, when it has any) |
| `shader-dir` | `MTF_SHADER_DIR` | `build/shaders` | folder of the dumped shaders |
| `tex-release` | `MTF_TEX_RELEASE` | 1 | a finalized pool's GPU window range is used again (`#the-gpu-window`) and its textures' images are given back (`vk-memory.md#textures-given-back`); 0: the window only grows and images stay to the end, as before 2026-12-10 (command line only, for comparisons) |

## How to test it

Self-tests (`runtime/tests/test_gfx.c`, no game; the tests run in order and share the objects they make):

- `gfx-nvn-pools`: a device; a CPU-visible pool (GPU address = memory, Map, flags, size), a CPU_NO_ACCESS pool (an
  address in the window, Map NULL, GPU-to-host lookups, one past the end); a physical page mapped into a virtual pool,
  read and written through the GPU address, a misaligned request refused with nothing changed, the page unmapped.
- `gfx-nvn-programs`: two programs of one fragment shader give one shader, its code cut at the padding; a shader
  with constants after its padding keeps them beside its code (its key without them); constants declared past the
  code area are not kept.
- `gfx-nvn-procs`: `nvnBootstrapLoader` through the override registry hands out `nvnDeviceGetProcAddress`, whose
  answers match; an unknown name is NULL; a call through the handed-out address reaches the host function and is
  counted; every `nv::` and `nn::vi` override is registered.
- `gfx-nvn-gpu-window`: a 64 MiB virtual pool finalized and made again gets the same address; two 32 MiB halves
  given back in the other order join into one 64 MiB range; a range finalized while the back end's fence is ahead of
  its completion is not given out until the completion reaches it; the counters (in use back to the start, ranges
  used again); with `--tex-release 0` a new pool never gets a finalized range.
- `gfx-nvn-submit`, `gfx-nvn-window`, `gfx-capture`: `frame-pipeline.md#how-to-test-it`, `gfx-backend.md`.
- `tests/test_gfx_tools.py`: `nvn_names.py`'s rules and its check; the gate runs `nvn_names.py --check`.
- `nvn-probe-watch` (`runtime/tests/test_nvn_probe.c`): watched pages report each read and write with its address,
  allow it and close again; read-only pages report writes only; one watch at a time. `nvn-probe-table`: a made-up
  driver image (a name pool after a byte that is no name, its offset table, a table of trampolines sorted before the
  procedures' pointer table, both referenced by code): 120 names, the procedures' table chosen, purity of a RET, a BL,
  a conditional branch over a RETAB, an MRS, an ADRP into the data, a CBZ to a BL; without the code's reference, no
  table. Both pass on Windows and in WSL Ubuntu 24.04.
- `uv run python tools/survey/nvn_probe_check.py` (the gate): the survey and the probe write the same two files byte
  for byte (needs the prepared game, a game build and Unicorn; skipped saying which is missing).
- `uv run python tools/survey/nvn_driver.py`: the survey alone (the table, purity, the run checks, device
  information, the names against `nvn_names.inc`; needs the prepared game and Unicorn).

## Known problems

- Assumption: 17 device-information items keep NVN1's values (no Switch 2 value is known; nxnative's notes say the
  same).
- Assumption: the texture storage model is validated on another NVN2 game's driver (mkw-recomp), not measured on this
  one; the console's driver asks the GPU for the memory kind.
- Assumption: the mapping request layout (0x28 bytes) is mkw-recomp's reading on another NVN2 game.
- 73 procedures are traps; none was called in the boot.
- Descriptor pools inside a virtual memory pool are refused.
- Shaders: a run sees only what its screens load (686 to the main menu); the static inventory is 35,045 distinct
  shaders, the plan's (nxnative's) count, measured by walking every BNSH of the archive `42` and the NRO
  (`sm86-shaders.md#finding-them-the-bnsh-walk`, `docs/dev/game/rendering.md#shaders`). Phase 5b translates them
  offline; the runtime does not yet hand a shader to anything but the dump.

## Code files

`runtime/gfx/nvn/nvn_obj.h/.c`, `nvn_procs.c`, `nvn_names.inc`, `nvn_device.c`, `nvn_pool.c`, `nvn_descpool.c`,
`nvn_intern.c`, `nvn_texture.c`, `nvn_layout.c/.h`, `nvn_shader.c`, `nvn_api.h`, `nvn_front.h`, `nvn.h`;
`nvn_probe.c/.h` (the mode), `nvn_probe_table.c` (the table and purity), `nvn_probe_run.c` (the runs),
`nvn_probe_int.h`; `runtime/platform/win32/plat_win32_watch.c`, `linux/plat_linux_watch.c` (watched pages);
`tools/survey/nvn_driver.py`, `nvn_probe_check.py`, `nvn_names.py`; `runtime/tests/test_gfx.c`, `test_nvn_probe.c`;
`tests/test_gfx_tools.py`.
