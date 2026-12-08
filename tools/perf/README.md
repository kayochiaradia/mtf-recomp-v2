# tools/perf

Tools for the CPU side of a run's performance.

| File | What it does |
|---|---|
| `prof_report.py` | Reads `<log>-prof.bin` (`mtf-recomp --prof 1`) and names its addresses after the run: host functions from the executable's symbols (llvm-nm), system libraries by their exports, lifted functions as their guest module and offset (`sdk+0x149c70`) with the module's exported name when the game's copy is in `build/game`. Prints the busy samples per thread and per module, each busy thread's top functions (self and inclusive), and per slow frame (`--slow MS`, or the windows a `--prof-slow` run kept) what every thread was doing, with its hottest chain; `--waiting` adds where each waiting thread waits; `--frames LO-HI`, `--thread`, `--folded FILE` (for flame graphs), `--json` (`docs/dev/reference/profiler.md#reading-a-profile`) |

A profile holds addresses only; naming them needs the executable that ran (`--exe` when it has been rebuilt since)
and, for guest names, the game's copy: both stay under `build/`.
