# Developing: build fast, test without the game, run, measure, debug

The everyday loop. `setup.md` gets a machine to the first boot; `AGENTS.md` has the rules a change must keep.

## The loop

1. Change the code.
2. `uv run python tools/build/build.py --no-game` (about 1.7 s cold, under a second warm) and
   `build/bin/avx2/mtf-recomp-selftest.exe --selftest`: the runtime's self-tests, no game needed.
   `--selftest=NAME` runs one (`reference/kernel.md#self-tests` lists them).
3. `uv run python tools/build/build.py` (one changed runtime file: about 0.6 s) and
   `build/bin/avx2/mtf-recomp.exe --timeout 20`: the game boots and runs without a window until the limit ends it (exit 3,
   `reference/build.md#running`; the boot itself: `game/boot.md`).
4. `uv run python tools/gate.py` before calling the change done; then the documentation of the change, in the same
   delivery (AGENTS.md, "Documentation").

Automated runs are bounded by what starts them: `--timeout N` (no limit by default, so a player's session is not
cut), `--seconds N` or `--frames N`; a game that stops drawing ends anyway after `--hang` seconds (120)
(`reference/build.md#the-watchdog`). Every run writes its log to `build/logs/`. Nothing is left running.

## Where a change goes

| To change | Edit | Test |
|---|---|---|
| an SVC | a row of `runtime/core/kernel/svc.c` and its handler in `kern_*.c` / `memory/mem.c` | a self-test in `runtime/tests/test_*.c` |
| a service or a command | `runtime/sdk/services/<service>.c` (one row per command), the registry `services.c` | `runtime/tests/test_ipc.c`, `test_services.c`, `test_saves.c`; the boot's `ipc report`; an `ipc` row in `docs/coverage.tsv` |
| the OS layer | `runtime/platform/platform.h` and both `win32/` and `linux/` | the self-tests on both hosts |
| a lifted instruction | `recomp/lifter.py` (`reference/lifter.md`) | `tests/test_lift_diff.py`, `tools/cpu/lift_coverage.py` |
| an option | an `[[option]]` of `runtime/core/base/cfg_table.toml` (with a `[[row]]` and its texts in `assets/strings/` for a player setting), then `uv run python tools/settings/gen.py`; `reference/build.md#options` | the log's `cfg:` lines; `gen.py --check`; a player setting's row in `docs/tested/settings.md` |

Then: the rows of `docs/coverage.tsv` that the change moves (state, where, test), a `// doc:` anchor where the code
keeps a rule of a page, and a row in `symptoms.md` if it fixes a bug.

## Measure

- `--fnprof 1`: every guest function entered, in first-entry order with counts, in `<log>-calls.tsv`; the boot report
  names the file.
- The end-of-run report: every SVC and IPC command reached, with counts (`reference/kernel.md#boot-report`).
- `--trace-svc 1`, `--trace-ipc 1`: every call with its arguments and result.
- Build times: `build.py` prints the compiled and cached object counts and the link time.

A measurement in the docs names the machine, the GPU and driver, the scene (here: the boot to the first graphics
call), the date and the commit (AGENTS.md).

## Debug

- A crash (exit 76-78) writes a report: the thread, the registers with module-relative names, the frame chain, every
  thread's state (`reference/kernel.md#crash-reports`). `sdk+0x180d18` is an offset in the module the layout puts at
  `0x7000e00000` (`build/generated/1.1.1/layout.json`).
- An unimplemented SVC, service, command or GetInfo id stops the run naming it (exit 72-74, 79): implement it the way
  the console does it, with a test.
- A hang ends at the watchdog (exit 3) with every guest thread's state: the SVC it waits in, its core. After the first
  frame that is `--hang` seconds without a frame; before it (the boot), only `--timeout` ends a stuck run: pass one.
- `symptoms.md`: what was seen before, the first check, the cause and the fix.
- `MTF_TEST_CPU_LEVEL=2` shows what a v2 CPU sees with the `avx2` build.

## Without the game

The gate's runtime stage builds `--no-game` (the runtime and `runtime/tests/` with `game_none.c`) and runs
`--selftest`: memory, handles and events, mutex, condition variable and arbiter, threads and TLS, the tick, a
synthetic guest program (`tools/build/synth_guest.py`), IPC, the time and pctl services, the RomFS map, the blob
readers and a hand-made block index, the save store and `fsp-srv` 51, acc:u0, aoc:u, applet storages, the launch
parameters and the language, ldr:ro's checks and the code mapping. The Python tests (`tests/`) cover the tools, the
build's rules, the RomFS preparation and the zstd block index with synthetic packages.
