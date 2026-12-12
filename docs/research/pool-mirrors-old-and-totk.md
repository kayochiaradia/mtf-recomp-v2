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
