# Memory and CPU accounts: where the RAM, the GPU memory and the CPU time go

## What it is

One place that adds up what the runtime uses of the computer, written at the end of a run (and every N seconds on an
option) beside what the system itself reports, with the difference shown as "unaccounted":

- **host RAM** by row (the guest's regions, the game's NVN pools by class, host stacks, mapped Vulkan memory, the
  program image, other private memory), as committed bytes and as bytes in RAM now;
- **GPU memory** per Vulkan memory heap by what the back end allocated it for, beside the driver's own count and
  budget for the process (`VK_EXT_memory_budget`);
- **CPU time** per host thread, named, and for each waiting loop how often it woke and how often it woke with
  nothing to do.

A change to how the runtime uses memory or the CPU is judged with these tables on a fixed route, before and after.

## How it works

### Host RAM

`core/base/mem_account.c`. A row is a name in a group (`ma_row`); rows get their numbers in one of three ways:

- **by address range** (`ma_range`): the owner of a reserved range registers it once (the guest's regions in
  `mem.c`, each guest thread's host stack in `kern_thread.c`, each mapped Vulkan block in `vk_mem.c`). At a report
  the account walks every committed region of the process (`plat_mem_walk`) and gives each region's committed and
  resident bytes to the row whose range holds it. Nothing has to count its own commits and decommits, so the rows
  cannot drift from the truth;
- **by count** (`ma_add`): an allocator that uses the C heap adds and subtracts its bytes (the submissions' records
  in flight, the shader code the front end keeps, the SPIR-V kept for pipeline variants). These are parts of the
  row "other private memory";
- **by probe** (`ma_probe`, `ma_set`): a function run at each report that measures something then (the game's
  pools by class, asked of the system page by page; the textures by class).

Every committed region no range claims goes to a built-in row by its kind: the program's own image, other images
(libraries, drivers), mapped files and shared sections, or **other private memory** (the C heap, the driver's
allocations, SDL, the decoders). Inside "other private memory" the counted parts are listed and the rest is printed
as *unaccounted*, with the largest unclaimed allocations (address, committed, in RAM) so that the next row to add
can be found. The sum of the rows is every committed byte of the process by construction.

A part row ("of it:") describes bytes already inside its parent's number; it is never added to the sum. The pools'
rows are parts of the alias region and the heap: an imported pool is the game's own memory, not more memory.

"Committed" is what the system has promised (it counts against the commit limit: RAM plus page file). "In RAM" is
what is in the process's working set now (`QueryWorkingSetEx` on Windows, `mincore` on Linux). A committed page
that was never written costs commit and no RAM.

### What the system reports

`plat_process_memory_ex` (`platform/win32/plat_win32_acct.c`, `platform/linux/plat_linux_acct.c`): the process's
private commit and its peak, the private working set, the whole working set and its peak, and the computer's RAM
(total, free) and commit (limit, in use). On Windows these are the Task Manager's "Memory" (private working set)
and "Commit size" columns; on Linux `VmRSS`, `RssAnon` and `VmData`-like sums of `/proc/self/status`.

For an individual Linux range, `plat_mem_usage` counts readable or writable mappings in
`/proc/self/maps` as committed, matching the full walk's convention. This estimates accessible
space. It is not a promise of physical memory. The query rounds to host pages and checks only
those accessible intervals with `mincore` for residency. Untouched pages can therefore count
toward commit without appearing resident. Reserved, inaccessible pages contribute to neither.
The full walk also uses `maps` when residency was not requested, and `smaps` when it was.

Three figures must be read together, and a change that only moves bytes from one to another is not a saving:
private working set (RAM the process alone holds), commit (what it could come to hold) and GPU memory (dedicated
and shared; shared GPU memory is system RAM).

### GPU memory

`vk_mem_alloc` gives every allocation to a row of its memory type's heap named by its purpose ("texture", "pool
mirror", "upload arena", "frame image" and so on), and takes it back at the free. Probes add:

- "free inside the back end's 64 MiB blocks": bytes of the blocks no allocation uses (fragmentation and slack);
- the classes of "texture" as parts: storage's pool finalized by the game, ASTC decoded to RGBA8, GPU-written
  (targets, storage images), sampled from a CPU-visible pool, sampled from a CPU-invisible pool, and (any class)
  not used for 1,800 jobs. Finalizing a pool removes its images from these classes on the replay thread.
  Their allocations still count in the parent texture row until the GPU fence permits destruction.
  The final `vk tex` line reports the peak bytes waiting for that fence;
- "NVN pools imported": the game's own memory the driver counts in a heap because it was imported
  (`VK_EXT_external_memory_host`). It is the same RAM as the pools' host rows, not a second copy.

Beside the rows the report prints the driver's usage and budget for the heap (`vk_mem_budget`; without the
extension only the heap's size) and the difference as unaccounted: the driver's own memory (swapchain images,
pipelines, descriptor and command pools, shader caches).

Which heap is which is printed in the heap's title: device-local (the GPU's own memory on a discrete GPU) or host
(system RAM the GPU reads: "shared GPU memory" in Windows). An integrated GPU has only heaps of system RAM.

### CPU time

`core/base/cpu_account.c`. At the end of a run every thread of the process is listed with its CPU time
(`plat_threads_list`), sorted, with the name the runtime gave it. On Windows the time is the thread's cycle count
(`QueryThreadCycleTime`, turned into seconds by the counter's rate measured over the run); the system's user and
kernel times (`GetThreadTimes`) are printed in brackets beside it and are not trusted: they are sampled at the
clock tick, and a thread that wakes in step with the clock is charged whole ticks (the 4 ms hid sampler showed 6.7 s
of kernel time in 104 s that way; its sleep, timed alone, uses none). On Linux the times are
`/proc/self/task/*/stat`'s. Threads that already ended are kept:  the platform layer notes a thread's time when it
ends, so that it is not lost. A guest thread's label comes from the kernel (`kern_thread_label`): the
game's thread id, the name the game gave the thread when it has one (read from the SDK's thread object; shown only
when it is printable text), its priority, and how many SVCs, sleeps, yields and waits it made, and its host
stack's committed and resident size. The sum of the threads is printed beside the process's CPU time by the
tick-sampled count (the two differ by the sampling error and by threads of a library or driver that ended).

A waiting loop declares itself (`ca_site`) and reports each wake-up with whether there was work (`ca_wake`):
the replay and completion threads' queue waits, the present thread's 10 ms poll, the hid sampler, the gamepad
reader, the audio DSP's wait.

### The load line

`core/base/cpu_load.c`, every 60 s of a run, in the log: `cpu: 60 s: the PC 45% busy: this game 30%, other programs 15%
(of 16 processors); core clock 4.80 GHz; 180 threads, the busiest in % of one processor: ...`. A frame rate that falls
with the minutes has three causes the other lines cannot tell apart: another program took the processors, threads of
ours pile up, or the processor lowered its clock (heat, battery). The PC's load is `GetSystemTimes` on Windows and
`/proc/stat` on Linux; the clock is measured by a chain of multiplications for 5 ms. The thread sleeps in between.
Every thread name counts (mkw-recomp keeps 64; this game runs 159 threads under about 120 names).

### How to measure

`tools/gfx/hw_measure.py --route menu|practice|freeplay|tournament --label <name>` runs a route three times from
the same save state, windowed, without sound, and prints the medians of the account's rows at the end of the run
beside what the system counts from outside the process while it runs (working sets, commit, and the `GPU Process
Memory` counters: dedicated and shared). It waits while another `mtf-recomp` runs and records the computer's CPU
use and free RAM before each run. The routes are pad scripts under `docs/dev/game/routes/`:

| Route | Script | State measured |
|---|---|---|
| `menu` | `main-menu.txt` (a save past the tutorial) | 60 s on the main menu |
| `practice` | `practice-vk.txt` (an empty save) | 60 s standing on the practice court |
| `tournament` | `tournament-vk.txt` (a save past the tutorial) | 60 s in a Tournament match on the stadium grass court, waiting to serve |

A change that must not alter the picture is checked two ways: screenshots of the same frames compared before and
after (the tolerance stated with the result), and `tools/gfx/flicker.py` on runs of consecutive screenshots
(`--shots a-b`), which flags a tile that differs from both neighbouring frames while those agree: the change may
not add a flagged frame.

### Measured

2026-12-07, i9-11900K, 64 GB, RTX 5080 (discrete), NVIDIA 621.47, Windows 11 Pro, window 2560x1440, commit 28ef2f6
plus the change measured. Three runs of each route, medians, what the system counts at the end of the run. "Before"
is `--vk-mem-trim 0 --vk-pools-lazy 0` (the old paths), "after" the defaults (`vk-memory.md#lazy-import`,
`vk-memory.md#giving-memory-back`).

| Route | | Private working set | Commit | GPU dedicated | GPU shared | Frame time p99 |
|---|---|---|---|---|---|---|
| menu | before | 2,287 MiB | 3,067 MiB | 724 MiB | 1,735 MiB | 17.4 ms |
| menu | after | 1,144 MiB | 3,063 MiB | 721 MiB | 540 MiB | 17.4 ms |
| practice | before | 4,647 MiB | 6,634 MiB | 1,915 MiB | 3,791 MiB | 26.5 ms |
| practice | after | 2,651 MiB (peak 3,183) | 6,023 MiB | 1,909 MiB | 937 MiB | 22.4 ms |
| tournament | before | 4,138 MiB | 6,629 MiB | 2,410 MiB | 3,241 MiB | 33.5 ms |
| tournament | after | 2,398 MiB | 6,537 MiB | 2,414 MiB | 867 MiB | 30.5 ms |

- RAM in use falls by 1.1 GiB on the menu and by 1.7 to 2.0 GiB in a match; "GPU shared" (system RAM the driver
  pins for imports and upload arenas) falls by 1.2 to 2.9 GiB. Commit and the GPU's own memory do not change: those
  are the next targets (the pools' commit, textures decoded from ASTC, images never freed).
- The practice court appears about 5 s sooner (first frame of the court at 39.1 to 39.7 s, before 44.1 to 45.1 s).
  The longest stretch without a new frame during that load grows from 1.6 s to 3.0-3.7 s: the same load in less
  time, with fewer frames of the loading screen in between. Not explained further.
- The replay thread's CPU time grows (practice 26.0 s to 30.1 s of a 100 s run, tournament 37.2 s to 39.7 s), all of
  it kernel time. Cause not established (candidate: page faults on memory the driver used to pin).
- Pictures: the same frames of the six runs of a route differ between the two configurations as much as between two
  runs of one configuration on the menu and in the match; on the practice court they differ more (mean 2.2 to 3.5
  of 255, against 0.6 to 2.1), because the court starts 5 s sooner and a frame number is another moment of the
  scene: cloud shadows and the characters' idle animation, by eye nothing else.

## What the console does

The console has 12 GB for everything, one memory for the CPU and the GPU: a texture exists once, in the pool the
game streamed it into. The game is given a fixed share (this runtime gives it a pool of 9,809 MiB, `memory.md`).
There is no host process around the game there; nothing on the console corresponds to these accounts.

## What we do the same and where we differ

The accounts change nothing the game sees. They read the system's page tables and thread times at the end of a
run (the report of a practice-court run takes about 3.5 s, after the last frame) and on the `--mem-report` period,
on the thread that asks; the periodic report is off by default because its walk competes with the game for the
address-space lock.

The same bytes can appear in three places on a PC where the console has one: the game's pool (host RAM), the
Vulkan image made from it (GPU memory) and, for a mirrored pool, a device-local copy. The tables are how each is
seen; `vk-memory.md` has the rules for what may be released.

## Options

| Option | Meaning |
|---|---|
| `--mem-report N` (`MTF_MEM_REPORT`) | also write the memory account every N seconds (0, the default: only at the end of a run) |
| `--mem-scan-pools 1` (`MTF_MEM_SCAN_POOLS`) | measuring: also count the pages of CPU-inaccessible pools that hold data (any non-zero byte); reads every such page at each report. For a scene at rest: a pool freed while it is read would fault |

The reports go to the log (`mem account`, `cpu account`) and to `<log>-mem.tsv` (`when`, `seconds`, `table`, `row`,
`committed`, `resident`) and `<log>-cpu.tsv`.

## How to test it

- Self-tests `mem-account` (rows, parts, ranges over memory the test commits and touches, the sum against the
  system's figure, the table file) and `cpu-account` (a thread that burns CPU is listed with its name after it
  ended, plus a wait site's counts). Run the accounting tests before the Vulkan group. Repeated
  device starts during a full self-test can fill all 512 ended-thread rows. Once full, the last
  row aggregates subsequent exits and cannot retain the individual name checked here.
- `tests/test_hw_tools.py`: the flicker test on made-up frames, the measurement tool's medians.
- A run with `--gpu vulkan`: the end of the log has the tables; "sum of the rows" against "private commit", and per
  heap "the back end holds" against "the driver counts".

## Known problems

- "Other private memory" is mostly unaccounted (about 1 GiB committed on the practice court, 0.4 GiB of it in
  RAM): the C heap and the GPU driver's own allocations are not told apart.
- The driver's own GPU memory (about 0.4 GiB on the practice court) cannot be broken down from outside it.
- The game's thread names depend on an SDK structure offset that was not measured for this SDK version: a thread
  whose name is not found is listed by id only.
- Not run on an integrated GPU, on AMD or Intel, or on Linux with a real GPU (`docs/tested/README.md`).

## Code files

| File | What it holds |
|---|---|
| `runtime/core/base/mem_account.c`, `.h` | rows, ranges, probes, the report and its table file |
| `runtime/core/base/cpu_account.c`, `.h` | threads' CPU time, wait sites, the report |
| `runtime/core/base/cpu_load.c`, `.h` | the load line, once a minute |
| `runtime/platform/win32/plat_win32_acct.c`, `runtime/platform/linux/plat_linux_acct.c` | the system's figures, the walk of committed regions, pages in RAM, thread times |
| `runtime/gfx/vk/vk_mem.c`, `vk_tex.c`, `vk_pool.c` | the GPU rows and probes |
| `tools/gfx/hw_measure.py`, `tools/gfx/flicker.py` | the measurement runs; the flicker test |
