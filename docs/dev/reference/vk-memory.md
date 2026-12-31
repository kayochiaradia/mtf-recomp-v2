# Vulkan memory: device memory, upload arenas, the game's pools

## What it is

(Phase 5c.) Where the Vulkan back end's bytes live: device memory for images and its own buffers (`vk_mem.c`), the
per-job upload arenas that carry banks and staging data, and the game's NVN memory pools as Vulkan buffers
(`vk_pool.c`): imported in place, mirrored into device-local memory, or copied when the driver cannot import.

## How it works

### Device memory

64 MiB blocks per memory type, carved first-fit. An allocation of 16 MiB or more gets its own `vkAllocateMemory`.
When [bufferImageGranularity](https://docs.vulkan.org/spec/latest/chapters/resources.html#resources-memory-aliasing)
exceeds one byte, linear buffers and optimally tiled images use separate blocks. Empty blocks can
change use. This prevents simultaneous access to the same granularity page even after holes are reused.
If a full block fails, try the resource size alone, then other allowed memory types. GPU-only
resources may fall back to host memory. Required host visibility and coherency are preserved.
Protected, lazily allocated and AMD device-coherent types require special usage or features absent
here. A mapping failure releases the allocation before retry. `gfx-vk-mem-holes` forces a 64 KiB
granularity and denies large allocations while requesting a small image allocation alongside buffers.
`vk_buf_make` makes a buffer with the wanted properties (device-local for mirrors and copies). The end-of-run line
gives the device memory held. A block's list of free ranges grows as needed: until 2026-12-10 it held 512 ranges and
a free past that, or an alignment gap past that, was dropped, so those bytes were lost to the block until the end of
the run (reachable once textures are given back in numbers: `#textures-given-back`).

Every `vkAllocateMemory` of `vk_mem.c` is timed. The end of the run says how many there were, how many were refused, their
time in all and the worst one, and the same for those made during a match (`step_rate_in_match`), where a slow one is a
late picture. The pools' host imports are made in `vk_pool.c` and are not in these figures.

### Priorities

When video memory is full the system moves some of it out, a whole `vkAllocateMemory` at a time, and without a hint it can
be the picture's own targets. With `VK_EXT_memory_priority` (`--vk-mem-priority`, default 1) the memory of images the GPU
draws into has priority 0.9 and everything else Vulkan's default 0.5; mkw-recomp uses the same values. "Drawn into" is
the image's usage, a colour or depth attachment, plus the frame and post-process images: an uncompressed texture whose
format could be a target counts too, a compressed or decoded ASTC one does not. Targets have 64 MiB blocks of their own,
so up to one more partly used block of each memory type is held. With `VK_EXT_pageable_device_local_memory` an empty
block changes kind and priority; without it, it serves its own kind only. That extension also lets the driver page device
memory out instead of refusing an allocation. The priority changes nothing while video memory is not full. The device's
extensions change with the switch, so a driver may build its pipelines again at the first start after a change. The end
of the run gives the MiB held at the higher priority. Not measured with full video memory.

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
| mirror | a discrete GPU with host write tracking (Windows) | device-local mirrors, with [some reads in place](#mirrors) | the imported host memory |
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
- the first read eligible for a mirror requests one, normally copied in full before the commands of the job that asked
  (`#mirror-refresh`); that job still reads the import, the next ones the mirror (`--vk-mirror-early`: that job reads
  the mirror too, `#mirror-early`). An active mirror gets the CPU-written 4 KiB pages copied before the commands of
  each job that reads it, between the usual two barriers;
- what the GPU writes (storage stores, copies, fills, uniform updates) goes to the import; the 64 KiB granules it
  wrote are read from the import from then on (`vk_pool_wrote`), so nothing is ever written back;
- mirrors take at most half of the largest device-local heap; a pool past that budget, or whose memory the host does
  not track, is read in place (logged once, counted at the end).

The GPU write check happens before a read can request, allocate or renew a mirror.
If any 64 KiB granule in the binding has a GPU store, the entire binding reads the import.
Another binding in the same pool can still request a mirror if its range is disjoint.
This also applies to a read spanning two granules when only the second has a store.

With `--vk-pools auto` and `--vk-mirror-sync use`, pools flagged exactly
`CPU_CACHED | GPU_UNCACHED` stay in host memory. The GPU can read the whole import, including
bytes beyond a binding's declared size. This avoids a full first fill for sparse reads. GPU writes
still invalidate texture checks. Explicit `--vk-pools mirror` retains the full fill under `use`.
The [ahead pass](#mirror-ahead) skips these direct imports. The copy fallback, integrated GPU
path, `job` and `lazy` retain their pool selection.

Measured on 2026-12-17 in two 126 s Academy clay Free Play runs, before and after this change
(local tree over `05e3664`, Windows 11, i9-11900K, RTX 5080, 621.47). Both used fresh copies of
the same save, settings and caches, native 2560×1440, SMAA High, FIFO, 164.55 Hz, low latency auto,
developer overlay and 50 µs mutex polling without handover polling. The pool's first binding read
16 bytes. The wider window checks whether the delay simply moved to an adjacent picture.

| Measure | Full first fill | Read in place |
|---|---:|---:|
| Mirrors left at exit (MiB) | 507.7 | 251.6 |
| Frame 4836 GPU time (ms) | 51.499 | 1.629 |
| Frame 4836 display interval (ms) | 69.892 | 16.820 |
| Longest display interval in frames 4800–4900 (ms) | 69.892 | 17.702 |
| Longest display interval in frames 4651–5300 (ms) | 120.50 | 124.26 |
| Match FPS over 30 s starting 11.5 s after the viewport warning | 60.00 | 59.98 |
| Longest match interval (ms) | 27.27 | 21.69 |

Neither run built a pipeline in frames 4651–5300. The first court picture still took about
60 ms of GPU time. The longest gap in each run coincided with a 97.71 MiB upload. Guest presents
were already 100.29 and 104.61 ms apart respectively. The pair shows a smaller mirror footprint
and a local reduction in GPU work. It does not establish a faster match or a shorter worst pause.

A follow-up on the same machine, date, revision, settings and route traced mirror allocation
and the first binding that actually selected each mirror. Two early mirrors (64 and 8 MiB,
both CPU-inaccessible) were never selected. All their reads touched at least one GPU-written
granule. The old path allocated the mirrors before checking for stores. With early allocation
enabled these mirrors were never filled, so the saving here is device memory. With early
allocation disabled the old path could also queue a full copy for such a read.

Checking the range first left 175.6 MiB of mirrors at exit, compared with 251.6 MiB before.
The two traced allocations explain 72 MiB of the difference. Pool lifetimes and the set of
bindings can vary between runs. This comparison does not attribute the remaining 4 MiB to the
change. The test covers the same decision with both early and deferred allocation.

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
  `vkQueueSubmit2`, so they run first. Each recording therefore sees every CPU write made before its refresh. With
  [early submission](vk-backend.md#early-submission), every part refreshes separately, including
  the writes made before the job was queued. A granule is asked once a job: a job is one submission of the game's, and
  the game must not write what a submission reads before it is told of it, so a later part has nothing new to find
  there. A write that comes anyway keeps its page's bit for the next job. A granule no job reads is not asked: the host keeps its written pages (per page) and the next job that
  reads it copies them.
- `lazy` (experimental) uses the same read tracking as `use`. For mirrors made during recording by
  `--vk-mirror-early 1`, a second bitset records which granules have had their first copy. A first read
  copies the whole 64 KiB granule up to the pool end. Subsequent reads refresh written pages as usual.
  Mirrors started at a present keep their existing fill schedule. The mirror still reserves its full size.
  An understated binding range could let a shader read uninitialized bytes, so this mode remains opt-in.
  See the [measurements](../../research/pool-mirrors-old-and-totk.md#texture-change-detection-and-mirror-fills-2026-12-17).
- `job` (the way before 2026-12-11): at the start of each job's recording, every mirror read in the last three jobs
  is asked and refreshed inside the job's own command buffer. A job sees the CPU writes made before its start; the
  first read after three jobs without one reads the import, and the next refresh catches up.

**Repeated reads within one recording.** With per-use refresh, the replay thread keeps 256 recent
read results indexed by the translated host address (`vk_pool_reads.h`). The GPU address is translated
on each request, including any virtual page walk. A hit requires a live mirror and a byte range entirely
within granules already marked for this recording, bounded by both the import and the current contiguous
span. Size zero asks for all those bytes. Direct, copy and writable bindings take the ordinary path.
An overlapping later import rules out a cached decision. The entry holds no pointer into the movable
import table. The first read still marks every granule that must be refreshed and controls mirror use
accounting. The shortcut does not cache any payload.

A new recording, an import table change or a GPU store invalidates these entries. A store can make the
import the only up-to-date source for its entire granule. Finalized buffers stay alive until their fence
as before. `gfx-vk-pools-ahead-first` covers a contained read, a read across the granule boundary,
a size-zero read, reuse across jobs being refused and the direct binding after a GPU store.
See the [doubles measurements](../../research/rendering-performance-20261217.md#measured-overlap-and-cpu-samples).

Measured before the change (2026-12-11, i9-11900K, RTX 5080, NVIDIA 621.47, Windows 11 Pro 10.0.26200; Academy clay
court, 127 s profile of 9cb7767, `job`): 0.539 ms and 35 queries a job (~15 us a query), 20.6 % of the replay
thread's busy samples in `GetWriteWatch` (1,874 of 9,117). After it (the same machine and court, 7db788e against
7db788e with this change, 3 runs each way alternated): the replay thread's recording in the match 9.45, 9.47 and 9.79
ms a frame with `job`, 8.42, 8.33 and 7.89 with `use`; 40 queries a job against 15; 60 fps both ways. Device losses
and validation: 40 boots each way under `--vk-validation 1` and 40 without, each through the swapchain's re-creation
at full screen: none lost, the same messages both ways (all from the overlay's placeholder textures, a defect of their own).

### Mirror early

With `--vk-mirror-sync use`, a pool's first reader requests its mirror, and the mirror is made and filled whole in
that job's `pre` command buffer, but the job's own draws were recorded against the import: they read the game's
memory over the bus. The court's first frame reads most of its pools for the first time, so it reads them all that
way. `--vk-mirror-early 1` makes the mirror while the job is recorded, at the first binding that reads the pool
(`span_of`: `mirror_make`, the host's write bits of the pool reset there), binds the mirror for that read and every
later one of the job, and copies the pool whole in `pre` (`refresh_read`, `fill`), which runs before the job's
commands. Pages the CPU writes after the reset are copied again for the next job that reads them. A granule the GPU
wrote is read from the import as before. The mirrors made and the memory they take are those made today, a job
earlier in the replay thread's timeline; the end line counts them (`N made as their first job was recorded`).

Measured, the court's first frame (2026-12-12, i9-11900K, 64 GB, RTX 5080, NVIDIA 621.47, Windows 11 Pro 10.0.26200,
2560x1440 off-screen (`--window 0`): the display was off; Academy clay Free Play route, 92 s; `perf-leads` at
`3ce635d` with this change and a temporary per-job GPU timeline, not in git: a timestamp before each pass, draw,
dispatch, transfer and texture upload). Its first job, without the switch: 264.5 ms of GPU work, of which 70.1 ms copy
198.7 MiB into new mirrors (2.8 GB/s from the imports) and 153.9 ms are 10,007 draws reading the imports (4,303 draws
of one program 45.1 ms, 1,920 of another 32.4 ms). With it: 95.0 ms, of which 43.6 ms copies (122.6 MiB) and 16.0 ms
draws (the same two programs 1.5 and 1.1 ms). The rest of that job either way: three texture-to-texture copies 12.4
ms, texture uploads 6-11 ms, dispatches 10-11 ms. Not the cause either way: pipelines (none made in that frame, the
prewarm had them), textures prepared ahead (none adopted in that job; 34.5 MiB of uploads at their first draw). The
old project's same frame is 80-94 ms (plano-27) because its draws never read host memory: it imports no pool the CPU
can access on a discrete GPU, fills each mirror from staging copies made on the CPU, and makes most mirrors ahead, a
few pools at each present of the loading screen, so its first match frame copied 7.7 ms
(`docs/research/pool-mirrors-old-and-totk.md`). The frames around the court, alternated runs: the table below.

Measured (2026-12-12, the machine above, Windows 11 Pro 10.0.26200; 2560x1440 full screen, FIFO, the window in
front, the performance monitor off; the Academy clay Free Play route of `build/scratch/fable-1211/run_court.py`, 127 s,
the opponent random; `perf-leads` at `3ce635d` with this change, no instrumentation). Two passes, default and
`--vk-mirror-early 1` alternated, each started after 2 minutes of an idle machine (CPU 7.6 % and 3.2 % on average, the
disk idle) with the other workers held off; every run shown. Frame time is the interval between two frames' ready
times (`build/scratch/perf-old-new/analyze.py`); Tc is the court's first shadow pass; the court's first frame is the
one with the longest recording within 3 s of Tc (its time: the longest interval of it and the two after). VRAM:
Windows' dedicated GPU memory of the process, sampled every second; private: the run's peak private commit.

| Run | Controls screen: frames >25 ms | Court's first frame | its GPU | GPU of the next 10 frames | Entrance: frames >100 ms (worst) | Match 1 % low (mean fps) | VRAM / private peak | Quiet |
|---|---|---|---|---|---|---|---|---|
| a, default 1 | 3 | 183 ms | 105.9 ms | 53 ms | 4 (138 ms) | 53.4 (56.8) | 3,047 / 8,141 MiB | yes |
| a, early 1 | 18 | 115 ms | 34.2 ms | 47 ms | 4 (139 ms) | 25.1 (45.8) | 3,130 / 8,210 MiB | **no**: a Rust build ran during its match |
| a, default 2 | 7 | 176 ms | 97.9 ms | 53 ms | 5 (144 ms) | 45.3 (59.3) | 3,047 / 8,167 MiB | yes |
| a, early 2 | 5 | 125 ms | 54.2 ms | 84 ms | 6 (152 ms) | 53.0 (59.9) | 2,983 / 8,025 MiB | yes |
| a, default 3 | 1 | 187 ms | 116.3 ms | 53 ms | 7 (162 ms) | 54.6 (59.9) | 3,137 / 8,247 MiB | yes |
| a, early 3 | 6 | 128 ms | 58.7 ms | 52 ms | 7 (160 ms) | 55.7 (60.0) | 2,983 / 8,021 MiB | yes |
| b, default 1 | 4 | 208 ms | 139.2 ms | 48 ms | 7 (163 ms) | 52.2 (59.9) | 3,047 / 8,180 MiB | yes |
| b, early 1 | 8 | 88 ms | 28.2 ms | 49 ms | 7 (154 ms) | 54.8 (60.0) | 3,047 / 8,103 MiB | yes |
| b, default 2 | 2 | 181 ms | 128.8 ms | 49 ms | 7 (152 ms) | 45.6 (59.1) | 3,077 / 8,160 MiB | yes |
| b, early 2 | 2 | 101 ms | 34.5 ms | 51 ms | 7 (151 ms) | 54.1 (60.0) | 2,984 / 8,026 MiB | yes |

Every early run's court frame is shorter than every default run's: 88-128 ms against 176-208 ms, its GPU time 28-59
ms against 98-139 ms. Nothing else moved beyond the spread between two runs of the same value: the Controls screen
(1-7 frames over 25 ms by default, 2-8 early), the entrance cut-scenes (4-7 frames over 100 ms both ways), the match
(1 % low 45.3-54.6 by default, 53.0-55.7 early: no claim), the frames after the court's first (one early run had 84 ms
of GPU in the next ten, the rest 47-53 both ways), the memory (148-154 mirrors, 504-509 MiB, at the end of every
run either way; 170-174 mirrors made early in each early run). No device was lost, and every run reached the match (its screenshot at frame
6700). What is left of that frame is the recording, 63-76 ms on the replay thread both ways, before the GPU starts it.
A profile of it (`--prof 1`, one early run, 90 ms of recording under the profiler; 90 busy samples of the replay
thread in that frame and the three after): 47 % inside the driver's command recording, the draws 63 % in all (their
bindings 30 %, render-pass starts 20 %, texture views 22 %), texture untiling at a first draw 11 % (`vk_tex_prepare`),
two pools imported at their first use 6 %: the cost of recording some 10,000 draws, no single cause. Submitting such a
job in parts, so the GPU starts on the first while the rest is recorded, would bring the frame toward the larger of
the two instead of their sum (not done; `vk-backend.md` owns the job's recording).

The default is 1 since 2026-12-12 (the owner left the choice to the project that day): every quiet early run's court
frame is shorter than every default run's and nothing else moved beyond the run-to-run spread; 0 keeps the earlier way.

### Mirror ahead

`--vk-mirror-ahead 1` (default 0, a switch under Advanced, GPU memory, needs mirror mode and sync `use` or `lazy`)
makes and fills mirrors before any job reads them, a few at each present, so the court's first job finds them and
copies only what changed since. The old project does this (`docs/research/pool-mirrors-old-and-totk.md`: its
`stage_ahead`, commit `233038d`, 4 MiB a present; written again here, no code taken); this is the idea on our import
and write-tracking model.

- **Which pools.** The oldest pool the game made first, among those that are imported, eligible for a
  [mirror](#mirrors), that the CPU can access and the
  GPU can read, that are not shader code, that have no mirror and that hold bytes: 256 bytes at the start of each 64 KiB granule
  are not all zero (a pool of zeros has nothing to read and is looked at again 30 presents later, at most 8 looks a
  present; a pool whose data lies only between the samples is left to its first reader). The host's write bits cannot
  tell whether the CPU wrote a pool: the driver's import marks every page of it written (a pool never written, right
  after its import: 64 of 64 pages; RTX 5080, NVIDIA 621.47, 2026-12-12, `gfx-vk-pools-ahead-first`). The test cannot
  tell a pool the GPU reads as a buffer from one it never reads (texture data the CPU wrote reaches the GPU as an
  image upload): those cost VRAM until finalized, bounded by the cap below. A pool not imported yet (`--vk-pools-lazy 2`: the helper has not reached it, or is importing it) is
  passed by, never imported at a present, never waited for; the next present finds it.
- **Where, and what it adds.** On the replay thread, at the start of each present job's command buffer, before the
  present's own commands: a lock, one `GetWriteWatch` look and reset per pool slice, one `vkCmdCopyBuffer` and two
  barriers. The game's threads do nothing; the replay thread adds microseconds, the GPU adds the copy. Nothing at all
  while the import helper has work (next point).
- **Held while the import helper has work.** A present does nothing, not even the next slice of a pool begun, while a
  pool waits for the `--vk-pools-lazy 2` helper or the helper is importing one (`vk_pool_bg_pending`, asked before
  `vk_pool.c`'s lock: the helper's lock is taken alone). Each write-bit reset waits for the driver's host-memory import
  in progress (`GetWriteWatch` 1.4-1.6 ms a call while the helper imports, 0.00-0.21 ms while it is idle; "What made
  the Controls screen worse" below), with the pools' lock held. A pool begun before the hold and read during it gets
  its rest whole from its first reader, as above (`gfx-vk-pools-ahead-held`). The end line counts the presents held.
  No constant: the hold ends when the helper's queue is empty and it is not importing. A grace time after its last
  import was not tried, since the hold alone brought the Controls screen back to the level without the option.
- **The budget: 2 MiB a present.** The copies read the import over the bus: 122.6 MiB in 43.6 ms on the court's first
  frame (RTX 5080, 2026-12-12, `#mirror-early`), so 2 MiB is about 0.7 ms of GPU time in a present job, 4 % of a 60 fps
  frame, in frames that are a loading screen's or a menu's. 199 MiB then take about 100 presents (1.7 s at 60 fps). A
  court load lasts longer than that (the old project counted about 100 pools over 120 presents of its loading
  screen), but this is a prediction: the end line says how many mirrors were made, how many a job read, and how many
  MiB the first reads still had to copy (the measurement below). A larger pool is filled in slices of the budget, one
  a present. It is an internal constant (`AHEAD_BYTES`), not an option: the measured cost is per MiB, and a second
  number to tune would only move that.
- **What guarantees the first draw sees current bytes.** The same write tracking as every mirror
  (`#mirror-refresh`). Making a mirror (or a slice) first resets the host's write bits of its range, then the copy is
  recorded; the GPU runs it later. A page the CPU writes after the reset is in the bits when the first job that reads
  that granule asks (`refresh_read`), and is copied again before that job's commands; a page written before the reset
  is in the copy (the GPU reads the import when it runs, never before the reset). So the first draw sees everything
  the CPU wrote before the job's recording ended, as with `--vk-mirror-early`. A rewrite after the fill and before the
  first draw is drawn as written (`gfx-vk-pools-ahead-first`). What the GPU writes is untouched: the granule it wrote
  is read from the import (`vk_pool_wrote`), never from a mirror.
- **When not finished by the first use.** A job that reads a pool whose slices are not all copied reads the mirror
  and copies the rest of it, whole, in its own `pre` command buffer (`refresh_read`, the rest's write bits reset
  first): what `--vk-mirror-early` does for the whole pool, here for the rest (`gfx-vk-pools-ahead-budget`). A pool
  whose turn has not come has no mirror: the early path (or, with early off, the next job) makes it as before.
  Nothing waits.
- **Pool destruction while queued.** A finalized pool is passed by (`dead_after`). One finalized after a slice was
  recorded keeps its buffers until the GPU completed the fence of the finalize, which is at least the present job
  that recorded the slice (the same rule as a job's reads); its unread bytes leave the count at the collection; no
  further slice is made (`gfx-vk-pools-ahead-freed`).
- **With `--vk-mirror-early` and `--vk-pools-lazy`.** A mirror made ahead is found by early (`M_ON`: no second
  mirror, nothing to fill whole); a pool made after the last present is made by early as before
  (`gfx-vk-pools-ahead-early`). Lazy 0 and 1 import CPU-accessible pools when the game makes them, 2 by the helper in
  the order they were made; while the helper has work the presents are held (above), and a pool it has not imported
  is never imported at a present (`gfx-vk-pools-ahead-lazy`). Pools the CPU cannot access are never candidates.
- **VRAM.** A mirror made ahead for a pool no job reads costs its size until the pool is finalized. They are counted
  (the memory table's row "pool mirror, made ahead" under the device-local heap, and "never read" in the end line) and
  capped: the mirrors made ahead and not read yet never exceed a quarter of the mirror budget or 512 MiB, whichever
  is less (the mirror budget itself, half of the largest device-local heap, still holds). A pool that does not fit is
  looked at again 30 presents later and is otherwise left to its first reader.
- **Off.** With 0 (the default) `vk_pool_present` returns at once and no table field changes: every other path is the
  code of before, and the existing mirror tests pass unchanged (`gfx-vk-pools-ahead-off`).

The end of the run says (with the option on): `vk pool: mirrors made ahead (vk-mirror-ahead): N at N presents (N held:
the import helper had work), X MiB copied then; N read through the mirror, X MiB of the rest copied whole at a first
read, X MiB never read at the end`.

On 2026-12-17 the automatic policy started keeping CPU-cached GPU-uncached pools in place
with ahead enabled too. A diagnostic run logged the first use of each mirror. Of 125.9 MiB
of pools first read between seconds 77 and 79, 120.9 MiB had a mirror allocated ahead.
Some still needed a final slice or a refresh. The diagnostic logging was removed for the timed
pair below. These runs used the same machine, build base, settings and 126 s script as
[the direct read comparison](#mirrors). Both include the GPU store check before allocation.
Only the second run enabled ahead. No validation or builds ran concurrently with the pair.

The first court picture had the most recording time from 1 s before the viewport warning to
0.1 s after it. The loading window spans 8.4 to 0.4 s before the warning. Entrance ends
11.5 s after the warning, followed by 30 s of play. Each window counts intervals between
pictures within it.

| Measure | Off | On |
|---|---:|---:|
| Loading intervals over 25 ms | 4 | 4 |
| First court picture GPU work (ms) | 38.25 | 15.28 |
| First court display interval (ms) | 70.42 | 58.67 |
| Longest entrance interval (ms) | 119.49 | 128.70 |
| Match FPS | 59.99 | 58.79 |
| Longest match interval (ms) | 18.50 | 414.07 |
| Mirrors at exit (MiB) | 175.6 | 233.1 |

Ahead copied 236.6 MiB over the run, with 53.4 MiB still unread at exit. The longer match
interval overlapped a [window pump delay](vk-present.md#frame-statistics). This pair
does not establish that ahead caused it. The two longest entrance intervals both coincided
with a 97.71 MiB upload. No new pipeline was built in either entrance. Given the extra memory
and the variable timing, ahead remains opt-in.

Measured 2026-12-12 (RTX 5080, driver 621.47, 2560x1440 full screen, FIFO, commit 209aa7e, both arms with
`--vk-mirror-early 1`, the Academy clay Free Play route of `build/scratch/fable-1211/run_court.py`, 127 s, the
performance monitor off, three alternated pairs, every run shown; the machine was not sampled for idleness before the
pass and another worker's diagnostic runs may have overlapped, so the Controls-screen column is weak):

| run | Controls frames >25 ms | court first frame ms | its GPU ms | entrance frames >100 ms | match 1 % low | private peak MiB |
|---|---|---|---|---|---|---|
| off 1 | 63 | 125 | 33.0 | 7 | 54.3 | 8537 |
| on 1 | 56 | 63 | 15.3 | 7 | 55.7 | 8354 |
| off 2 | 4 | 133 | 59.3 | 7 | 54.3 | 8126 |
| on 2 | 13 | 86 | 35.3 | 6 | 53.8 | 8181 |
| off 3 | 6 | 144 | 60.0 | 3 | 60.0 | 8268 |
| on 3 | 22 | 104 | 34.5 | 6 | 60.0 | 8211 |

Every run with the option has a shorter court frame than every run without (63-104 ms against 125-144 ms). The end
lines: 240-252 MiB made ahead in 380-387 mirrors, 145-151 of them read, 1.9-4.8 MiB copied whole at a first read
(the loading screens are long enough for the 2 MiB budget), 68-77 MiB never read. On a second route (grass, windowed,
three pairs) the court frame was 94-103 ms off and 85-94 ms on, its GPU time 25-26 ms against 18-19 ms, 47-51 MiB
never read. **Not yet the default:** the Controls screen had more frames over 25 ms with the option in two of the
three pairs (4 and 6 against 13 and 22; the first pair, 63 and 56, was disturbed both ways), which is the regression
this section named, and the pass was not on a sampled idle machine. Repeated the same day on a sampled idle machine (CPU 1.4 % average and 3.1 % at most
before, 1.2 % and 2.2 % after; the same route and options, commit 60c653f): court first frame 128 / 140 / 138 ms off
and 63 / 99 / 88 ms on, its GPU time 59.3 / 58.4 / 58.4 ms against 15.5 / 33.6 / 37.3 ms; Controls-screen frames
over 25 ms 3 / 3 / 5 off and 45 / 10 / 22 on; entrance and match unchanged; 68-76 MiB never read. Both effects are
real: the court frame is 39-65 ms shorter and the Controls screen is worse (fixed below).

**What made the Controls screen worse** (2026-12-12, the same machine and route, commit c1db5fa with a temporary
timing of every `GetWriteWatch` call, pools'-lock wait and helper import, not kept; one run each way, the machine
not sampled). In 74.4-75.7 s the import helper imports 2-5 pools a frame (170-207 imports, 1.2 s of driver time in
1.3 s), and every write-tracking call of the replay thread waits behind them: 1.4-1.6 ms a call, against 0.00-0.21 ms
in 75.9-76.9 s, when the helper is idle. Without the option the cost is already there: `vk_pool_sync_used`'s six calls
a frame took 653 ms in those 70 frames, and the completion thread waited 504 ms for the pools' lock (`vk_pool_gc`)
meanwhile. With the option each present added a reset per slice and per new mirror: 155 more calls, 241 ms in 67
frames, the lock waits 649 ms; the frames over 25 ms are those with both. The helper's imports took the same time
either way (1,227 ms against 1,188 ms): the fills do not slow the imports, they wait for them. With the presents held
while the helper has work (`vk_pool_present`, above): 38 resets in those 74 frames took 0.6 ms (in the helper's
gaps), the mirrors were made in its idle stretches instead (76 s and 78 s), the same 250 MiB before the court. The
root, a host-memory import as long as the committed run after the pool and the write tracking waiting for it, is
`#lazy-import`'s and the known problem below; the hold only keeps the fills out of its way. Which kernel lock the two
share is not known (no kernel profile).

With the hold, measured 2026-12-12 (RTX 5080, driver 621.47, the same route and options, the code of the commit that
added the hold, built before it). The owner was using the machine that afternoon, so a run counts as quiet only when
the idle check (CPU under 8 % average and 20 % at most, disk under 10 % and 40 % over two minutes) passed right before
and right after it; every run is shown, the ones that failed a check marked. Only two runs passed both checks, one
each way, so this is not the three quiet pairs a default change needs:

| run | idle before / after | Controls frames >25 ms | court first frame ms | its GPU ms | entrance frames >100 ms | match 1 % low | private peak MiB | made ahead / tail / never read MiB (presents held) |
|---|---|---|---|---|---|---|---|---|
| off a | quiet / busy (a gate started 92 s after the run) | 6 | 91 | 30.0 | 7 | 41.7 | 8192 | - |
| on a | quiet / quiet | 3 | 94 | 14.4 | 5 | 54.1 | 8075 | 237.7 / 3.7 / 68.4 (97) |
| off b | quiet / busy (8.6 % average) | 11 | 118 | 33.7 | 7 | 48.1 | 8256 | - |
| off c | quiet / quiet | 15 | 160 | 69.4 | 4 | 60.0 | 8230 | - |
| on c | quiet / busy (29.4 % average) | 16 | 81 | 14.3 | 7 | 47.4 | 8375 | 250.2 / 4.4 / 71.4 (202) |

Without the option the Controls screen had 6-15 frames over 25 ms in these runs (3-5 in the quiet pass before), with
it 3 and 16: no longer the 45 / 10 / 22 of the pass before the hold. The court's first frame's GPU time is 14.3-14.4
ms with the option against 30.0-69.4 ms without; the frame itself is 81-94 ms against 91-160 ms, because 68-100 ms of
it is the replay thread's recording, which the option does not change: the frame gains most when the copies without
it are long (off c, 69.4 ms of GPU work: 160 ms) and nothing when they are short (off a, 30.0 ms: 91 ms against 94).
The same mirrors are made ahead as before the hold (237-250 MiB,
3.7-4.4 MiB left to a first read, 68-71 MiB never read); 97 and 202 presents were held. The three instrumented runs
of the finding above (not timed on a sampled machine): off 14 frames over 25 ms and 146 ms, on without the hold 19
and 106 ms, on with a first form of it (the pools' table searched for a pool waiting for the helper) 10 and 104 ms. Before the default changes: three alternated pairs that pass both checks.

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

`--vk-pools-lazy` says when a pool becomes a Vulkan buffer (import and mirror modes; copy mode makes its copies when
the pool is made, at every value):

| Value | A pool the CPU cannot access (`CPU_NO_ACCESS`) | A pool the CPU can access |
|---|---|---|
| 0 (as before 2026-12-08) | when made, on the game's thread | when made, on the game's thread |
| 1 (the default) | when a command first addresses it as a buffer (the replay thread) | when made, on the game's thread |
| 2 (the default from 2026-12-11 to 2026-12-29) | as 1 | by the helper thread `vk-pool-import`, in the order the game made them; at its first use if that comes first |
| 3 | as 1 | [stage read-only data](#staging-mirrors) where possible, otherwise use the helper |

One exception to the first column, with 1 to 3 and `vk-pool-run-break 1`: a pool with exactly `CPU_NO_ACCESS | GPU_CACHED | COMPRESSIBLE`
(`0xa1`) goes to the helper when made. On the way to a stadium match (2026-12-22) one pool of 271 without CPU access
had these flags, 64 MiB made at the start, and it was the only one of them a command addressed as a buffer: imported at
that first use it took 13.45 ms of the replay thread in the court's first frame.

#### Bytes lost in an import

On Windows, a byte the CPU writes while the driver imports that memory (`VK_EXT_external_memory_host`) can be lost:
super-odyssey-pc-recomp found it (MIT, bdcde23, `tools/test_memory_import.c`), always the first byte of a 4 KiB page,
with NVIDIA's and AMD's drivers. Its test run here on 2026-12-29 (i9-11900K, RTX 5080, NVIDIA 621.47, Windows 11, 3 GiB,
16 threads writing without a pause): 9 bytes lost in 44 imports over 30 s, all while an import ran; none in 10 s without
imports. With 2 the game has its pool back, and may be writing into it, while the helper imports it. Nothing seen in the
game has been traced to this, and no lost byte has been looked for in it.

So since that day the default is 1: a pool the CPU can access is imported before `nvnMemoryPoolInitialize` returns.
The pools still imported later are ones the game's CPU cannot write. Modes 2 and 3 keep the fault and stay for
comparing. What 2 was made for, the long imports of a court load, is mostly gone with `vk-pool-run-break`: the imports
of a run take 0.2 to 0.4 s in all, not 4 to 6. Compared that day, two runs each in the order 2, 1, 1, 2 (off-screen,
60 fps, `r32/court.txt`: the title, the menu, the entrance of a stadium match, 48 s, 1.1.1, the lot on `4810f2e`):

| | 2, two runs | 1, two runs |
|---|---|---|
| Interval after 50 s of the clock, median | 16.67 / 16.67 ms | 16.67 / 16.67 ms |
| p99 | 17.16 / 16.93 ms | 17.05 / 17.10 ms |
| Intervals over 20 ms | 13 / 4 | 10 / 12 |
| Longest at the match's entrance | 49 / 94 ms | 41 / 59 ms |
| Longest at the opening (frame 217) | under 33 ms | 71 / 64 ms |

With `frame-rate-cap` 165, one run each of 60 s: the court gave the same intervals (median 6.06 ms, longest 16.9 and
16.8 ms), and the longest at the opening was 79 ms with 1 and 17 ms with 2.

The cost is that one pause at the opening. Not compared: other routes, other GPUs, Linux.

An earlier version's `vk-pools-lazy = true` reads as 1 and `false` as 0 (`settings.md#old-types`).

Before page preparation, five 32 s Windows runs on 2026-12-17 on the i9-11900K and RTX 5080 (621.47, native 1440p,
SMAA High, split reservations, local tree based on `05e3664`) crossed the end of the opening video.
The following are the longest intervals between consecutive `shown_ms` samples whose second guest
present was at 20–22.5 s. The build checks were running concurrently. These are individual diagnostic
runs. Compare [the full route](vk-present.md#frame-statistics) for normal presentation times.

| Import setting | Performance monitor | Longest interval (ms) |
|---|---|---:|
| 2 | Dev | 74.59 |
| 2 | Off | 73.91 |
| 1 | Dev | 117.22 |
| 0 | Dev | 159.86 |
| Copy mode | Dev | 236.17 |

With 2, recording the transfer took 51.11 and 50.69 ms on the slow frame. The longest background
import in each run took 51.97 and 51.88 ms. This is consistent with driver contention, but the aggregate
import maximum has no timestamp tying it to a particular frame. With 1 and 0 the delay also affected
repeated pictures. With copy mode the largest recording interval reached 185 ms and uploads reached
9,440 MiB over the run. None of these alternatives shortened this transition.

**Preparing pages before import.** With 2, the helper reads one byte per 4 KiB page before calling
the driver for a pool with exactly `CPU_CACHED | GPU_UNCACHED`. These pages are already committed.
The read lets the host handle first access outside the driver's critical section. It leaves the bytes
and CPU write tracking intact. The helper skips this step if the aligned range extends beyond the
pool. The table lock stays free and `IMP_BUSY` protects the mapping until import finishes. If the
replay thread claims a queued pool first, it goes straight to the driver. Modes 0, 1 and copy do
no preparation. An unsuccessful import leaves both handles null even if the driver rejected the
allocation after buffer creation.

On the same PC and build base, a 126 s run through Academy clay Free Play with import and first-use
timestamps showed a 256 MiB import taking 50.69 ms at the end of the video. Recording the presentation
transfer took 49.56 ms during that call. The pool never served as a buffer on this route. A second
256 MiB pool with the same flags did serve as a buffer 7.4 s after creation. Deferring both until
first use reduced the opening gap to 27.13 ms but put a 49.75 ms import on the replay thread.
The longest recording time at 80–83 s rose from 7.88 to 61.30 ms. This is why both imports stay
on the helper.

The same route and settings, with a copy of the same warm cache for each run, gave these
individual timings. The first three columns of times cover the 20–22.5 s window. The final column
covers the entire run. The 126 s run with preparation overlapped the build checks until shortly
before the court. The last 32 s run was isolated.

| Run | Longest shown interval (ms) | Peak composition (ms) | Peak command recording (ms) | Longest first-use import (ms) |
|---|---:|---:|---:|---:|
| 126 s, background import with tracing | 72.59 | 50.015 | 6.73 | 4.70 |
| 126 s, defer until first use, experiment only | 27.13 | 0.150 | 6.61 | 49.75 |
| 126 s, prepare pages on helper | 32.93 | 0.281 | 10.86 | 5.13 |
| 32 s, prepare pages on helper | 23.89 | 0.203 | 7.14 | 0.14 |

The last run spent 75.60 ms preparing four pools off the render thread. Its longest background
driver import took 7.44 ms and waits for imports in progress totalled 0.17 ms. In the 126 s run
with preparation those waits totalled 0.32 ms. The longest recording time at 80–83 s was 8.03 ms.
The entrance still had a 124.03 ms gap. In the 30 s after the 11.5 s entrance window, the baseline
and prepared runs both averaged about 60 FPS, with 2 and 0 gaps over 25 ms respectively.
These measurements support a shorter pause at the title. Other routes may use a pool while the
helper is still touching its pages. Watch the import wait times in that case. Performance on
other GPUs and operating systems remains untested.

**Pools the CPU cannot access.** The driver holds every page of an imported range in RAM from the import on, written
or not (measured with NVIDIA 621.47: the working set holds all of a pool the moment it is imported). Most of the
game's pools without CPU access (`CPU_NO_ACCESS`: 770 pools, 2,434 MiB, on the way to the practice court) are storage
of render targets and of textures the game fills with texture commands: on a PC those exist as Vulkan images, and
nothing ever addresses the pool as a buffer. With 1 and 2:

- a pool without CPU access is recorded when it is made and **imported when a command first addresses it as a
  buffer** (a copy into or out of it, a binding): `span_of` imports it there, on the replay thread, before the
  command is recorded. On the practice route 1 of the 770 pools was ever imported; on the Academy clay court route
  of plano-25 (below), 1 of 1,133.
- Texture uploads read the bytes of the game's backing storage. Reading can bring a page into RAM. The OS may
  evict a page that already contains texture data, so residency alone cannot establish that its contents are zero.

The pool's memory stays committed throughout its lifetime. `--vk-pools-lazy 0` imports every pool when it is made.

The previous implementation queried page residency before each eligible texture upload. On the practice route,
direct reads cut the pause at entry from 2.33–2.70 s to 0.61–0.69 s. [Test conditions and peak RAM](../../tested/README.md).

**Pools the CPU can access: 2, the helper.** The import of a pool is the driver walking and pinning its pages under
a lock of the driver's own. Measured (plano-25, 2026-12-11: i9-11900K, 64 GB, RTX 5080, NVIDIA 621.47, Windows 11,
2560x1440; the Academy clay court route, main at `e698dd6`; a profile of the whole court load): at 74–76 s, 4 to 10
frames of 50–420 ms with the GPU at 0.5 ms and nothing uploaded. Six of the game's loader threads were in
`nvnMemoryPoolInitialize` -> `vk_pool_made` -> `import_range` (`ZwQueryVirtualMemory`, `NtGdiDdDDICreateAllocation`),
17 % of their samples in the import, and the replay thread was queued on the driver's lock
(`RtlAcquireSRWLockExclusive` under `nvoglv64`). A prototype that imported every pool at its first use (not in the
code; two pairs of runs alternated with today's, the same route): those frames went from 10 and 4 frames over 40 ms
(the longest 418 and 131 ms) to none (the longest 33 and 17 ms), but 197–198 pools (549 MiB) were then imported on
the replay thread at their first use, and the frame that enters the court (frame B) went from 482 and 522 ms to 748
and 929 ms. 2,010 pools (5,149 MiB) were not imported when made.

So with 2 no pool is imported on the game's thread, and the CPU-accessible ones are imported soon after, off the
replay thread:

- `vk_pool_made` records the pool, `IMP_QUEUED`, and gives the helper a ticket (where the import starts, and the
  pool's creation number: the table moves its entries, and a pool may be finalized and its address used again).
- The helper (`vk_pool_import.c`, one thread, below normal priority, started at the first ticket) takes the tickets
  in order and imports one pool at a time. Around the driver's import `vk_pool_lazy.c` lets the table's lock go: the pool is
  `IMP_BUSY` meanwhile, and the guest threads that make pools, the completion thread's collection and the replay
  thread's other lookups go on.
- A command that addresses a pool not imported yet imports it then, as 1 does (the replay thread). One that addresses
  a pool the helper is importing waits for the end of that import (`g_import_cond`), then uses it: a pool is imported
  once, and never used before its import ended.
- `vk_pool_gone` of a pool that still waits for the helper marks it finalized: the helper passes its ticket by and it
  is never imported. Of a pool being imported: it waits for the end of that import, then marks it as today, so the
  collection never frees a pool whose import is in progress.
- The end of the run and a restart of the back end stop the helper after the import it is in and join it, before the
  table is freed (`vk_pool_destroy`). The thread counts as one of the back end's own (`vk_sync_thread_mark`): a fatal
  error in an import ends the run without waiting for itself.
- With 0 nothing of this runs. With 1 only the `0xa1` pool goes to the helper.

The end of the run says what happened, for 1 and 2:

```
vk pool: N pools the CPU cannot access (... MiB) were not imported when made; N of them (... MiB) were imported when a command first addressed them as buffers
vk pool: the imports at a first use took ... ms of the threads that first used the pools (in the game, the replay thread), ... ms the longest
vk pool: helper read one byte per page of N pools before import in ... ms
vk pool: background import (vk-pools-lazy 2): N pools (... MiB) were given to the helper when made; it imported N (... MiB) in ... ms of the driver's time (... ms the longest); N (... MiB) were imported at their first use before it reached them; N were finalized before either; N still waited at the end. N waits for an import in progress, ... ms in all, ... ms the longest
```

The helper reports page preparation separately from driver time. The final imported byte count sums live
Vulkan memory handles. Deferred pools without a handle and copies do not contribute to this total.

The rule written before measuring (plano-25; 3 runs of each value, alternated, the same route, the same day): in each
run of 2 at most 1 frame over 40 ms at the court load; frame B no longer than the median of 1 plus 10 %; no device
lost; frames 5300, 6100 and 6700 with no visible difference; the MiB imported at the end within 5 % of 1's.

Measured (2026-12-11, i9-11900K, 64 GB, RTX 5080, NVIDIA 621.47, Windows 11, 2560x1440; Academy clay Free Play
route, 127 s, an idle machine, commit `258e943`). Court load: the frames over 40 ms in the 250 frames before frame B,
the sum of their time over 16.7 ms, the longest.

| Run | Court load | Frame B | Imported at the end |
|---|---|---|---|
| 1, three runs | 10 frames, 690 ms, 160 ms / 8, 539, 192 / 8, 331, 81 | 502 / 460 / 477 ms | 665 / 663 / 667 MiB |
| 2, three runs | 0 / 2 frames, 54 ms, 44 ms / 1, 31, 47 | 480 / 493 / 482 ms | 665 / 660 / 664 MiB |

With 2 the helper imported 861 to 872 pools (about 906 MiB) in 4.3 to 4.6 s of the driver's time, 51 ms the longest,
and 1 pool a run was imported at its first use. No device was lost. The screenshots of the match are not comparable
frame by frame between two runs of either value (the scene is not deterministic), and the court-select screen differs
only in its animated preview, as it does between two runs of 1.

**The rule failed by one frame** (the second run of 2 had two frames over 40 ms, 44 ms the longest; the limit was one).
The owner made 2 the default all the same on 2026-12-11, for the 8 to 10 frames of up to 192 ms it removes; 1 remains
the way before. The frames left are the helper's long imports (up to 51 ms each) holding the driver's lock.

**What makes an import long** (2026-12-12, the machine above, NVIDIA 621.47; the same route, off-screen; a temporary
timing of each import's driver calls, not in git). The time is the host's, not the pool's size: on the court load
(70-80 s) the helper imported 275 pools (403 MiB) back to back, 5.7 s of driver time in 10 s, 14-22 ms each on
average (the longest 65-69 ms), about half in `vkGetMemoryHostPointerPropertiesEXT` and half in `vkAllocateMemory`;
at 40-55 s the same calls took 0.4-2.2 ms. A `VirtualQuery` of the pool's own first page, timed beside each import, took
5-15 ms in that window (up to 110 ms), tracking the import's time (correlation 0.69 over 788 imports): the driver
asks the host about the pool's address, and the host's answer costs time. A micro-benchmark outside the game (one
64 GiB reservation, 2 MiB commits written to, an idle machine) shows why: `VirtualQuery` of an address inside a run
of committed pages with the same protection walks to the run's end, 4.9 ms for 0.5 GiB beyond the address, 7.9 ms
for 1 GiB, 14-21 ms for 2 GiB (with or without `MEM_WRITE_WATCH`), and 0.005-0.013 ms when every other 2 MiB is left
uncommitted. The game's alias region commits its 2 MiB chunks into runs of GiB, so every import pays for the run
after its pool, twice. Meanwhile the replay thread's mirror refresh (`#mirror-refresh`: 2-4 `GetWriteWatch` calls a
job) waited for the same address space, 10-44 ms a job on the Controls screen against microseconds otherwise, and its
`vkQueueSubmit2` 10-22 ms for the driver's lock: the game's wait for jobs of 0.2-0.5 ms of GPU work.
The old port avoids both: from its commit `233038d` (2026-11-11) a CPU-visible pool is not imported at all on a
discrete GPU; its mirror is filled from staging copies made on the CPU, and only the ranges the GPU writes are
imported (`runtime/vk_memory.c`: `stage_lazy`, `stage_pool`, `stage_window`); and it freezes 2 MiB regions nothing
wrote for 60 submissions read-only (`memory.c` `mem_freeze`), which also ends every committed run at the next frozen
region.

### Staging mirrors

With `--vk-pools-lazy 3`, a CPU-visible pool backed by whole, write-tracked pages can feed a mirror
without first registering those pages with the driver. This requires mirror mode, early mirrors and
per-use or lazy refresh. In automatic mode, CPU-cached, GPU-uncached pools that will be read directly
still go to the helper for page preparation and import. Partial aligned ranges and job-wide refresh
also keep the helper path. Copy mode retains its own write-back rules.

On a read, copy only the requested upload ranges to contiguous storage in the submitting job's arena.
Keep the destination offsets in the mirror. The job owns the upload until its fence signals.
`--vk-mirror-ahead 1` uses the same path in the present job, subject to the ordinary per-present budget.
If the first read interrupts a partial fill, refresh the written pages in the completed slices and copy
the remaining tail once. The first direct access or failed mirror allocation requests a host import.
Subsequent refreshes use that import. GPU-written granules always read the imported bytes.

Check `vk pool: staged mirrors` and the separate background import count. Run `gfx-vk-pools-staged`,
`gfx-vk-pools-ahead-budget`, `gfx-vk-pools-direct` and `gfx-vk-pools-same-bytes` under validation.
They cover sparse rewrites, partial fills, direct access, and GPU readback for all four policies.

### Bounded host imports

On Windows, the `vk-pool-run-break` layout (the default since 2026-12-22) ends a driver's address query at the next private reservation
boundary, at most 16 MiB away (`memory.md#bounded-reservations` gives the layout and why 16 MiB). The driver
receives the same aligned pointer, byte count and host pages, including for a pool larger than one reservation.
Vulkan requires the pointer and byte count to respect `minImportedHostPointerAlignment`
and the full range to stay accessible throughout the imported memory object's lifetime. The back end still commits
the pool before import and keeps the existing lifetime. [Vulkan specification, VkImportMemoryHostPointerInfoEXT](https://docs.vulkan.org/refpages/latest/refpages/source/VkImportMemoryHostPointerInfoEXT.html)
and [VkMemoryAllocateInfo](https://docs.vulkan.org/refpages/latest/refpages/source/VkMemoryAllocateInfo.html).

**Which boundaries are available.** Unmapped pages between guest regions or within a partially mapped alias chunk
already stop a walk for free. The alias, heap and stack regions abut. The guest chooses which pages to map, and
adjacent mapped chunks can be fully occupied. A reserved gap or a no-access padding page would take an address
away from the guest. A second view of a pagefile section has a short run, but the existing private pages have no
section handle. A mapped view also lacks the private reservation's write watch in the experiment below. Fixed
adjacent private reservations need neither a second CPU mapping nor placeholder replacement (placeholders replaced
with write tracking work, measured later, but cost more at start). Each division leaves both neighboring pages
writable. [Guest layout and fallback](memory.md#bounded-reservations),
[Microsoft Learn, VirtualAlloc2](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-virtualalloc2)
and [MapViewOfFile3](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-mapviewoffile3).

**Standalone Windows benchmark.** 2026-12-12, i9-11900K, 64 GB, Windows 11, RTX 5080, NVIDIA 621.47,
`run-break` at `dd29d4b`, no game. Five processes rotated the layouts and alternated write watch on/off. Each
process reserved 1 GiB, committed 2 MiB at a time and wrote one byte per 4 KiB page of the committed chunks.
The gap case skipped alternate chunks. The protection case closed the last page of every chunk after writing it.
The section case touched the full writable mapping and queried its first 2 MiB through a separate short view.
The import used 64 KiB at the start, with 4 KiB required alignment. Each cell gives microseconds per call,
median of five process means with minimum–maximum in parentheses. Each mean covers 16 queries, 128 peeks of
16 written pages, or eight imports. Freeing device memory is outside the allocation timer.

| Layout | Write watch | VirtualQuery | GetWriteWatch alone | GetWriteWatch with query loop | Vulkan host properties | Vulkan allocation |
|---|---|---:|---:|---:|---:|---:|
| Continuous commits | on | 9,672 (9,422–9,963) | 0.49 (0.48–0.59) | 527,932 (60,788–615,725) | 9,836 (9,398–10,275) | 9,703 (9,601–10,508) |
| Continuous commits | off | 3,501 (3,410–3,543) | untracked | — | 3,544 (3,525–4,972) | 3,651 (3,552–5,144) |
| Alternate reserved chunks | on | 6.48 (6.12–6.80) | 0.50 (0.48–0.52) | 259.7 (191.3–289.6) | 9.70 (9.34–11.74) | 74.3 (61.5–478.9) |
| Alternate reserved chunks | off | 5.47 (5.35–14.96) | untracked | — | 7.78 (7.33–11.57) | 71.6 (59.0–450.2) |
| No-access last page | on | 5.94 (5.56–10.06) | 0.51 (0.47–0.65) | 197.4 (167.4–308.4) | 9.50 (8.45–15.11) | 79.7 (67.3–599.7) |
| No-access last page | off | 5.22 (4.81–5.86) | untracked | — | 8.18 (6.99–16.23) | 89.4 (73.3–448.3) |
| Adjacent reservations | on | 5.97 (5.54–7.51) | 0.51 (0.46–0.60) | 230.2 (168.4–264.8) | 10.1 (9.0–13.2) | 75.8 (70.5–522.4) |
| Adjacent reservations | off | 5.03 (4.85–5.13) | untracked | — | 7.04 (6.51–7.35) | 69.7 (61.8–267.2) |
| Short second view | off | 1.46 (1.12–1.64) | untracked | — | 3.51 (3.29–4.08) | 68.5 (56.9–74.5) |

The concurrent column has a second thread repeatedly querying the same address for the whole sample, with
write-watch calls made for at least 150 ms. On the continuous layout a single wait can exceed that sampling
interval. Those times describe a saturation test. The game's intermittent helper calls have their
own measured baseline above. With write watch disabled, GetWriteWatch returned failure in every layout.

With equal committed state and RW protection, separate private reservations reported exactly 2 MiB from the first
page, versus 1 GiB for the continuous layout. A 128 KiB import beginning 64 KiB before the split spanned both
reservations successfully in all five passes. With write watch on its query returned 64 KiB in 0.64 µs
(0.63–0.68), its host-properties call took 1.77 µs (1.69–1.99) and allocation took 74.62 µs (58.69–502.85).
The runtime's `gfx-vk-import` imports a 16 MiB pool straddling a piece boundary, checks that the boundary is real
(two allocation bases with the option, one without) and writes both sides of it with one GPU fill, under the
validation layer. The end report counts the pairs of pieces split and kept whole: 4,448 and 0 in the self-tests'
layout. A real refusal is covered by `memory-block-fallback`.

**Piece size.** The runtime uses 16 MiB pieces, not the 2 MiB above, because process exit grows with the square of
the reservation count (`memory.md#bounded-reservations`). The same benchmark rerun 2026-12-12 on the same machine
(i9-11900K, RTX 5080, NVIDIA 621.47, branch `run-break` on `dd29d4b`, no game) reproduced the table above within its
ranges (continuous with write watch: query 10,872 µs, allocation 11,978 µs; adjacent: 5.93 and 70.5 µs). A variant
divided the 1 GiB into pieces of each size; write watch on, the 64 KiB import at a piece's start, µs, median of five
processes (minimum–maximum):

| Piece | VirtualQuery | Vulkan host properties | Vulkan allocation | GetWriteWatch with query loop |
|---|---:|---:|---:|---:|
| 2 MiB | 6.4 (5.8–8.2) | 14.2 (8.2–17.4) | 80.8 (57.5–134) | 160 (126–229) |
| 4 MiB | 13.7 (13.2–14.4) | 20.6 (17.3–34.9) | 105 (86–286) | 5,179 (4,065–11,226) |
| 8 MiB | 29.4 (23.3–50.5) | 37.2 (34.5–178) | 102 (93–680) | 32,656 (2,154–218,557) |
| 16 MiB | 62.2 (56.8–105) | 62.4 (58.1–651) | 142 (125–2,103) | 19,978 (8,100–659,930) |
| 32 MiB | 140 (121–299) | 141 (119–1,266) | 210 (195–1,207) | 850,430 (103,430–2,208,037) |
| one 1 GiB run (rerun) | 10,872 (10,337–14,508) | 10,813 (9,558–20,905) | 11,978 (9,492–20,189) | 157,358 (80,823–178,683) |

The 128 KiB import over a boundary succeeded at every size in every pass. A 16 MiB piece makes an import about
0.2 ms instead of 22 ms. The last column is the saturation test (a second thread querying back to back): from 4 MiB
on, a write-watch call can wait behind it about as long as behind the continuous run, so how long the render
thread's write-watch calls wait while the helper imports (1.4-1.6 ms a call before, `#mirror-ahead`) is a number
the court pass has to give, not one this benchmark predicts.

**Measured in game, 2026-12-14.** Windows 11, i9-11900K, RTX 5080, driver 621.47, build of `954ee9d`.
Three on/off pairs ran consecutively on the Academy clay court route at 2560×1440, 100% scene scale, FIFO,
low latency Auto, monitor overlay off. In the Controls window [74, 77.3) s, all guest presents were counted,
including pictures the presenter later dropped. Each run started with a copy of the same save and cache.

| Host reservations | Controls FPS (three runs) | Guest intervals over 25 ms | Driver time importing pools over the run |
|---|---|---|---|
| Whole | 53.3 / 54.7 / 54.5 | 24 / 20 / 24 | 4.59 / 4.45 / 4.08 s |
| 16 MiB | 60.1 / 59.8 / 60.0 | 4 / 4 / 4 | 0.279 / 0.268 / 0.271 s |

All three divided runs reported 4,453 split pairs, zero fallbacks and zero failed imports. Each arm still
had seven guest intervals over 100 ms during the entrance. These passes had no external idle sampling or
per-import instrumentation. The zero-hitch target and cross-device acceptance remain open.

On 2026-12-14, the same machine, driver and route on the working build based on `954ee9d` ran with the
developer overlay, split reservations and 50 µs mutex polling. In the order ahead off / on / on / off,
the first heavy court recording took 53.3 / 44.8 / 45.5 / 52.3 ms on the replay thread, with 36.1 / 15.8 /
15.7 / 34.1 ms of GPU work. The Controls screen had 4 / 4 / 3 / 4 guest intervals over 25 ms. During the
entrance, 5 / 7 / 3 / 7 intervals exceeded 100 ms. In the last off pass two match intervals exceeded 100 ms,
with a 368 ms maximum; the cause of that outlier was not measured. All four used the same save and cache.

Two later complete runs of the descriptor-cache build used the same route without requesting window focus.
The first heavy court job took 37.2 ms of GPU work with ahead enabled and 32.3 ms with it disabled. The
court marker came 2.15 s later in the enabled run, and it copied 759.5 MiB ahead (about 249 MiB in the
earlier enabled pair). During the entrance there were six guest intervals over 100 ms with it enabled,
four with it disabled. The earlier GPU saving did not repeat consistently enough to enable this option
in the tested player's settings.

**The default, 2026-12-22.** Same PC and driver, the route to a stadium match without a window, other settings at
their defaults, two rotated runs an arm, the same cache. "Early buffers" is the [`0xa1` pool](#lazy-import) given to
the helper. Intervals are between shown pictures, guest presents 1500-2850 (menus to the first points).

| Host reservations | Early buffers | Driver time importing | Longest first-use import | Intervals over 25 ms |
|---|---|---:|---:|---:|
| Whole | no | 2,180 / 1,563 ms | 15.55 / 13.04 ms | 8 / 11 |
| Whole | yes | 5,027 / 2,398 ms | 3.88 / 6.56 ms | 34 / 16 |
| 16 MiB | yes | 303 / 266 ms | 0.46 / 0.13 ms | 7 / 10 |

So the division is on by default and the early import depends on it: pages committed at the start lengthen every later
walk of a whole reservation. The court's first picture still took 98 and 162 ms (112 and 159 before): most of it is
other work. `vk-mirror-ahead 1` on top gave 52 and 134 ms, too uneven to change its default.

**Court acceptance procedure.** With a game build of this change in the equipped checkout, run the same
Academy clay Free Play route, full screen at 2560×1440, FIFO. Alternate three quiet pairs with the settings below,
giving each run a fresh name. Replace `VALUE` with 0 or 1 and `NAME` with its run name.

```text
uv run python build/scratch/fable-1211/run_court.py 1 2 NAME 127 vk-pool-run-break=VALUE vk-pools-lazy=2 vk-mirror-early=1 vk-mirror-ahead=0 fullscreen=1 window-focus=1 perf-monitor=off
uv run python build/scratch/perf-leads/pl2_metrics.py NAME
```

Count Controls-screen ready-to-flip intervals over 25 ms in [74, 77.3) s. The goal is zero. Compare entrance
intervals over 100 ms, the game's pictures and import failures between arms. For driver time use a separate
instrumented pair, taking the elapsed `import_range` time in `import_now` for helper imports in [70, 80) s.
Report import count, MiB, mean and maximum. The goal is a return from the measured 14–22 ms mean toward
the earlier 0.4–2.2 ms range at comparable volume. The ordinary end line measures the helper's entire run.
A shorter import with unchanged Controls intervals establishes only the import gain. The arm with 1 must end its log
with `memory: host reservation pairs split N, fallbacks 0`, no "could not be imported" line, and an exit (the
game closed from its menu to the process's end) within about 0.1 s of the arm with 0.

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

### Objects let go during a job

The replay thread's own scratch images (the scene copy and the GTAO mask of `vk_smaa.c`, SMAA's three work targets,
the reduced scene targets and their aliases of `vk_scale.c`, the temporal inputs and packed depth of
`vk_scene_gpu.c`, the object vectors of `vk_objects.c`) are made again when their size changes and let go when their
effect is switched off. The GPU may still be running the job that last used them, or the replay thread may still be
recording it. `vk_retire.c` keeps each one with that job's timeline value and destroys it on the completion thread
once that job completed (`vk_retire_collect`, after `vk_tex_gc`); one no job used, or used by a job already
collected for, goes at once. The end of the back end (`vk_sync_stop`, the GPU idle) destroys what is left, and what
is let go after it goes at once.

Before 2026-12-20 each of the five modules waited for its last job on the replay thread (`vk_sync_wait` without a
timeout) and then destroyed: five copies of one wait, and a stall of recording at every change of render size
(upscaler quality, window size) until the GPU caught up. The shape is mkw-recomp's deferred destruction
(`runtime/gfx/vk/mem/vk_mem_upload.c`, `vk_defer_*`, MIT; `THIRD_PARTY_NOTICES.md`): our code, one kind of entry (a
call) carrying the image, buffer and view cases. The self-test `gfx-vk-retire` checks the order without a GPU.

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
  it may not read or write such a pool from the CPU. With 2, a pool the CPU can access becomes the GPU's a little
  after it is made, or at the first command that addresses it if that comes first: the import changes no byte of the
  pool, and that command waits for it, so the game cannot observe this either.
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

`--vk-pool-run-break 0|1` (`MTF_VK_POOL_RUN_BREAK`, default 1, Advanced → GPU memory, restart required) selects
the Windows reservation layout for guest-backed pools. [Bound and measurements](#bounded-host-imports).

`--vk-mirror-sync use|lazy|job` (`MTF_VK_MIRROR_SYNC`, default `use`) selects which mirrors are brought up to date
for a job and when. See [mirror refresh](#mirror-refresh) for the experimental `lazy` mode and the older `job` mode.

`--vk-mirror-early 0|1` (`MTF_VK_MIRROR_EARLY`, default 1, Advanced, GPU memory) applies with `use` or `lazy`. A pool's
mirror is made while the first job that reads it is recorded and that job reads it (`#mirror-early`); 0 makes it
after that job, which reads the pool in place, as before.

`--vk-mirror-ahead 0|1` (`MTF_VK_MIRROR_AHEAD`, default 0; a switch under Advanced, GPU memory, applies at the next
start) makes and fills a few mirrors at each present before a job reads them with `use` or `lazy` (`#mirror-ahead`).

`--vk-pools-lazy 0|1|2|3` (`MTF_VK_POOLS_LAZY`, default 1, under Advanced, GPU memory). Mode 1 imports a
pool without CPU access at the first command that addresses it as a buffer; 0 imports every pool when it is made, as
before 2026-12-08. Mode 2 adds the helper thread (`#lazy-import`). Mode 3 adds `#staging-mirrors`. A bare
`--vk-pools-lazy` is 1, and an old settings file's `true`/`false` reads as 1/0.

`--vk-mem-trim 0|1` (`MTF_VK_MEM_TRIM`, default 1): give empty blocks and idle upload arena chunks back during a
run (`#giving-memory-back`); 0 keeps everything until the end, as before.

`--vk-mem-priority 0|1` (`MTF_VK_MEM_PRIORITY`, default 1, command line only, read at start): the images drawn into keep
their place in full video memory (`#priorities`); 0 asks for neither extension, as before 2026-12-23.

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
  A third pass runs both with `use` and `--vk-mirror-early 1`: the same pictures, frame 1 drawn through a mirror made
  during its recording, and early mirrors counted (none in the first two passes). A fourth adds `--vk-mirror-ahead 1`:
  the same pictures. A fifth checks both captures with `lazy` and early mirrors.
- `gfx-vk-pools-read-cache` (no GPU): the repeated-read cache of one recording (`vk_pool_reads.h`): a read inside the
  marked range hits with the run asked, a size up to the range's end hits, a size past it or 0 (the whole run) misses,
  an address before the range, at its end or outside the pool misses, an epoch moved by a pool change misses.
- `gfx-vk-pools-written-first` marks a GPU store, reads across its boundary and within its granule,
  then reads a disjoint granule. Only the disjoint read requests a mirror. Reading the first range
  again after changing the import still returns its current bytes, with early allocation on and off.
- `gfx-vk-pools-direct` compares automatic and forced mirrors with ahead on and off on a discrete GPU with host write tracking.
  The GPU reads 16 bytes before and after a CPU rewrite. Only the forced mode copies the uncached pool.
  Both modes still copy the GPU-cached control pool.
- `gfx-vk-pools-lazy-fill` checks byte counts and contents on first use, a page rewrite spanning two granules,
  a repeated read and a read at the pool end. `gfx-vk-pools-ahead-first` also checks two overlapping textures
  around a write-watch reset, a wrong pool serial and a GPU store that touches only one of the two ranges.
- `gfx-vk-pools-ahead-first`, `-budget`, `-freed`, `-early`, `-lazy`, `-held`, `-off` (`runtime/tests/test_vk_pools.c`): the
  present's fill and a job's reads and refresh run by hand on the replay thread, each awaited, on pools of the test's
  own memory with mirrors forced: a mirror made at a present and the first job copying none of it; a pool of zeros left
  alone until written; pages rewritten after the fill drawn as written, one page copied each; a budget of
  64 KiB respected at five presents, a pool read mid-fill copying the rest whole, with a rewrite in the part done and
  in the rest; a pool finalized before its turn, after its fill, and in the middle of it, and its unread bytes given
  back; early and ahead together; the helper (`--vk-pools-lazy 2`) held on a pool and not waited for; presents doing
  nothing while the helper imports, not even the next slice of a pool begun, that pool's rest copied whole by its
  first reader with the CPU's write in it, and the presents going on once the helper is idle (`-held`; with the hold
  disabled it fails four of its 17 checks); off doing nothing and the first read copying the pool whole as before
  (skipped without a device or write tracking).
- `gfx-vk-import`: pool memory obtained the game's way (alias pages committed on first touch) imported, the GPU's
  write landing in the game's memory, then host-visible allocations still possible.
- `gfx-vk-replay-pools-lazy`: `gfx-vk-replay` once with each `--vk-pools-lazy` (0, 1, 2, 3), its read-back regions zeroed
  before each run: every run's pictures right, the six regions the same bytes in all four, and the counts of each
  value (with 2 the CPU-visible pool went to the helper; pool B, the GPU's only, waits for a first use with 1 and 2).
- `gfx-vk-pools-*` (`runtime/tests/test_vk_pools.c`), pools of the test's own memory given to a running back end
  with `--vk-pools-lazy 2`; where the helper is is made certain by a hold (`vk_pool_test_hold`: the helper stops
  after it claimed that pool until a thread waits for it), never by a sleep:
  - `-queue`: with the helper held on the first pool, a second is used (imported by its user), a third finalized
    (never imported), a GPU-only one never queued; the first finalized while the helper holds it (the finalize waits,
    1 wait); the counts; a GPU copy out of the used one and out of the GPU-only one gives their bytes.
    It also checks that only the helper prepares CPU-cached GPU-uncached pools, that each page keeps its
    contents and that a GPU copy through a previously untouched destination preserves the data.
  - `-busy`: a pool used while the helper imports it: the user waits (1 wait), the helper imported it once, nobody
    else; a GPU copy gives its bytes;
  - `-threads`: 8 threads make 48 pools at once, use every other one at once and finalize every third, the helper
    running: each pool used is whole, the counts add up, a GPU copy out of each live pool gives its bytes;
  - `-restart`: the back end ended and made again three times, the helper busy, held or idle at the end: no
    `vk-pool-import` thread is left, each start counts its own pools;
  - `-same-bytes`: 0, 1 and 2 each: a GPU copy out of a CPU-visible pool and out of a GPU-only one gives their bytes.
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

- `vk-mem-times`: the allocation times' sums and which usages count as drawn into. `gfx-vk-mem-holes` also refuses an image
  three times and takes it at the fourth try (`memory.md#waiting-for-memory`), and checks that a target and a texture never
  share a block.

## Known problems

- Write tracking exists on Windows only (`GetWriteWatch`); Linux reads pools in place (slow on a discrete GPU) and has
  no copy mode until it tracks writes (soft-dirty bits or userfaultfd, not written).
- Copy mode uploads a lot (15.9 GB in 85 s on the route): the court runs at ~50 fps on the PC measured.
- GPU memory past the mirrors' budget is not evicted: further pools are read in place (`ARCHITECTURE.md` section 8's
  eviction order is not written).
- `--vk-pools-lazy 2` can lose bytes the game writes (`#bytes-lost-in-an-import`), failed its pre-set rule by one frame and is measured on one route, one GPU
  (`#lazy-import`). A pool the helper has not reached is imported by its first use on the replay thread,
  as with 1; how many that leaves on a load is what the end line counts.
- A pool finalized while it waits for the helper keeps its ticket in the queue until the helper reaches it and
  passes it by (it is not searched out of the queue).
- A host-memory import costs the length of the committed run after the pool (`#lazy-import`, what makes an import
  long): 14-22 ms each on the court load, during which the replay thread's write-tracking queries and submissions
  wait (`GetWriteWatch` 1.4-1.6 ms a call while the helper imports, 0.00-0.21 ms while it is idle; `#mirror-ahead`,
  which holds its fills meanwhile). The optional Windows reservation layout shortens both Vulkan calls in a synthetic
  load. Court intervals, the cost of more reservations at startup and during memory reports in the game, and other GPU
  vendors still need measurement. Linux uses its original mapping. [Benchmark and route](#bounded-host-imports).
- The whole-pool copies into new mirrors read the imports at 2.8-5.3 GB/s (198.7 MiB in 70 ms on the court's first
  frame, 258 MiB in 48 ms in the intro after it): they stay with `--vk-mirror-early` (43.6 of the court frame's 95 ms of
  GPU work in the instrumented run of `#mirror-early`). `--vk-mirror-ahead` makes them ahead, a few at each present of the loading
  screen, as the old project does (see the [measurements](#mirror-ahead) for why it remains optional).
- `--vk-mirror-ahead` does nothing while the import helper has work, so a load during which the helper never goes
  idle gets no mirror made ahead (the end line's "held" count says how many presents were held; 97-202 of about 7,500
  on the court route, the mirrors made in the helper's idle stretches).
- `--vk-mirror-ahead` makes no mirror for a pool that holds only zeros at its turn (it looks again 30 presents
  later), so a pool filled late in a load is made by its first reader; and it follows the game's creation order only,
  so a load that makes many never-read pools first can use the unread cap (512 MiB) before the court's pools are
  made: the end line's "never read" figure shows it.

## Code files

| File | Contents |
|---|---|
| `runtime/gfx/vk/vk_mem.c` | device memory blocks, buffers, upload arenas |
| `runtime/gfx/vk/vk_pool.c`, `vk_pool_int.h` | pools: the table, import, mirrors and their refresh, mirrors made ahead (`#mirror-ahead`) |
| `runtime/gfx/vk/vk_pool_lazy.c` | imports not made when the pool was (`#lazy-import`): at a first use, by the helper, the waits, the counts and end lines |
| `runtime/gfx/vk/vk_pool_copy.c` | copy mode (`#copy-mode`): each pool's own buffer, uploads of written pages, write-backs |
| `runtime/gfx/vk/vk_pool_import.c`, `vk_pool_import.h` | `--vk-pools-lazy 2`: the helper thread and its queue; whether it has work (`vk_pool_bg_pending`, `#mirror-ahead`'s hold) |
| `runtime/gfx/vk/vk_sync.c` | the command buffer of a job's mirror copies, submitted before the job's; a present job's start calls `vk_pool_present` |
| `runtime/gfx/vk/vk_tex_gc.c` | textures given back with their pools: the live pools, the posted release, the images waiting for the GPU |
| `runtime/gfx/vk/vk_retire.c`, `vk_retire.h` | objects the replay thread lets go during a job, destroyed once that job completed (`#objects-let-go-during-a-job`) |
| `runtime/platform/win32/plat_win32_mem.c`, `runtime/platform/linux/plat_linux_mem.c` | `plat_mem_written` |
| `runtime/tests/test_vk.c` | `gfx-vk-replay`, `gfx-vk-replay-mirror-sync`, `gfx-vk-replay-pools-lazy`, `gfx-vk-import`, `gfx-vk-tex-release`, `gfx-vk-mem-holes` |
| `runtime/tests/test_vk_parts.c` | `gfx-vk-retire` |
| `runtime/tests/test_vk_pools.c` | `gfx-vk-pools-queue`, `-busy`, `-threads`, `-restart`, `-same-bytes`, `-ahead-first`, `-ahead-budget`, `-ahead-freed`, `-ahead-early`, `-ahead-lazy`, `-ahead-held`, `-ahead-off`, `-lazy-fill`; `gfx-vk-never-written` ([virtual textures](vk-formats.md#virtual-textures)) |
