# Vulkan memory: device memory, upload arenas, the game's pools

## What it is

(Phase 5c.) Where the Vulkan back end's bytes live: device memory for images and its own buffers (`vk_mem.c`), the
per-job upload arenas that carry banks and staging data, and the game's NVN memory pools as Vulkan buffers
(`vk_pool.c`): imported in place, mirrored into device-local memory, or copied when the driver cannot import.

## How it works

### Device memory

64 MiB blocks per memory type, carved first-fit; an allocation of 16 MiB or more gets its own `vkAllocateMemory`.
`vk_buf_make` makes a buffer with the wanted properties (device-local for mirrors and copies). The end-of-run line
gives the device memory held.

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
| mirror | a discrete GPU with host write tracking (Windows) | device-local mirrors, kept up to date at each job's start | the imported host memory |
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
- a pool is mirrored at the first job after a draw read it (whole copy); from then on, at each job's start, the 4 KiB
  pages the CPU wrote since the last job (the host's write tracking, `memory.md#write-tracking`) are copied import to
  mirror by the GPU, between two barriers, so a job sees the bytes as of its start, as the console's GPU sees the
  CPU's writes made before the submission;
- what the GPU writes (storage stores, copies, fills, uniform updates) goes to the import; the 64 KiB granules it
  wrote are read from the import from then on (`vk_pool_wrote`), so nothing is ever written back;
- mirrors take at most half of the largest device-local heap; a pool past that budget, or whose memory the host does
  not track, is read in place (logged once, counted at the end).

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

## What the console does

The console's CPU and GPU share one memory: what the CPU wrote before a submission is what the GPU reads, what the
GPU wrote is in memory when its work is done. NVN pools are ranges of it with caching flags.

## What we do the same and where we differ

- Import: the same bytes, read over the bus by a discrete GPU (slow, above).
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

## How to test it

- `gfx-vk-replay` in each mode: `--selftest=gfx-vk-replay --vk-pools mirror` (1 mirror made, 1,060,864 bytes
  copied), `--vk-pools copy` (4.0 MiB uploaded, 49,216 bytes written back, 4 page uploads waited for a write-back),
  `--vk-pools import`; each also under `--vk-validation 1` (0 messages). Frames 2 and 3 of its capture rewrite a
  uniform block from the CPU between frames and have the GPU copy into one before a draw reads it.
- `gfx-vk-import`: pool memory obtained the game's way (alias pages committed on first touch) imported, the GPU's
  write landing in the game's memory, then host-visible allocations still possible.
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
| `runtime/gfx/vk/vk_pool.c` | pools: import, mirrors, copy mode |
| `runtime/platform/win32/plat_win32_mem.c`, `runtime/platform/linux/plat_linux_mem.c` | `plat_mem_written` |
| `runtime/tests/test_vk.c` | `gfx-vk-replay`, `gfx-vk-import` |
