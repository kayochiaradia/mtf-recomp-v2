# Pool mirrors, imports and write tracking: the old project and totk-pc-recomp

Why the old project (`MarioTennisFeverRecomp`, MIT, read at `cf470a7`, consulted only: no code taken) loads a court
more smoothly than this one, and which of totk-pc-recomp's memory changes (MIT, read at `1657c6b`; the old project
started from a snapshot of its runtime of 2026-11-07 and does not hold its later commits) each project has. Read on
2026-12-12 for plano-27's leads (a) and (b): the court's first frame bound by the GPU, and the Controls screen's waits
on the helper's imports (`docs/dev/reference/vk-memory.md#mirror-early`, `#lazy-import`). Nothing was ported; the
changes that came of it are this project's own (`--vk-mirror-early`, and `--vk-mirror-ahead` of 2026-12-12: the idea
of `stage_ahead` written again on our import and write tracking, no code taken from `233038d`; it differs in making
a mirror only for a pool the CPU wrote, a 2 MiB budget a present instead of 4 MiB, the GPU's copy straight from the
import instead of a CPU `memcpy` into staging, and a cap on the mirrors no job read: `vk-memory.md#mirror-ahead`).

## What the old project does with a pool the CPU can access

- **No import of host memory on a discrete GPU** (its commit `233038d`, 2026-11-11, "no host-memory import at first
  use"): at the replay's first use of such a pool (`runtime/vk_memory.c`: `resolve_locked` -> `stage_lazy` ->
  `stage_pool` -> `mirror_create`), the pool gets a device-local mirror and no import. Host memory is imported only
  for the ranges the GPU writes (`stage_window`, at least 64 KiB; after 32 windows the rest of the pool at once), for
  a pool used outside a recording, a pool the CPU cannot access, a pool refused a mirror, and on an integrated GPU.
- **The mirror is filled by the CPU**: `staged_copies` copies the guest's pages into host-visible staging (32 MiB at
  most a buffer) with `memcpy`, then records `vkCmdCopyBuffer` into the mirror, in the prologue of each part, on the
  thread that replays (the game's own thread there: its replay is synchronous by default).
- **Mirrors made ahead** (`stage_ahead`, same commit): at each present, up to 8 CPU-written pools with no buffer yet,
  within 4 MiB of first copy (a larger pool in 4 MiB steps, one a present), get their staged mirror, oldest first; their
  first use later only syncs them. Its own comment measured the match load: of about 100 pools made over 120 presents
  of the loading screen, 12 were left to the first match frame, 7.7 ms of copies there.
- **Frozen regions**: `freeze_pass` (in `vk_mem_mirror_begin`, at most 32 regions a submission) calls `memory.c`
  `mem_freeze`, which makes the committed pages of a 2 MiB region read-only once it has gone 60 submissions without a
  write (`freeze_idle`, `MTF_FREEZE_IDLE`), not within 5 s of a thaw nor while a GPU write into it is pending; a write
  fault thaws it. A frozen region also ends a run of committed pages with the same protection, which is what a
  `VirtualQuery` walks (below).

So its court frame reads mirrors filled over the loading screen, and its imports are few and small.

## totk-pc-recomp's commits against the two projects

| totk commit | Date | What it does | Old project | This project |
|---|---|---|---|---|
| `d7d3f1c` (merges `72183a5`, `1632bbc`, `db1c764`) | 11-29 | Mirror floor: the three rows below | not applicable: `mirror_create` checks GPU memory only | not applicable: `mirror_make` stops at half the largest device-local heap or a failed allocation |
| `72183a5` | 11-27 | Mirrors refused only below a 512 MiB system-memory floor, not at the 1,536 MiB reserve | not applicable | not applicable |
| `1632bbc` | 11-27 | On a UMA GPU mirrors keep the reserve; bytes mirrored since the last room query count | not applicable: UMA imports | not applicable: UMA reads in place (`decide`) |
| `db1c764` | 11-27 | The floor asks for a whole 256 MiB allocator block of room | not applicable | not applicable |
| `a646b47` | 11-29 | Pools refused a mirror are retried every 30 frames, 4 a pass | no: a refusal is final | no: `M_REFUSED` is final (`#known-problems`) |
| `26ac55d` | 11-29 | The retry takes up to 32 pools or 64 MiB a pass | no | no |
| `adff250` | 11-29 | Merge of the two rows above | no | no |
| `3866576` | 11-29 | Readers answered a frame early wait for the part that wrote their range | not applicable: no early answer | not applicable |
| `f5d8051` | 11-29 | Staged syncs copy past an earlier value's change mask instead of waiting for its write-back | not applicable: GPU-written ranges are imported windows, copied on the GPU in queue order | not applicable: GPU writes stay in the import (`vk_pool_wrote`) |
| `8d83e64` | 11-29 | A staged range is copied plainly once every part that wrote it is done | not applicable | not applicable |
| `30ec3e4` | 11-29 | Merge of the three rows above | not applicable | not applicable |
| `b5ed90f` | 12-04 | Regions freeze after 8 idle submissions unless they churned; reverted on 12-05 (`7f54bcf`) | no: 60 submissions | no: nothing freezes |
| `4093f7f` | 11-30 | The first merge of the same branch; reverted on 12-05 (`206a623`) | no | no |
| `537795f` | 11-30 | A region is kept from freezing only while a file read or import into it runs, not 5 s after | no: 5 s | no |
| `a0587b5` | 11-24 | An import also commits the heap chunks its host-pointer alignment widens into | not applicable: the heap is committed whole | partly: a pool's own range is committed in 2 MiB chunks when made (`nvn_pool.c` -> `mem_fault_retry`); no widening commit |
| `4f5a9d4` | 11-24 | `heap_lazy = 1`: the heap committed 1 MiB at a time on first fault (Windows, off by default) | no | yes, by default: committed on first touch in 2 MiB chunks, heap and alias region (`core/memory/mem.c`) |
| `90fa6e1` | 11-08 | The submitting thread no longer waits for the recorder | no: `rec_submit` drains | not applicable: the game's threads only queue; `vk-replay` records and submits |
| `76c55e3` | 11-06 | Recording copies freed outside the lock, a block cache, pin lists | yes | no: `nvn_cmdbuf.c` allocates each copy and frees it under its lock |
| `4647c8d` | 11-29 | Pool teardown waits on a queue marker outside the queue lock, not `vkQueueWaitIdle` under it | no | not applicable: a finalized pool is freed after its last job completes, no wait |
| `2d92565` | 11-08 | 20 us of polling before kernel waits; the recorder polls 60 us | no | partly: `--mutex-spin`, mutex waits only, 0 by default |

None of the totk commits explains the difference the owner sees: the old project's advantage is its own `233038d`
(no import, mirrors made ahead) and the freezing it inherited from totk before the snapshot.

## Why a `VirtualQuery` costs milliseconds here

Measured outside the game (`vq`, a throw-away micro-benchmark, not in git; an idle machine, Windows 11 Pro
10.0.26200, i9-11900K): one 64 GiB reservation, committed in 2 MiB chunks that are written to. `VirtualQuery` of an
address inside a run of committed pages with the same protection returns the whole run and takes time in proportion to
it: 4.9 ms with 0.5 GiB beyond the address, 7.9 ms with 1 GiB, 14-21 ms with 2 GiB, with or without
`MEM_WRITE_WATCH`; 0.005-0.013 ms when every other 2 MiB chunk is left uncommitted. The NVIDIA driver (621.47) queries
the address space when it imports host memory; the game's alias region holds runs of GiB, so each import in this
project pays for the run after its pool (`vk-memory.md#lazy-import`, "what makes an import long").

## Consecutive draws on the clay court

At `cf470a7` the old port's `runtime/gfx/vk/vk_exec_draw.c`, in `bind_resources`, checks whether the
previous graphics bindings can serve the next draw. The v2 implementation compares resolved descriptor
values after accounting for resource reads and writes; its guest memory can change between commands.
See [banks and descriptors](../dev/reference/vk-backend.md#banks-and-descriptors).

The same revision's `bind_vertex_buffers` tracks the resolved slot values and emits a Vulkan bind when they
change. The v2 replay resolves pool reads first, retains the recorded slot values for that command buffer and
binds each contiguous run of changed slots. This preserves the pool's read tracking and leaves holes untouched.

The old port's scheduling trace at this revision records CRIT_WAKE with the guest handle and the host
timestamp before signaling its condition variable. Its CRIT thread table maps guest handles to host thread IDs.
That permits a comparison with v2's sampled grant timestamps using Windows scheduler events; see
[wait counters](../dev/reference/threads.md#wait-counters).

## Follow-up on recording and draw state (2026-12-14)

These three candidates from the DKB and Tears of the Kingdom runtimes were investigated on the v2 clay route.

- DKB removes a retired command recording from its shared tables under the lock, then frees its memory after
  releasing the lock. Tears of the Kingdom can also give a sufficiently full recording buffer to the finished
  recording. In v2, `EndRecording` allocates and copies the stream, and `retire_bucket` calls the allocator while
  holding the shared recording lock. Measure time holding and waiting for that lock during the entrance separately
  from guest mutex waits. Count copied bytes by recording size before trying buffer ownership transfer.
  [DKB recording retirement](https://github.com/Lucas-blip-png/dkb-pc-recomp/blob/729d5876b8ee46ecade7acff3f3ee7d5f9e3f689/runtime/nvn_api_cmd.c#L1006-L1049), [TotK buffer handover](https://github.com/valentderah/totk-pc-recomp/blob/a08476d1d70f9b88148bf60b630d14201d849fcb/runtime/nvn_api_cmd.c#L925-L945).
- TotK tracks the layout of the bound descriptor sets across draws. V2 already shares the layout between
  pipelines for a program, but compares resolved values only when the previous graphics pipeline object is
  identical. In the local key cache after the 126-second run, 2,594 of 3,267 distinct graphics states belonged
  to groups with multiple states sharing their shader keys and viewport-correction mode. The cache includes
  earlier runs and has no draw order. Count consecutive pipeline changes with the same layout, binding order
  and resolved values in an actual match. Pool read tracking and writable-resource side effects still apply.
  [TotK descriptor state](https://github.com/valentderah/totk-pc-recomp/blob/a08476d1d70f9b88148bf60b630d14201d849fcb/runtime/vk_exec_draw.c#L4344-L4351).
- TotK compares individual dynamic-state values. V2 tracks viewport and scissor separately but groups depth and
  stencil, and groups raster settings. A single changed member re-emits other commands in that group. Count those
  commands per frame before splitting the comparisons. Preserve the full first draw in each new command buffer.
  [TotK dynamic-state recording](https://github.com/valentderah/totk-pc-recomp/blob/a08476d1d70f9b88148bf60b630d14201d849fcb/runtime/vk_pipeline.c#L3505-L3548).

Compare the first 11.5 seconds on court and the following 33 seconds of play separately. Useful outcomes are
the number of frame intervals above 100 ms at the entrance, recording time, presented frame intervals and
expired or replaced slots. Test each candidate on the same route with alternating control and trial runs.

### Recording lock trial

On 2026-12-14, four Windows runs used the same 126-second 1440p Academy clay route on the i9-11900K and
RTX 5080. The trial detached retired recordings under the registry lock and freed them after unlocking.
Both binaries timed every 64th acquisition per thread at all four registry lock sites. The entrance sample
uses roughly quarter-second batches reported from 0.25 to 11.5 seconds after the court marker.

| Run order | Sampled acquisitions | Mean acquisition time (µs) | Mean time holding the lock to retire recordings (µs) | Entrance frames over 100 ms |
|---|---:|---:|---:|---:|
| Control 1 | 22,807 | 0.234 | 1.79 | 6 |
| Trial 1 | 23,817 | 0.230 | 1.20 | 7 |
| Trial 2 | 23,956 | 0.213 | 1.09 | 7 |
| Control 2 | 23,567 | 0.210 | 1.75 | 4 |

Mean acquisition time includes immediately successful calls and clock overhead. The allocator spent less
time inside the lock in both trials, but mean acquisition time stayed in the control range
and both entrances had more long frames. The original retirement path is retained.

### Per-command dynamic state

Two isolated dynamic-state trials on that route counted 3,009,987 commands issued out of 12,198,960
previously needed by the group-based path, and 2,962,435 out of 11,986,201. The counts cover the 14 depth
and stencil commands and nine raster commands on group changes, including first use. Viewport and scissor
are separate. CPU recording averaged 7.39 and 7.43 ms in the match section (7.87 ms in the intervening
control), with three and one replaced or expired slots (zero in the control). One attempted run stopped
on a guest null read at 0.33 seconds, with zero draw-state commands recorded. Its replacement completed
the route. The incomplete run is excluded from timing.

### Pipeline switches with the same layout

The descriptor-only trials observed 481,105 and 475,827 graphics pipeline switches where the preceding
descriptors had the same layout. Comparing the resolved entries avoided 3,559,710 of 4,572,413 and
3,526,869 of 4,525,178 writes on those switches (about 78% in each run). CPU recording in the match averaged
8.05 and 7.23 ms. The intervening control averaged 7.87 ms. The three-strip GPU replay now also switches
the color write mask for the middle draw and switches back while changing the texture data for the last
draw, exercising two pipelines sharing a layout.

### Combined build without diagnostic counters

The v2 runtime uses both graphics changes and the original command recording lock. A fresh build of the
control and of the combined changes was checked for the absence of the temporary timing and census code.
Each ran twice in the order below. All runs used the same opponent, court and settings. Entrance counts
are guest present intervals in the first 11.5 s. The other columns use the next 33 s of Vulkan presentation.

| Run order | Entrance frames over 100 ms | Mean presented FPS | Reciprocal p99 interval (FPS) | Mean CPU recording (ms) | Replaced or expired slots |
|---|---:|---:|---:|---:|---:|
| Control 1 | 2 | 59.97 | 54.60 | 7.83 | 0 |
| Both 1 | 5 | 60.00 | 55.89 | 8.30 | 0 |
| Both 2 | 4 | 59.95 | 55.75 | 8.08 | 1 |
| Control 2 | 7 | 58.73 | 54.37 | 8.67 | 1 |

The two graphics changes remove repeatable driver work. The combined runs improved reciprocal p99 in
both pairs. Each build had nine entrance intervals above 100 ms in total and one dropped presentation
slot during play. Presented play intervals above 25 ms numbered 2 and 5 in the controls, 0 and 1 in the
combined runs. The second control included a 453.9 ms interval, so the average from this run is especially
sensitive to a single hitch. Mean recording time improved in only one pair.

## Texture change detection and mirror fills (2026-12-17)

Source reviewed: TotK Recomp `386de5197938bc5a3ffb706262a988f7f689a857`, MIT. The local evidence comes from
the four 126-second Academy clay runs on Windows, i9-11900K, RTX 5080, driver 621.47, v2 `05e3664` with
the working-tree changes described in [the pipeline lookup measurements](../dev/reference/vk-pipelines.md#dynamic-state-and-the-key).

1. **Check written pages before hashing a texture.** TotK takes one write-watch snapshot per 2 MiB region per
   submission and compares page generations at texture bind. In v2, `stale` already skips GPU-owned textures
   and repeated checks in a frame. Even so, v2 hashed 4,399–4,787 MiB per route in 810–891 ms, with only 35–37
   reuploads after CPU writes. The first experiment should count how many hashed bytes a shared page-generation
   snapshot would exclude while running the current hash as a verifier. Integrate with the mirror reader, which
   resets write-watch bits in `refresh_range`. Independent consumers resetting those bits can lose each other's
   updates. Include aliased storage, writes between submissions, and the existing hash fallback when tracking
   is unavailable. Record time and mismatches by frame, especially at the court entrance. The totals alone
   do not identify which frames stall. [TotK texture binding](https://github.com/valentderah/totk-pc-recomp/blob/386de5197938bc5a3ffb706262a988f7f689a857/runtime/vk_texture.c#L1394-L1408),
   [region snapshots](https://github.com/valentderah/totk-pc-recomp/blob/386de5197938bc5a3ffb706262a988f7f689a857/runtime/vk_memory.c#L1213-L1220).
2. **Measure how much of each first mirror fill a draw uses.** V2 refreshes changed pages in the granules
   read by a job, but its first early fill still schedules the full pool. In control 2, 173 mirrors were made
   during their first job. The 7,002 MiB of mirror copies include subsequent refreshes. Count first-fill
   bytes separately and count distinct 64 KiB granules used over each pool's lifetime. TotK's count-only
   approach measures this with full copies active. It defaults lazy fills off because an understated binding
   range can leave a GPU read pointing at stale data. [Lazy fill](https://github.com/valentderah/totk-pc-recomp/commit/05a3e36988b7cb4bf31dbeb39714038a73494273),
   [correctness checks and default](https://github.com/valentderah/totk-pc-recomp/commit/6ed3fd19e9ba7400f7b7a10f83f7b4054d814258).
3. **Pool import queries have lower priority on this configuration.** TotK reuses host-pointer memory type
   information across imports. V2's background helper spent 261 ms importing 875 pools in control 2, but the
   three waits for an in-progress import totaled 0.19 ms. Imports performed at first use took another 6.8 ms.
   These figures are for the measured configuration with divided reservations enabled. [TotK import change](https://github.com/valentderah/totk-pc-recomp/commit/d45ef9b20cd6a2ca2277790aea22c5c03a70fb7b).

### Checking the two ideas in v2

The follow-up used the same Windows machine, driver and checkout on 2026-12-17, at native 2560×1440 with
SMAA High. Each 126-second Academy clay Free Play run started with fresh copies of the same warm cache,
configuration and save. The implementation uses the v2 pool lock and write-watch queries. No code was
copied from either reference project.

An instrumented run still hashed all 4,814.9 MiB. For checks from 64 KiB up to 1 MiB exclusive, the page
queries took 36.2 ms and found 3,692.3 MiB clean across 10,951 checks. Hashing these bytes took 687.8 ms.
In contrast, 37 of the 38 checks of 16 MiB buffers detected changes. A second run checked every decision
of the [shared generation table](../dev/reference/vk-backend.md#textures) against full hashes. It classified
3,644.2 MiB as clean in 42.0 ms with zero missed changes. Both runs kept full mirror fills active.

The first run also counted 443.6 MiB of initial early mirror copies. Binding ranges rounded to 64 KiB
covered 111.2 MiB in the first jobs and 122.1 MiB across the route. These ranges are declarations by the
recorder. They cannot prove the shader stays within those bytes. The [lazy mode](../dev/reference/vk-memory.md#mirror-refresh)
therefore remains an experiment.

For comparison, the two earlier CRC32C runs on this route hashed 4,764.2 and 4,787.2 MiB in 890.7 and
866.6 ms. These were historical controls. The four runs below alternate the mirror setting in ABBA order
with the new texture checks active throughout. All used early mirrors and disabled advance fills.
Check time includes page queries and hashes. Mirror traffic includes refreshes over the entire run.
The court sample is the frame with the highest CPU recording time from 1 s before to 0.1 s after the
viewport warning. The entrance covers 11.5 s from that marker and the match covers the next 30 s.

| Order | Skipped MiB | Hashed MiB | Check ms | Mirror MiB | Court GPU ms | Entrance >100 ms | Worst ms | Match recording ms | Match FPS |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| use 1 | 3685.5 | 1071.0 | 120.6 | 6913.6 | 31.15 | 7 | 117.7 | 7.46 | 59.98 |
| lazy 1 | 3673.8 | 1081.3 | 119.8 | 6702.5 | 28.11 | 5 | 111.8 | 7.56 | 59.94 |
| lazy 2 | 3686.8 | 1120.6 | 125.2 | 6725.1 | 32.87 | 5 | 107.1 | 7.50 | 59.98 |
| use 2 | 3697.9 | 1094.2 | 112.0 | 7301.9 | 33.75 | 7 | 118.8 | 7.02 | 60.00 |

Default checks took 116.3 ms on average, about 87% less CPU time than the earlier 878.7 ms over a route.
All four runs reported zero skipped draws and dispatches. Lazy fills reduced total mirror traffic in both
pairs. Match recording was slower in both lazy runs and one presentation slot was lost in the first.
The two pairs do not establish a sustained frame-rate gain or show that the binding ranges cover every scene.

The same four runs created 1,702–1,706 images ahead of time. Of those, 941–944 went unused on this
route. The earlier port (`MarioTennisFeverRecomp`, MIT, `cf470a7`, `runtime/gfx/vk/vk_texture.c`,
`prefetch_cap` and `prefetch_evict`) accounts for the VRAM of unused speculative images. It can retire
up to 16 entries at a time under memory pressure or when its cap is reached and entries are at least
1,800 presents old. V2 [caps prepared host data](../dev/reference/vk-formats.md#prepared-ahead) and
pauses new uploads above 70% of the device budget. Images already made stay with the pool. The image
counts give no byte total for the unused subset. In the first default run no present paused for VRAM.
Measure unused bytes and the cost of a later first use before changing retention on this GPU.

### Wait queues during the entrance

Compared on 2026-12-17 with `MarioTennisFeverRecomp` at `cf470a7a753d3ee1b8ea165717ed3923d40baa3d`
(MIT, `runtime/core/kernel/kernel.c`, `block_inner`, `pick` and `lock_handoff`). The earlier port pushes
at the head and uses an arrival number to break ties. V2 walked to the tail to append and searched from
the head again to unlink the selected thread, both under the kernel lock. The first experiment maintained
the insertion slot and each thread's incoming link, keeping the arrival order and owner checks. It skipped
reassigning other waiters when the selected thread was the only one waiting on that mutex. This is an
independent implementation. The [earlier timing study](../dev/reference/threads.md#the-entrance-convoy-against-the-earlier-port)
found a large difference in host wake-up times. Removing list walks alone may leave that difference intact.

On the i9-11900K above, a local Windows harness extracted the two list helpers before and after the change
and used 2 KiB test nodes. It verified all incoming links, the tail slot and the complete arrival order
after each of 100,000 pseudo-random insertions and removals among 128 nodes. With clang `-O2 -march=x86-64-v3`,
four samples of a million head-to-tail rotations at length 16 cost 18.82–19.79 ns per rotation before and
1.39–1.61 ns after. These timings exclude waiter selection, locking and waking the waiting thread.

For the same Academy clay route, compare the mean of the seven longest entrance intervals even if some
fall below 100 ms. The first pair enables `--wait-stats 1` to separate the unlock request through grant
from the grant through reacquisition of the kernel lock. If only the first interval decreases, the list
work explains little of the wake-up delay. The second pair reverses the order with counters off to check
whether shorter intervals persist. Both keep the profile's 50 µs mutex polling budget, split reservations
and `--vk-mirror-sync use`. Compare within each pair because collecting wait statistics changes timing.

| Order | Counters | Seven longest mean (ms) | Worst (ms) | Over 100 ms | Request to grant (µs) | Grant to lock (µs) |
|---|---|---:|---:|---:|---:|---:|
| Original queue | on | 109.08 | 115.6 | 7 | 0.309 | 3.640 |
| Tail and incoming links | on | 112.59 | 120.0 | 7 | 0.312 | 3.808 |
| Tail and incoming links | off | 106.09 | 113.1 | 6 | — | — |
| Original queue | off | 108.61 | 119.7 | 7 | — | — |

The list-only change gave mixed results. The next version narrows the selection itself. Two references
reviewed on 2026-12-17 informed the design. TotK Recomp (`386de5197938bc5a3ffb706262a988f7f689a857`,
MIT, `runtime/kernel.c`) has an optional list of lock waiters. mkw-recomp
(`97364a250b653bbfb0e747d75cedef3d0c3b2346`, MIT, `runtime/core/kernel/kernel.c`) assigns address waits
to separate queues with their own locks. The [v2 implementation](../dev/reference/threads.md#mutexes-and-condition-variables)
keeps one lock for scheduling and queue transitions. It groups mutex waits by owner and uses separate
tables for conditions and address arbitration. No source was copied.

The following two runs used these indexed queues. With counters on, 101,619 grants across the seven longest
intervals averaged 0.161 µs from request to grant, 3.640 µs from grant to reacquisition and 0.047 µs from
reacquisition to a virtual core. The original queue had 95,297 grants at 0.309, 3.640 and 0.045 µs respectively.
The shorter selection time did not eliminate the longer host wake-up. The seven intervals averaged 115.46 ms
with counters and 101.23 ms without, with seven and five over 100 ms. Match presentation averaged 59.99 and
59.96 FPS. The second run reached the viewport marker at 81.35 s, about three seconds later than usual,
so a fixed input script may have changed the entrance. These are follow-up runs without interleaved controls.

### Longshot on PC

Reviewed [Longshot](https://git.magicbean.dev/MagicBeanDev/Longshot) on 2026-12-17 at
`b0630a1b4d294bb998e563d0b434e44206f06031`, GPL-3. Only observations and ideas were used.

- `host/hos_svc.c` briefly checks for a changed lock word before queuing and backs off after repeated
  misses. `host/hos_thread.c` uses different polling budgets by host capacity and thread role. Try 5 and
  20 µs with v2's existing `--mutex-spin` to check the sensitivity to duration against the local 50 µs
  profile. V2 polls after enqueue and after releasing the virtual core. These runs keep that ordering,
  use one budget across threads and leave adaptive backoff out. Separately test whether allowing one
  waiter to poll while the winner resumes reduces the grant-to-lock time at 50 µs.
- `gpu/vk/vk_draw.cpp` (change `3e31bc873468c923543a362f4f782b2ba1f2fa28`) checks for reusable targets
  at the draw site. In the first default texture run above, v2 issued 9,805,060 draws and opened 282,974
  render passes. The Windows AVX2 object had two call sites in `draw` reaching the full pass setup before
  testing whether it could return. The [inline check](../dev/reference/vk-backend.md#replay) uses the two
  existing v2 flags. It keeps the same decision after texture preparation and requires no new state.

With the same indexed queues and route as above, the four runs below allowed one contender to poll
during handover. Each run used the same 11.5 s entrance window and the following 30 s of play. These
runs preceded the inline render pass check. Only the first run enabled wait counters.

| Budget (µs) | Counters | Seven longest mean (ms) | Worst (ms) | Over 100 ms | Shown FPS | Intervals over 25 ms in play |
|---:|---|---:|---:|---:|---:|---:|
| 50 | on | 76.75 | 81.3 | 0 | 59.98 | 2 |
| 50 | off | 74.13 | 79.2 | 0 | 59.97 | 3 |
| 5 | off | 74.03 | 82.1 | 0 | 59.97 | 3 |
| 20 | off | 75.34 | 83.3 | 0 | 59.97 | 2 |

The seven longest intervals with counters had 83,112 grants and 32,925 sleeps, against 101,619 grants
and 75,609 sleeps without handover polling. Grant to lock averaged 1.783 µs, down from 3.640 µs.
The number of grants also changed. These individual, sequential runs support testing the option on
other hosts and leave the best budget and the effect on sustained frame rate open. In a subsequent
50 µs run after the render pass and startup IPC changes, the seven intervals averaged 72.88 ms, but
the next 30 s averaged 57.89 FPS. Frame 5496 took 524 ms from GPU completion to presentation, with
5 ms of GPU work and no pipeline time. The cause of that stall remains unknown.

### Pipeline preparation

[Longshot's preparation change](https://git.magicbean.dev/MagicBeanDev/Longshot/pulls/4103)
(`297126113230120904fb60ebc9e34148f66e8a48`, GPL-3, reviewed 2026-12-17) addresses repeating work
after a separate preparation step. On Linux the two processes share driver cache locations. A marker
and a sample of 48 pipelines let startup check the cached work before repeating the full preparation
of roughly 39,000 pipelines. The Windows builder can overlap preparation with compilation when memory
permits. The reported Linux timing does not predict a Windows result for this game.

V2 creates the listed Vulkan objects inside the running process. A persistent driver cache alone
cannot supply live handles. Check [preparation coverage](../dev/reference/vk-pipelines.md#first-visit-with-the-shipped-list)
and draw waits before adding a second preparation process or loading more translations.
