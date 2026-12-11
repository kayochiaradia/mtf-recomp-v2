# The NRO capture

## What it is

The game's code is an NRO that `main`'s boot stub builds at run time (decision 0002). Setup runs `main` and `sdk`
lifted until the stub hands that NRO to `nn::ro`; the `ldr:ro` service writes it to `build/game/<version>/nro/`,
checks its SHA-256 against the NRR the game registered and against the NRR in the player's RomFS, and ends the
process. Then the NRO can be lifted like any module (`layout.md`, the NRO slot), and a game build maps it at run
time (`nro-module.md`). It also needs the RomFS the boot reads, prepared from the player's copy by
`tools/prepare/romfs.py` (`fs.md#the-romfs-image`).

## How it works

### The RomFS the boot reads

The stub reads `.nrr/nrr.nrr` from the RomFS image that `tools/prepare/romfs.py` puts together from the player's copy;
the image, its map and its readers are in `fs.md#the-romfs-image`.

### NRR version 1

An NRR lists the SHA-256 of every NRO a program may load. Version 0 (the Switch's) has the program id at `+0x330`
and the hash table's offset and count at `+0x340` / `+0x344`; version 1 (the byte at `+5`, the Switch 2's) has a header
0x180 bytes longer, so the same fields sit at `+0x4b0`, `+0x4c0`, `+0x4c4` (nxnative's notes, `services.md`, "NRR
version 1"; facts only). 1.1.1's NRR is version 1 with one hash. `ldr:ro` reads both versions.

### The capture

The boot stub's sequence, as the log shows it (all through the SDK's lifted `nn::ro`):

1. `ldr:ro` command 4 `RegisterProcessHandle` (a copy handle to the process);
2. `fsp-srv` 200, then `IStorage` reads: the stub reads `.nrr/nrr.nrr` from the RomFS into memory;
3. `ldr:ro` 2 `RegisterModuleInfo(nrr address, size)`: page-aligned, readable; the service parses it and keeps its
   hashes (`NRR version 1 at 0x104282a000, 0x1000 bytes, program 0400d4201c6ea000, 1 NRO hash`);
4. the stub's threads unpack the NRO into alias memory;
5. `ldr:ro` 0 `MapManualLoadModuleMemory(nro address, nro size, bss address, bss size)`: here the service checks the
   `NRO0` magic and the header's size, hashes the image, looks for the hash in the registered NRR and in
   `.nrr/nrr.nrr` read again from the RomFS, writes `<sha256>.nro` and `capture.json`, and ends the process: exit 0
   when the hash is in both NRRs, 84 otherwise (82: not an NRO; 83: cannot write).

Measured on an Intel Core i9-11900K, 64 GB, GeForce RTX 5080 (driver 32.0.16.2147, unused: no GPU work yet), Windows 11
Pro 26200, `avx2` build, 2026-12-06, tree not committed: the NRO is 24,764,416 bytes (`0x179e000`, plus `.bss` of
`0x2d60000`), its SHA-256 is in the NRR the game registered and in the RomFS's NRR (both yes); the process ends about
0.19 s after it starts. The `noavx2` build the project had then (removed by decision 0016) captured the same bytes.

```
ldr:ro: MapManualLoadModuleMemory: NRO at 0x143e862000, 0x179e000 bytes (header size 0x179e000), .bss 0x2d60000 bytes at 0x143bb02000
ldr:ro: NRO captured: 24764416 bytes, SHA-256 <64 hex digits>; in the NRR the game registered: yes; in the RomFS's .nrr/nrr.nrr: yes; written to .../build/game/1.1.1/nro/<sha256>.nro
kernel: process exit 0: the NRO was captured (setup's restricted boot ends here)
```

`tools/cpu/lift_coverage.py --module build/game/1.1.1/nro/<sha256>.nro` on the capture, in phase 3: 60,966 functions,
4,955,136 text words, 4,955,135 lifted, 1 unhandled (`+0x48`, a word of the NRO header inside `.text`, not reached).
Since phase 4 the header is not lifted: 0 unhandled (`nro-module.md#the-lifted-module-and-its-hash`).

## What the console does

The boot stub runs the same code; `ro` (a system process) checks the NRO's hash against the registered NRR (and the
NRR's signature), maps the NRO at a random address with the right permissions and returns; the game's code then runs.

## What we do the same and where we differ

- Same: the stub's own code produces the bytes; the hash check against the registered NRR; the request's checks
  (alignment, sizes, a registered process).
- Different: the process ends at the capture (setup's restricted boot); the NRR's signature is not checked (the
  hash is also checked against the NRR read from the player's copy, which is what proves the capture is the module the
  console loads); a game build maps the already lifted module at its slot (`nro-module.md#mapping`).

## Options

`game-dir` (where `romfs/` is read and `nro/` written), `timeout` (`build.md#options`).
`tools/prepare/romfs.py [--game-dir DIR] [--force]`.

## How to test it

- `uv run python -m unittest discover -s tests -p test_romfs_prepare.py`: an independent reader follows the image's
  hash chains; lookup, alignment and order in a folder; a synthetic `.nup` with a zstd side file, a block-indexed entry
  and a raw entry.
- The self-test `fs-romfs-map` (`runtime/tests/test_fs.c`): a map with an `unread` line and an empty source; reads
  across pieces, gap zeros, `romfs_file`.
- The self-test `sha256`: FIPS 180-4's vectors.
- With the game: `build/bin/avx2/mtf-recomp.exe --timeout 20` exits 0 and `capture.json` says both checks are true.

## Known problems

- The archive `42` was unreadable in phase 3 (`unread`); phase 4's block index serves it (`archive-42.md`).
- The NRR's signature is not checked.

## Code files

`runtime/sdk/services/ldr_ro.c`, `runtime/sdk/services/fsp_srv.c`, `runtime/sdk/fs/romfs.c`, `romfs.h`,
`runtime/core/base/sha256.c`; `tools/prepare/romfs.py`; `tests/test_romfs_prepare.py`; `runtime/tests/test_fs.c`.
