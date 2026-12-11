# The sampling profiler: what every thread is doing, frame by frame

## What it is

A thread of the runtime that, with `--prof 1`, looks at every other thread of the process about once a millisecond
and writes down its call chain, with the time, the thread's CPU clock and the frame the game was making, to
`<log>-prof.bin` beside the run's log. `tools/perf/prof_report.py` names the addresses after the run: which thread
spent its time in which function (host functions, system libraries, lifted guest functions by module and offset),
and for each slow frame what every thread was doing in it.

It answers the question the frame tables cannot: a frame took 300 ms, the GPU and the back end were idle, the
process used 700 ms of CPU: whose, and where. Off (the default) it costs nothing: no thread is started, and the
presenting thread tests one flag per present.

## How it works

### How a thread is sampled

`platform.h` (`plat_sampler_open`, `plat_sampler_round`, `plat_sampler_close`): one round visits each thread of the
process but the caller and gives one `PlatSample` each: the thread's id, its CPU time, its chain (up to 64 return
addresses, innermost first) and two flags.

- **Windows** (`platform/win32/plat_win32_sample.c`). The thread is stopped (`SuspendThread`; `GetThreadContext`
  returns once it has stopped in user mode), its registers read, the committed stack above its `Rsp` copied (up to
  128 KiB: a lifted guest call is a C call, so a deep guest chain is a deep host stack), and it runs again. Only then
  is the copy unwound, with the image's unwind tables (`RtlLookupFunctionEntry`, `RtlVirtualUnwind`), the registers
  that pointed into the stack moved into the copy at each frame; a frame whose frame register points outside the copy,
  or whose return address lies past it, ends the chain (flag *cut*). Between the stop and the restart nothing
  allocates, logs or looks up a function table: the stopped thread may hold the heap's, the loader's or the
  unwinder's lock. The thread list is walked with `NtGetNextThread` (this process's threads only) every 50 ms; the
  system-wide snapshot took 30-45 ms on the development PC and is kept only as the way when ntdll lacks the call.
- **Linux** (`platform/linux/plat_linux_sample.c`). A real-time signal (`SIGRTMIN + 7`) is sent to one thread at a
  time (`tgkill`); its handler takes the chain with `backtrace()` into the sampler's one buffer, from the interrupted
  `rip` on (the handler's own frames are dropped), and says it is done; the sampler waits up to 50 ms, and a thread
  that never answers (it blocks the signal) is left out from then on. Checked in WSL Ubuntu 24.04 (clang 18) with a
  standalone copy of the `prof-sample` test: 200 of 200 samples of the busy thread named its function and both
  callers, 199 of 200 of the waiting thread were not signalled. The game itself does not run on Linux yet.
- **A waiting thread is not stopped.** When its CPU clock moved less than about 50 us since its previous sample
  (Windows: 200,000 cycles of `QueryThreadCycleTime`, which counts the kernel's own work of a stop too; Linux: 40 us
  of its per-thread CPU clock), the previous chain is given again with the flag *waiting*. Most of the game's 120
  threads wait most of the time; stopping them would cost them a kernel round trip each and tell nothing new, and on
  Linux a signal would end their wait with `EINTR` where `SA_RESTART` does not restart it.

### Rounds, chains and the file

`core/base/prof.c`. The sampler thread runs a round every `--prof-interval` microseconds (1,000 by default; a late
round is not caught up). Each chain is interned in a trie (a node is its caller's node and one address): a node is
written once, a sample names its innermost node. A busy sample is one record; the samples of a waiting thread with the
same chain are written as one run (its first and last time and its count, at most 100 ms long), so a run of
135 s at 1 ms keeps about 25,000 busy samples a second in a file of a few tens of MiB instead of 120,000 records a
second.

### Frame windows

`frames.c` tells the profiler each present (`prof_frame`, a lock-free queue the sampler empties every round). The
sampler writes the presents to the file and uses them two ways:

- `--prof-frames LO-HI`: rounds run only while the game is making frames LO to HI-1 (the numbers of
  `<log>-frames.tsv`), so a steady scene can be profiled without its boot and loads;
- `--prof-slow MS`: every sample waits up to 12 s in a ring (512 Ki entries); a present at least MS after the
  previous one marks a window from 50 ms before the previous present to this one, and only samples that overlap a
  window are written. A frame longer than 12 s loses its beginning.

### The file

`<log>-prof.bin`: the 8 bytes `MTFPROF1`, then records of a kind byte, a 32-bit payload length and the payload,
little endian. `tools/perf/prof_report.py`'s docstring lists the kinds: info, module (base, size, path), thread (id,
the system's name, the runtime's label: for a guest thread the game's name and priority; the OS reuses an ended
thread's id, so a live thread's name is taken before an ended one's with the same id), node, sample, waiting run,
frame (present), kept window, end (rounds, samples, the sampler's own CPU time and round times). A run that dies
leaves a file cut at its last whole record, which the reader accepts and says so. The file holds addresses and the
modules' load addresses only; nothing of the game.

### Reading a profile

```
uv run python tools/perf/prof_report.py build/logs/<run>-prof.bin [--slow MS] [--frames LO-HI] [--thread TEXT]
    [--focus TEXT] [--waiting] [--folded FILE] [--exe FILE]
```

- **Names.** The executable's own symbols with `llvm-nm` (beside the clang `tools/cpu/toolchain.py` finds; set
  `MTF_CLANG`), system libraries by their exports (no symbol server: an address between two exports is named after
  the export below it, which is right for the system calls and the lock functions and only a hint elsewhere), and a
  lifted function, `f_<guest address>` in the executable, as its guest module and offset (`sdk+0x149c00`, from
  `build/generated/<version>/layout.json`) with the module's exported name when the game's copy is in `build/game`
  (`nn::audio::ApplyReverbEffect(...)`, demangled with `llvm-cxxfilt`). A profile must be read with the executable
  that ran: `--exe` when it was rebuilt since.
- **Tables.** Busy samples by thread (beside each thread's waiting samples) and by the module of the innermost frame;
  per busy thread its functions by self samples, with their inclusive share; `--focus` the chains through one
  function (who calls it, what runs inside it); `--folded` folded stacks for a flame graph.
- **Slow frames.** For each frame of `--slow MS` or more (default: the windows a `--prof-slow` run kept, else
  100 ms), each thread with busy samples in it: their count, the CPU its clock moved, its top functions, its hottest
  chain and the functions under at least half of its samples; with `--waiting`, where each waiting thread waits.

A busy sample is a thread that used CPU since its previous sample; where it is at that moment may be a wait it just
entered (`ZwWaitForAlertByThreadId` under `RtlAcquireSRWLockExclusive` is a thread queued for a lock). The chain says
which.

### Measured: what it costs

Tournament route (`docs/dev/game/routes/tournament-serve-vk.txt`, 135 s, `--audio null`, windowed), 1 ms interval,
2026-12-08 on the development PC (16 logical processors):

| | without | `--prof 1 --prof-slow 150` | `--prof 1 --prof-frames 4000-7400` |
|---|---|---|---|
| frames presented | 7,494-7,665 (three runs) | 7,322 | 7,257 |
| between presents, mean | 17.46-17.86 ms | 18.19 ms | 18.40 ms |
| process CPU | 164-168 s | 205 s | 205 s |
| the sampler thread | | 23.9 s of CPU (17.7 % of one core); 123,272 rounds of 123 threads, mean 308 us, longest 31 ms | 9.4 s of CPU (6.9 % of one core over the run; it sampled about a minute of it); 54,840 rounds of 70 threads, mean 418 us, longest 163 ms |
| the match's intro cuts | 285-316 ms | 374-414 ms | 441-545 ms |
| the file | | 3.9 MiB (slow frames only) | 18.1 MiB |

The first column is the build without the profiler's code, the second the profiler's first version (the sampler
asked each thread's stack region and whether it had ended on every round), the third the one described here. Self-test
`prof-file` (a thread spinning in a loop, sampled every 1 ms): its loop rate changed by -4 to +3 % (noise), the round
over 8 threads took 29-36 us.

So a profile changes what it measures: a frame where many threads are busy is stretched by a quarter to a half at
1 ms, because each busy thread is stopped a thousand times a second and the sampler takes about a sixth of a core
while it samples. Shares between functions are what to read, not absolute frame times; frame times are measured without
`--prof`, and a busy scene is better sampled at `--prof-interval 2000` or more.

## What the console does

The console's SDK has its own profiler (a separate tool on a development unit); a retail console runs none, and
nothing the game sees depends on one. There is nothing to match.

## What we do the same and where we differ

The profiler changes nothing the game sees: it reads threads from outside and writes its own file. It does change
timing (above). The guest's own view of time is unaffected except by the stretch itself.

## Options

| Option | Meaning |
|---|---|
| `--prof 1` (`MTF_PROF`) | run the profiler; `<log>-prof.bin` |
| `--prof-interval US` (`MTF_PROF_INTERVAL`) | microseconds between rounds (100-100,000; 1,000) |
| `--prof-frames LO-HI` (`MTF_PROF_FRAMES`) | sample only while frames LO to HI-1 are being made; empty: the whole run |
| `--prof-slow MS` (`MTF_PROF_SLOW`) | keep only the samples of frames at least MS after the previous present, and the 50 ms before each; 0: every sample |

## How to test it

- Self-test `prof-sample`: the platform's rounds on two threads of the test: the busy one's chain names its function
  and both callers in at least 80 % of 200 rounds, the waiting one is left alone in at least 90 %.
- Self-test `prof-file`: the profiler end to end with a configuration of the test: the file read back (threads by
  name, 20 frames, the executable among the modules, the busy thread's samples in its function, the waiting thread's
  runs), a slow-frame run keeping only the one slow frame, and what sampling every 1 ms costs the busy thread.
- `tests/test_prof_report.py`: the reader on a profile written record by record.
- A run with `--prof 1`: the log's `prof:` lines at the start and the end (rounds, samples, the sampler's CPU).

## Known problems

- A thread stopped in a long kernel call (a stop that takes milliseconds) makes that round long (the longest 31 and
  163 ms in the runs above); totk-pc-recomp records such stops as stalls, this one does not yet.
- A system library's function between two exports is named after the export below it (`RtlQueryFeatureConfiguration`
  in the lock paths is such a name).
- The waiting rule repeats a chain: a thread that ran less than the threshold in each of many rounds is stopped once
  the sum reaches it, so a thread that wakes briefly every millisecond shows as busy in its wait function.
- Linux: the signal handler is checked in a standalone test only; the game does not run on Linux yet.

## Code files

| File | What it holds |
|---|---|
| `runtime/core/base/prof.c`, `.h` | the sampler thread, rounds, the chain trie, waiting runs, frame windows and slow frames, the file |
| `runtime/platform/win32/plat_win32_sample.c`, `runtime/platform/linux/plat_linux_sample.c` | stopping or signalling a thread, its chain, the idle rule, the loaded modules |
| `runtime/app/frames.c`, `runtime/app/main.c` | the presents told to the profiler; its start at the boot and its stop first in the end-of-run report |
| `runtime/tests/test_prof.c` | the self-tests |
| `tools/perf/prof_report.py`, `tests/test_prof_report.py` | the reader and its test |
