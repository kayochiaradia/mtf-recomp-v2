# What phase 4 read: Atmosphère's ro and fs results, switchbrew, libnx, mkw-recomp's graphics path

Read 2026-12-06/07 for phase 4 (the NRO as a module, `ldr:ro`, `nn::fs` with saves, account, applet storages,
settings). Facts about the sources and what was done with them; the rules that resulted are in `../dev/reference/`
(`nro-module.md`, `fs.md`, `saves.md`, `archive-42.md`, `services.md`) and the choices in `../decisions/` (0005, 0006).

## Sources

| Project | Where | Read | Licence | Use |
|---|---|---|---|---|
| Atmosphère `ro` (`ro_service_impl.cpp`, `ro_nro_utils.cpp`, `ro_results.hpp`) | https://github.com/Atmosphere-NX/Atmosphere | 2026-12-06/07 | GPL-2.0 | behaviour only: the command ids and argument order of `ldr:ro`, the order of `ValidateNro`'s checks and the result of each, `MapNro`'s placement (the NRO, then its `.bss` right after) and `SetNroPerms` (text RX, rodata R, data and `.bss` RW); the result values of module 22. No code |
| Atmosphère `fs_results.hpp` | same | 2026-12-07 | GPL-2.0 | result values of module 2 (`fs.md#results`). No code |
| Atmosphère mesosphere (`KMemoryState`) | same | 2026-12-07 | GPL-2.0 | the fact that code memory comes from memory with `FlagCanCodeAlias` (Normal) only. No code |
| switchbrew | https://switchbrew.org | 2026-12-06/07 | wiki | "NRO" (the start block and header, segments at `+0x20`, `.bss` size at `+0x38`, module id at `+0x40`), "RO services", "Filesystem services" (command ids, arguments, `DirectoryEntry`), "Account services" (command ids, `ProfileBase`, `UserData`), "Applet Manager services" (`IStorage`, `IStorageAccessor`, `ISelfController` 2000 GetGraphicsSupervisor), "NS services" (`aoc:u`), "Settings services" (the LanguageCode list), "Error codes" (modules 124 and 128). No code |
| libnx `acc.c`, `fs.c` | https://github.com/switchbrew/libnx | 2026-12-07 | ISC | layouts only: the PreselectedUser launch parameter (magic `0xC79497CA`, the byte 1, the Uid at 8, 0x88 bytes); the field order of `fsp-srv`'s argument structs (`SaveDataAttribute`). No code |
| nxnative | local notes | 2026-12-06 | (facts only, by the project's rule) | the NRR version-1 layout (already in phase 3) |
| mkw-recomp `runtime/sdk/ov/ov_gfx.c`, `README.md` | local copy, read-only | 2026-12-07 | MIT, Copyright (c) 2026 Adrià | facts only, for the report of where graphics starts: mkw-recomp replaces `nv::InitializeGraphics` and `nvnBootstrapLoader` by name (host overrides) rather than answering the graphics services; nothing copied |

## Licence

Atmosphère is GPL-2.0. This project is MIT and copies no Atmosphère code: its files were read as a description of the
console's behaviour (which checks a service makes, in which order, and which result each returns) and of numeric
values (result codes), which are facts of the console's interface. Each of our files that follows such a reading says
so in its header, names the Atmosphère file and points here (`ldr_ro.c`, `ro_checks.c/.h`, `fs_results.h`,
`save_store.c`, `runtime/core/loader/nro.c`, `runtime/core/memory/mem.c`).

libnx is ISC; only layouts were read. switchbrew is a wiki of documented facts. mkw-recomp is MIT; for phase 4 it was
read for facts only (its code is not ported here).

## What was taken, and how

| Our file | From | How |
|---|---|---|
| `runtime/sdk/services/ro_checks.c/.h` | Atmosphère `ro_service_impl.cpp`, `ro_results.hpp` | written from the description: the same checks in the same order, the same results; our code |
| `runtime/core/loader/nro.c` | switchbrew "NRO"; Atmosphère `MapNro`, `SetNroPerms` | written from the format and the placement |
| `runtime/sdk/fs/fs_results.h` | Atmosphère `fs_results.hpp` | the values |
| `runtime/sdk/services/applet.c` (PopLaunchParameter) | libnx `acc.c` | the 0x88-byte layout |
| `runtime/sdk/services/fsp_srv.c`, `fsp_fs.c` | switchbrew, libnx `fs.c` | command ids, arguments and struct layouts |
| `runtime/sdk/services/account.c`, `account_store.c`, `aoc.c`, `applet_storage.c`, `system_settings.c` | switchbrew | command ids, layouts, result values |

## Facts recorded

- Phase 3's `ldr:ro` used results 52, 53, 81, 82 and 97 of module 22, which are not ro's; ro's are 3, 4, 6, 7, 9, 11,
  1025, 1026, 1029 and 1030 (`ro_checks.h`; `symptoms.md`).
- The order of `ValidateNro` (`ro_validate_nro`): the `NRO0` magic; segment sizes and the `.bss` size page-aligned; the
  header's size equal to the request's; the header's `.bss` size equal to the request's (InvalidBssSize); the segments
  contiguous from 0 and ending at the NRO's size (all others InvalidNro). Then `MapManualLoadModuleMemory` checks the
  hash in a registered NRR (NotAuthorized) and that the module id is not loaded (AlreadyLoaded).
- The SDK of 1.1.1 calls `MapManualLoadModuleMemory` with the NRO and its `.bss` as separate buffers, both page-aligned.
