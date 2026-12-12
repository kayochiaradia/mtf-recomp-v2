# runtime/core

(Phase 3, 4) The console's process as the guest sees it: kernel, memory, loader and boot, and the runtime's own base
services. Includes only `cpu/` and `platform/` below it. References: `docs/dev/reference/kernel.md`, `memory.md`,
`threads.md`, `loader.md`.

| Folder | Files |
|---|---|
| `base/` | `folders.c/.h` (a checkout, an installation or the RecompLauncher's data folder: where a run reads and writes, decided once at the start; `docs/dev/reference/install-folders.md`), `log.c/.h` (the run's log), `frame_link.c/.h` (the input-to-flip event log, IDs and lock-free producer rings), `latency.c/.h` (the driver-latency interface: provider, session, live mode), `latency_own.c` (the own-pacing provider, `docs/dev/reference/latency.md`), `cfg.c/.h` (the run's settings: what every module reads), `cfg_table.toml` (the one table of options and player settings; `cfg_table.c` is generated from it, `cfg_table.h` its types), `cfg_store.c/.h` (each option's layers, the settings file read and written, the modules' hooks), `cfg_file.c/.h` (the TOML subset of `settings.toml`), `cfg_menu.c/.h` (the menu's interface), `cfg_hooks.h` (appliers, checks, capabilities and lists a module gives; `docs/dev/reference/settings.md`), `result.h` (Horizon's kernel results, the result modules of the services), `sha256.c/.h` (FIPS 180-4), `mem_account.c/.h` (the memory account: rows, address ranges, probes, the report beside the system's figures), `cpu_account.c/.h` (CPU time per thread and idle wake-ups per wait; `docs/dev/reference/memory-budget.md`), `prof.c/.h` (the sampling profiler: its thread, frame windows and slow frames, `<log>-prof.bin`; `docs/dev/reference/profiler.md`), `perf_frames.c/.h` (the performance monitor's ring of the last frames: one writer, reads without a lock; `docs/dev/reference/perf-monitor.md`) |
| [`kernel/`](kernel/README.md) | Guest threads and virtual cores, SVCs, wait queues and their counters, kernel objects, IPC, system ticks and crash reports |
| `memory/` | `mem.c/.h`: the guest's regions, lazy commit, the memory SVCs, QueryMemory, GetInfo's memory ids, kernel pages |
| `loader/` | `nso.c` (NSO reading, LZ4, segment hashes), `nro.c` (the game's NRO moved into its slot and sealed), `link.c` (relocations, import binding, symbol lookup), `npdm.c/.h` (the process from `main.npdm`), `module.h` |
| `boot/` | `boot.c/.h` (the process, the modules, the NRO slot, the main thread into `nn::init::Start`, or into another entry: `boot_run`, the NVN probe's), `rtld.c/.h` (rtld's part: RoModules, the load lists, LookupGlobalAuto, lazy binding), `game.h` (what the generated code gives the boot), `game_glue.c` (built with the game's generated C), `game_none.c` (the no-game build) |

Locking: the kernel lock is taken after no other runtime lock; under it only the log's leaf lock and the memory
books' lock are taken (`kernel/kern_int.h`).
