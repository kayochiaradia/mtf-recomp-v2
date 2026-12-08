# The sampling profilers of totk-pc-recomp and mkw-recomp

Read 2026-12-08 for plano-4 item 2.1 (a built-in sampling profiler). Facts about the sources and what was done with
them; the rules that resulted are in `../dev/reference/profiler.md`.

## Sources

| Project | Where | Commit | Licence | Use |
|---|---|---|---|---|
| totk-pc-recomp | `runtime/prof_win.c`, `runtime/prof.h`, `tools/prof_report.py`, local copy read-only | 3e8137f | MIT, Copyright (c) 2026 Valiantsin Dzerakh | the method (below), written again |
| mkw-recomp | `runtime/core/diag/prof_win.c`, `tools/analisis/windows/prof_win.py`, local copy read-only | 97364a250b653bbfb0e747d75cedef3d0c3b2346 | MIT, Copyright (c) 2026 Adrià | the same profiler grown from totk's: the idle rule, the frame range; read for what changed |
| Microsoft documentation | `SuspendThread`, `GetThreadContext`, `RtlLookupFunctionEntry`, `RtlVirtualUnwind`, `QueryThreadCycleTime`, `NtGetNextThread` (ntdll, not in the SDK headers) | read 2026-12-08 | documentation | contracts only |
| Linux man pages | `tgkill(2)`, `sigaction(2)`, `backtrace(3)`, `clock_gettime(2)` (per-thread CPU clocks) | read 2026-12-08 | documentation | contracts only |

## What the two profilers do

Both are one Windows-only file behind environment variables, started by the runtime when `*_PROFILE=<path>` is set.

- A host thread wakes every 1 ms and visits every other thread of the process: `SuspendThread`, `GetThreadContext`,
  read `Rip`, `ResumeThread`. Between the suspend and the resume nothing allocates, logs or takes a lock: a stopped
  thread may hold the heap's or the loader's lock, and a sampler that needs it deadlocks.
- With chains on (`*_PROFILE_CHAINS`, or the render thread alone) it also copies up to `STK_COPY` bytes above the
  stopped thread's `Rsp` (64 KiB in mkw) into a buffer followed by 64 KiB of zeros, resumes the thread, and only then
  unwinds the copy with `RtlLookupFunctionEntry` / `RtlVirtualUnwind`, the registers that pointed into the stack moved
  into the copy at each frame. A frame whose return address lies past the copy reads zeros and ends the chain.
- Counts go into hash tables of `Rip` and of chains; the file is text (`rip <hex> <count>`, `stack <count> <rip> ...`,
  `module <base> <size> <path>`), written at the end of the run; the report tool symbolises the executable with
  `llvm-symbolizer` and sums other modules by name.
- `*_PROFILE_SLOW=<ms>`: the last half second of every thread's chains is kept in a ring; after a present at least
  `<ms>` after the previous one, that interval (plus 20 ms before) is written to a file of its own, at most 64.
  A thread that ran no cycle since its previous sample (`QueryThreadCycleTime`) is not stopped and repeats its
  previous chain. A stop that took over 2 ms is recorded as a stall with where the thread stopped.
- mkw added thread roles (main, render, replay, the replay's chunk threads, other guest threads) from thread names,
  `MKW_PROFILE_CPU=1` (the idle rule outside slow frames: the counts become CPU time, not wall time) and
  `MKW_PROFILE_FRAMES=<lo>-<hi>`.

## What was taken, and how

| Our file | From | How |
|---|---|---|
| `runtime/platform/win32/plat_win32_sample.c` | totk `prof_win.c`, mkw `prof_win.c` | written after them: stop, context, copy, resume, then unwind the copy with the registers moved into it; the zero slack; the idle rule (fewer than 200,000 cycles since the previous stop) for every sample, not only in slow mode. Only the system's part is in this file |
| `runtime/core/base/prof.c` | the slow-frame idea | new: one binary file for every mode; each chain interned once in a trie and written as a node; a waiting thread's repeated samples written as one run (first and last time, count); frame windows by present; slow frames decided by the sampler from the presents, with the 50 ms before each |
| `runtime/platform/linux/plat_linux_sample.c` | none | new: a real-time signal per thread (`tgkill`), `backtrace` in the handler, the per-thread CPU clock for the idle rule |
| `tools/perf/prof_report.py` | the per-thread summary of a slow frame (mkw's `prof_win.py`) | new: reads the binary file; names exe symbols with `llvm-nm`, system libraries by their exports (no symbol server), lifted functions by guest module and offset and the module's exported name |

## What changed, and why

- **The thread list.** Both read the system-wide thread snapshot (`CreateToolhelp32Snapshot`) to find the process's
  threads. On the development PC (a desktop with many processes) it took 30-45 ms (the profiler's self-test, 2026-12-08:
  48 rounds in 0.5 s instead of 475, the sampler at 90 % of a core). `NtGetNextThread` walks this process's threads
  only; the snapshot stays as the way when ntdll lacks it.
- **Names at the end, not during the run.** Listing threads with their names goes through the same snapshot; the
  names are written once when the profiler stops (the runtime keeps the names of ended threads).
- **Copy size.** 128 KiB instead of 64: a lifted guest call is a C call, so a deep guest chain is a deep host stack.
- **One file, raw addresses.** A text file of top counts loses which thread did what when, which a hitch needs. The
  binary file keeps every kept sample with its thread, time, frame and the thread's CPU clock, and is named
  afterwards: nothing in the run looks a symbol up.
- **Not taken:** thread roles by name (the report prints every thread by its own name and the kernel's label), the
  stall record (not needed for the hitches measured so far; listed under the page's known problems), the `.f<frame>`
  files (the windows live in the one file).
