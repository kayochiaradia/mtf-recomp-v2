# runtime/app

(Phase 3, 5a) The composition root: the one folder that includes every layer of the runtime.

| File | What it does |
|---|---|
| `cpucheck.c`, `cpucheck.h` | The process's `main`, compiled for baseline x86-64: refuses to run (exit 4) on a processor below x86-64-v3, the one level built, saying that no build runs there and naming what it lacks (`docs/dev/reference/build.md#the-cpu-level`). |
| `main.c` | `mtf_main`: options, the run's log, the watchdog's start, the fatal-error and crash hooks, the end-of-run report, the window's close (the thread `close-wait`: the game asked to close first, `docs/dev/reference/window.md#closing`), then the self-tests (`--selftest`), the RomFS bench (`--bench-romfs`) or the game's boot; before the boot, the graphics back end (`--gpu`, `--capture`), the controller (`--pad-script`) and the NVN front end; at the boot the sampling profiler (`--prof`, `profiler.md`), stopped first in the end-of-run report. |
| `frames.c`, `frames.h` | The run's frame log `<log>-frames.tsv` (display time, host time, CPU time, memory and kernel wait counters per present), end-of-run wait report, and the bounds `--frames` / `--seconds` (`frame-pipeline.md#measuring-a-run`). Each present is told to the profiler (`prof_frame`). |
| `prepare.c`, `prepare.h` | The wait for the graphics made ahead of the game and its progress bar (`docs/dev/reference/vk-pipelines.md#the-progress-bar`). |
| `watchdog.c`, `watchdog.h` | (plano-10) The thread `watchdog`: the run limit when one is given (`--timeout`, none by default) and the hang rule (`--hang`: no frame presented for that long once the game draws, the settings menu's time and the computer's sleep not counted; `watchdog_hang_step`, pure); either writes the guest threads' states and ends the run with exit code 3 (`docs/dev/reference/build.md#the-watchdog`). |
| `desktop.c`, `desktop.h` | (plano-10) The window as a player's window: the pointer hidden over the picture when a controller is used or the mouse rests, the display kept awake while the window is in front (the `cursor-hide` and `keep-awake` rows, their rules as pure functions, the thread `desktop`), the window's focus in the log (`docs/dev/reference/window.md`). |
| `speaker.c`, `speaker.h` | The controller's speaker joined to the game's sounds: `input/pad_speaker.c` asks, `audio/` tells which sound started and holds the samples, `sdk/fs` reads them. |
| `bench.c`, `bench.h` | `--bench-romfs`: reads of the archive `42` on the prepared copy, timed, and three SHA-256 values to compare with `tools/prepare/zstd_index.py verify --hash` (`archive-42.md#measurements`). |
