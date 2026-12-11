# Vulkan memory: device memory, upload arenas, the game's pools

## What it is

(Phase 5c.) Where the Vulkan back end's bytes live: device memory for images and its own buffers (`vk_mem.c`), the
per-job upload arenas that carry banks and staging data, and the game's NVN memory pools as Vulkan buffers
(`vk_pool.c`): imported in place, mirrored into device-local memory, or copied when the driver cannot import.

## How it works

### Device memory

64 MiB blocks per memory type, carved first-fit; an allocation of 16 MiB or more gets its own `vkAllocateMemory`.
`vk_buf_make` makes a buffer with the wanted properties (device-local for mirrors and copies). The end-of-run line
gives the device memory held. A block's list of free ranges grows as needed: until 2026-12-10 it held 512 ranges and
a free past that, or an alignment gap past that, was dropped, so those bytes were lost to the block until the end of
the run (reachable once textures are given back in numbers: `#textures-given-back`).

### Upload arenas

Each job has two arenas of host-visible chunks (4 MiB, larger on demand), handed back when the GPU finished the job:

- **banks**: the constant banks draws read and converted index data. The GPU reads these once per draw that binds
  them, so their chunks go to device-local host-visible memory (the BAR window of a discrete GPU, any memory of an
  integrated one) while there is some, host memory after (logged once);
- **staging**: texture uploads, copies, copy mode's uploads and write-backs: host memory. Staging written into BAR
  memory is slow (scattered deswizzle writes into write-combined memory stalled the court's load 26 s in one
  measurement), so it never goes there.

### Pools

A pool with host memory behind it (CPU-visible pools and physical pools) is one `VkBuffer` over its whole range,
aligned outwards to the import alignment. A virtual pool has no memory of its own: its addresses reach a physical
pool's buffer through the front end's page table (`gfx_gpu_to_host`), and a binding over its 64 KiB pages is one span
only where the pages follow each other in host memory. A pool's pages are committed before it is imported
(`nvn-objects.md#pool-memory-is-resident`): NVIDIA's driver refuses every later host-visible allocation after an
import of reserved pages. The first pool decides the mode for the run:

| Mode | When (`--vk-pools auto`) | The GPU reads | The GPU writes |
|---|---|---|---|
| import | an integrated GPU (its memory is the host's); no host write tracking (Linux today) | the imported host memory | the imported host memory |
| mirror | a discrete GPU with host write tracking (Windows) | device-local mirrors, brought up to date before each job's commands | the imported host memory |
| copy | the driver cannot import host memory (`vk-caps.md#host-import`) | the pool's own device buffer | that buffer, copied back after the job |

`--vk-pools import|mirror|copy` forces a mode (mirror and copy need write tracking: without it mirror falls back to
import, copy stops with advice).

### Mirrors

A discrete GPU reads imported host memory over its bus. Measured on the practice court (frame 2500 of the tutorial):
~19-21 ms of GPU work a frame, spread over ~1,700 draws (vertices, indices, storage and uniform reads; uniforms alone
~1.6 ms), against ~1.6 ms with the same buffers in device memory. A pool the GPU reads therefore gets a mirror, a
device-local copy at the same offsets:

- draws read vertices, indices, uniform and read-only storage buffers from the mirror (`vk_pool_read`); a binding the
  shader writes uses the import (`vk_pool_span`);
- the first read of a pool requests a mirror, copied in full before the commands of the job that asked
  (`#mirror-refresh`). An active mirror gets the CPU-written 4 KiB pages copied before the commands of each job that
  reads it, between the usual two barriers;
- what the GPU writes (storage stores, copies, fills, uniform updates) goes to the import; the 64 KiB granules it
  wrote are read from the import from then on (`vk_pool_wrote`), so nothing is ever written back;
- mirrors take at most half of the largest device-local heap; a pool past that budget, or whose memory the host does
  not track, is read in place (logged once, counted at the end).

### Mirror refresh

Before a job's commands read a mirror, the pages the CPU wrote since that mirror's last refresh are copied into it
from the import: GPU copy commands between two barriers (the copies wait for host writes and for earlier reads; shader
reads wait for the copies). The copies read the import when the GPU runs them. `--vk-mirror-sync` says which pools
are asked and when:

- `use` (the default since 2026-12-11): while a job is recorded, the 64 KiB granules of each mirror its commands read
  are noted (vertex and index ranges, uniform and storage bindings, indirect arguments; an indirect draw's indices to
  the pool's end). After the recording, the host is asked (`plat_mem_written`, `GetWriteWatch` with reset) for the
  written pages of just those granules, in runs (runs 512 KiB apart or closer are asked as one: a call costs ~0.5 us
  plus ~0.8 us a MiB scanned, measured on an i9-11900K), and the mirrors requested during the recording are made there
  (copied whole). The copies go into a command buffer of their own, submitted before the job's in the same
  `vkQueueSubmit2`, so they run first. A job therefore sees every CPU write made before its recording ended, its start
  included. A granule no job reads is not asked: the host keeps its written pages (per page) and the next job that
  reads it copies them.
- `job` (the way before 2026-12-11): at the start of each job's recording, every mirror read in the last three jobs
  is asked and refreshed inside the job's own command buffer. A job sees the CPU writes made before its start; the
  first read after three jobs without one reads the import, and the next refresh catches up.

Measured before the change (2026-12-11, i9-11900K, RTX 5080, NVIDIA 621.47, Windows 11 Pro 10.0.26200; Academy clay
court, 127 s profile of 6328e01, `job`): 0.539 ms and 35 queries a job (~15 us a query), 20.6 % of the replay
thread's busy samples in `GetWriteWatch` (1,874 of 9,117). After it (the same machine and court, 433377c against
433377c with this change, 3 runs each way alternated): the replay thread's recording in the match 9.45, 9.47 and 9.79
ms a frame with `job`, 8.42, 8.33 and 7.89 with `use`; 40 queries a job against 15; 60 fps both ways. Device losses
and validation: 40 boots each way under `--vk-validation 1` and 40 without, each through the swapchain's re-creation
at full screen: none lost, the same messages both ways (all from the overlay's placeholder textures, a defect of their own).

### Copy mode

For a driver without `VK_EXT_external_memory_host` (both drivers tested have it: `docs/tested/README.md`; the mode
was run on the game by forcing it), or with `--vk-pools copy`:

- each pool is a device buffer of its own (device-local memory, any memory if that is full), uploaded whole at the
  first job after it was made;
- at each job's start the pages the CPU wrote (write tracking, kept in a per-pool bitmap) are copied through the job's
  staging arena into the buffer, in runs of up to 16 MiB;
- the ranges the job's commands write are collected while it is recorded; at its end they are copied (merged) to
  staging, and the completion thread writes them into the game's memory before the job's other posts, so a report or
  event never comes before its data;
- a page whose write-back is pending (a job not completed writes it) waits in the bitmap: its host bytes do not have
  the GPU's yet, and uploading them would undo the GPU's write.

It is correct for what the game does on the paths measured, with one difference from the console: a binding the GPU
writes is written back whole, so CPU writes into the same range made while the job runs are overwritten by the GPU's
copy of the older bytes. It costs more than mirrors (below). Copy mode needs write tracking: on Linux, which has none
yet, it stops with advice.

### Lazy import

The driver holds every page of an imported range in RAM from the import on, written or not (measured with NVIDIA
621.47: the working set holds all of a pool the moment it is imported). Most of the game's pools without CPU
access (`CPU_NO_ACCESS`: 770 pools, 2,434 MiB, on the way to the practice court) are storage of render targets and
of textures the game fills with texture commands: on a PC those exist as Vulkan images, and nothing ever addresses
the pool as a buffer. With `--vk-pools-lazy` (on by default; import and mirror modes):

- a pool without CPU access is recorded when it is made and **imported when a command first addresses it as a
  buffer** (a copy into or out of it, a binding): `span_of` imports it there, on the replay thread, before the
  command is recorded. On the practice route 1 of the 770 pools was ever imported.
- Texture uploads read the bytes of the game's backing storage. Reading can bring a page into RAM. The OS may
  evict a page that already contains texture data, so residency alone cannot establish that its contents are zero.

The pool's memory stays committed throughout its lifetime. `--vk-pools-lazy 0` imports every pool when it is made.

The previous implementation queried page residency before each eligible texture upload. On the practice route,
direct reads cut the pause at entry from 2.33–2.70 s to 0.61–0.69 s. [Test conditions and peak RAM](../../tested/README.md).

### Giving memory back

Until `--vk-mem-trim` (on by default) nothing went back to the system before the end of a run: a block stayed
allocated when its last image was destroyed, and every upload arena chunk a load's burst of texture uploads made
stayed in the spare list (the practice court's load leaves about 160 chunks, 777 MiB of host memory, of which the
court's own frames use a few). With it:

- **an empty 64 MiB block is freed**, except one empty block per memory type, kept for the next allocation so
  that an image made and destroyed in turns does not allocate and free a block each time. Its slot in the block
  table is used again;
- **spare upload chunks keep a 10 s grace period** after their job finishes. Older chunks can fill a reserve of up
  to 32 MiB per kind (banks or staging) in the most recently used backing allocation for that kind. This lets other
  blocks empty after a court load. Previously, 32 MiB of staging chunks could pin several 64 MiB blocks.

Neither changes what a job reads: a chunk is spare only after the GPU finished the job that used it, a block is
empty only after every image and buffer in it was destroyed. The end-of-run line `vk mem: given back during the
run` counts both. What this does not give back: the game's pools (the rule for their host pages is below); the
images of a finished scene's textures go back with their pools (next).

### Textures given back

A texture on the console is a description of memory: `nvnTextureFinalize` frees nothing, and the bytes live as long
as the memory pool they are in. Here a texture is a Vulkan image (`vk-backend.md#textures`) whose texels are the
truth for what the GPU wrote, so the image lives as long as its storage's pool: **when the game finalizes a pool, the
images of the textures in it are given back** (`vk_tex_gc.c`; `--tex-release`, on by default). Until 2026-12-10
every image stayed to the end of the run: each court load of the tournament kept about 1.1 GiB more device memory
(LONG-1: 7 loads, textures 1,756 to 8,409 MiB, the account's row "storage's pool finalized by the game" growing by
the same) and the process's commit grew with it (`memory-budget.md#measured`).

The order keeps every use right:

- the finalize reaches the back end on the game's thread (`GfxBackend.pool`, alive 0); the back end posts a call to
  the replay thread's queue (`vk_sync_post`), so the call runs after every job queued before the finalize was
  recorded and before any job queued after it;
- on the replay thread the pool leaves the live table and the images whose storage lies in it leave the texture
  table (`vk_tex_detach`): their view entries forget them, the image views wait with them. The ids stay: a texture
  id names a description (memory and format), and a texture made later at the same addresses with the same format is
  the same id, which finds no image and makes one from the new pool's bytes. Overlapping live pool ranges keep the
  image while another range still covers its storage address;
- the detached images wait until the GPU completed the last job submitted before the call (the completion thread,
  `vk_tex_gc`), then the views, images and memory are freed. If the fence already completed, the replay thread frees
  them immediately, including when the game is paused and no further submissions arrive;
- the front end gives the pool's GPU window range out again only after the same point
  (`nvn-objects.md#the-gpu-window`).

A view whose storage is in no live pool (the game used a texture after finalizing its pool, which the console would
show as stale memory) is not made into an image: it reads zeros, counted at the end ("uses of a texture whose pool was
gone"). The end line `vk tex: given back with their pools:` gives images, MiB and pools, and the most that waited for
the GPU at once. `--tex-release 0` keeps the old behaviour for comparisons: every image to the end of the run, the
window only growing.

The tournament run measures resident RAM, private commit, driver-reported VRAM and frame times across two court loads.
[Test conditions and results](../../tested/README.md#tournament-pool-lifetime)

A capture (`gfx-backend.md#capture-files`) writes a finalized pool's pages and texture views again at their next use,
so a replay sees the new pool's bytes at a reused address. Replay a capture with the setting it was made with: with
`--tex-release 0` a replay keeps the old image for a texture at a reused address.

### The rule for a pool's host pages

A pool's host pages are the game's memory: the back end holds no second copy that is the truth, except a mirror
of pages the CPU wrote and a copy-mode buffer. Lazy import defers creating the Vulkan buffer. A path that releases
host pages may be written
only when all of this holds for the pages released: the pool has no CPU access (`CPU_NO_ACCESS`), the back end
holds their bytes (a device buffer that is the truth), and every reader restores or redirects first: a GPU copy
out of the pool, a texel read, a second texture over the same storage, the pool's unmap and remap, a capture and
its replay. The memory account measures what such a path could give back (`memory-budget.md#host-ram`: the row
"NVN pools the CPU cannot access").

## What the console does

The console's CPU and GPU share one memory: what the CPU wrote before a submission is what the GPU reads, what the
GPU wrote is in memory when its work is done. NVN pools are ranges of it with caching flags.

## What we do the same and where we differ

- Import: the same bytes, read over the bus by a discrete GPU (slow, above).
- Lazy import: the console's pool is GPU memory from its creation; here the host pages of a pool without CPU access
  become the GPU's (an import) only when a command needs them as a buffer. The game cannot observe the difference:
  it may not read or write such a pool from the CPU.
- Mirror: a job sees the CPU's writes made before its start (the console: before the GPU reads them; a CPU write made
  after a submission and before the GPU reached the draw is seen by the console's GPU, not by the mirror). The game's
  own synchronisation does not rely on that window on the routes measured. GPU writes stay in the import: same as the
  console.
- Copy: as above, plus the whole-binding write-back.
- Measured (2026-12-07, i9-11900K, 64 GB, RTX 5080 discrete, NVIDIA 621.47, Vulkan 1.4.357, Windows 11 Pro
  10.0.26200; the tree of that date, not in git; route to the main menu, 85 s, V-Sync on):

| Run | Mode | Court fps (frames 2260-2960) | Court GPU work mean / p99 | Pool cost per job | Device memory held |
|---|---|---|---|---|---|
| L79 (before mirrors; the tutorial route, 56 s) | import | presents p50 16.75, p90 29.27 ms | p90 21.85, p99 22.77 ms | 0 | |
| M4 | mirror | 59.9 (p99 17.34 ms) | 1.97 / 3.21 ms | 0.49 ms (23 pools, 359 MiB, 2.26 GB copied in the run) | 2,048 MiB |
| L92 | copy | 50.4 (p50 20.15 ms) | 1.51 / 2.79 ms | 2.83 ms (263 pools, 15.9 GB uploaded in the run) | 5,505 MiB |

## Options

`--vk-pools auto|import|mirror|copy` (`MTF_VK_POOLS`).

`--vk-mirror-sync use|job` (`MTF_VK_MIRROR_SYNC`, default use): which mirrors are brought up to date for a job,
and when (`#mirror-refresh`); job is the way before 2026-12-11.

`--vk-pools-lazy 0|1` (`MTF_VK_POOLS_LAZY`, default 1): import a pool without CPU access at the first command
that addresses it as a buffer (`#lazy-import`); 0 imports every pool when it is made, as before.

`--vk-mem-trim 0|1` (`MTF_VK_MEM_TRIM`, default 1): give empty blocks and idle upload arena chunks back during a
run (`#giving-memory-back`); 0 keeps everything until the end, as before.

`--tex-release 0|1` (`MTF_TEX_RELEASE`, default 1, command line only): give a finalized pool's texture images back and
its GPU window range out again (`#textures-given-back`); 0 keeps both to the end of the run, as before 2026-12-10.

## How to test it

- `gfx-vk-replay` in each mode: `--selftest=gfx-vk-replay --vk-pools mirror` (1 mirror made, 1,060,864 bytes
  copied), `--vk-pools copy` (4.0 MiB uploaded, 49,216 bytes written back, 4 page uploads waited for a write-back),
  `--vk-pools import`; each also under `--vk-validation 1` (0 messages). Frames 2 and 3 of its capture rewrite a
  uniform block from the CPU between frames and have the GPU copy into one before a draw reads it.
- `gfx-vk-replay-mirror-sync`: `gfx-vk-replay` with mirrors forced, once with `--vk-mirror-sync use` and once with
  `job`: the same pixels and bytes both ways. Then a three-frame capture each way: frame 1 draws with a uniform block
  far into the pool, the CPU rewrites it, frame 2 reads only the pool's first granule, frame 3 the far block again and
  must draw the rewrite (the far granule's written page kept for it by the host while frame 2 asked only for its own).
- `gfx-vk-import`: pool memory obtained the game's way (alias pages committed on first touch) imported, the GPU's
  write landing in the game's memory, then host-visible allocations still possible.
- `gfx-vk-tex-release`: a capture whose GPU-only pool holds a texture the GPU clears (frame 1), copied out by frame 2
  while the replay thread is held, so the finalize reaches the back end before the copy is recorded; the pool is
  finalized and a new one made at the same address with other bytes and the same view id. The copy queued before the
  finalize reads the old image (blue), frame 3 samples and copies the new pool's bytes (0x33), one image was given
  back once the GPU was done with it, none waits, the images and bytes held are back where they were at the finalize.
  After the last frame the test gives the new storage two overlapping pool ranges and checks that the image is freed
  when the last range goes, without another frame. With `--tex-release 0` frame 3 shows the old image.
- `gfx-vk-mem-holes`: 1,200 buffers of 16 KiB, every other one freed (more than 512 free ranges in a block), then the
  rest. Every block's free ranges and allocations still add up to its size. Three dedicated staging chunks survive
  a burst. After the grace period, the test checks that just one allocation backs their reserve.
- The live route with `--vk-pools copy` (L92, L93: title, court, main menu right) and the default (M4).

## Known problems

- Write tracking exists on Windows only (`GetWriteWatch`); Linux reads pools in place (slow on a discrete GPU) and has
  no copy mode until it tracks writes (soft-dirty bits or userfaultfd, not written).
- Copy mode uploads a lot (15.9 GB in 85 s on the route): the court runs at ~50 fps on the PC measured.
- GPU memory past the mirrors' budget is not evicted: further pools are read in place (`ARCHITECTURE.md` section 8's
  eviction order is not written).

## Code files

| File | Contents |
|---|---|
| `runtime/gfx/vk/vk_mem.c` | device memory blocks, buffers, upload arenas |
| `runtime/gfx/vk/vk_pool.c` | pools: import, mirrors and their refresh, copy mode |
| `runtime/gfx/vk/vk_sync.c` | the command buffer of a job's mirror copies, submitted before the job's |
| `runtime/gfx/vk/vk_tex_gc.c` | textures given back with their pools: the live pools, the posted release, the images waiting for the GPU |
| `runtime/platform/win32/plat_win32_mem.c`, `runtime/platform/linux/plat_linux_mem.c` | `plat_mem_written` |
| `runtime/tests/test_vk.c` | `gfx-vk-replay`, `gfx-vk-replay-mirror-sync`, `gfx-vk-import`, `gfx-vk-tex-release`, `gfx-vk-mem-holes` |
