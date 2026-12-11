# The game's NRO as a module

## What it is

The game's own code is an NRO that `main`'s boot stub unpacks at run time and hands to `nn::ro` (decision 0002,
`nro-capture.md`). This page is what happens after the capture: the NRO is lifted like the ExeFS modules, built into
the executable at the slot the layout reserved for it (`layout.md#the-nro-slot`), and at run time `ldr:ro` moves the
bytes the stub built into that slot, so the SDK's `nn::ro::LoadModule` relocates it, links it and runs its
initializers with the lifted code in place.

## How it works

### Setup order

A game build needs the NRO before it can lift it, and only a boot produces it, so `tools/build/build.py` runs four
steps (`tools/build/nro_setup.py`), each saying on stdout what it did:

1. **Build without the NRO**: `main` and `sdk` lifted, the NRO slot empty.
2. **Capture**: that build boots once (bounded by the runtime's watchdog and a subprocess timeout, log in
   `build/logs/`); `ldr:ro` writes `build/game/<version>/nro/<sha256>.nro` and `capture.json`, the process ends with
   exit 0 (`nro-capture.md#the-capture`).
3. **Lift**: `recomp/gen.py --module <nro> --name nro0` into `build/generated/<version>/nro0/` at the slot's base.
4. **Build again** with the NRO's chunks and its function table.

Once captured, later builds skip steps 1 and 2; step 3 runs again when the NRO or the generator is newer than
`nro0/manifest.json`. `--no-capture` stops after the first build. The gate runs the lift on the captured NRO too
(`tools/gate.py`: lift coverage, generation, a compile check of a sample of chunks), when the game is there.

### The lifted module and its hash

`recomp/nro.py` reads the NRO with the code `recomp/nso.py` uses for an NSO after the header (MOD0, dynamic symbols,
relocations, `.eh_frame_hdr`). The NRO's header is the first 0x80 bytes of its `.text` (switchbrew "NRO": the 0x10-byte
start block, then the 0x70-byte header): data, not code, so function discovery and the lift skip it (`NRO_HEADER`). The
capture-time coverage had 1 unhandled word, `+0x48`, a header field inside `.text`; after excluding the header there
is none.

`nro0/manifest.json` records `kind: nro` and the SHA-256 of the file it was lifted from. The build writes it into the
glue header (`NRO_LIFTED(X)`, `tools/build/link_game.py`'s `write_glue_header`), and `boot_nro_slot(sha)` (`runtime/core/boot/boot.c`)
returns the slot whose lifted NRO has that hash. `ldr:ro` hashes the NRO the game hands it: the same hash maps the
lifted code; a build without an NRO captures (setup's step 2); any other hash is a fatal error naming both hashes
and saying to build again.

Measured on 1.1.1 (Intel Core i9-11900K, Windows 11 Pro 26200, 2026-12-07, tree not committed):

| What | Result |
|---|---|
| NRO | 24,764,416 bytes, SHA-256 `1ec347bc...0ce975`, build id `250a510a...76c4` |
| `tools/cpu/lift_coverage.py` on nro0 | 60,959 functions; 4,955,104 `.text` words, 4,709,812 reached from a function start; lifted 4,955,104, **unhandled 0**; 18.1 s |
| undefined words, emitted as traps | 47,053 (46,712 zero words, 341 `udf`); 2,225 reachable, 1,846 of them right after a call that does not return (alignment padding) |
| `recomp/gen.py` nro0 | 60,959 functions, 4,954,112 instructions, 151 chunks, 338 MB of C, 1,369 jump tables, 29 all-label fallbacks, 4,746 `br` via dispatch, 0 unsupported encodings, 0 spin gates; 13.4 s |
| compiled objects (151 chunks and the table) | avx2 171,366,638 bytes (noavx2, the build removed by decision 0016: 173,787,865 bytes) |

Build times with the NRO are in `build.md#measurements`.

### Mapping

`ldr:ro` command 0 `MapManualLoadModuleMemory(nro, nro_size, bss, bss_size)` checks the request as the console's
`ro` does (`services.md#ldrro`, `ro_checks.c`: page alignment, sizes, the `NRO0` magic, the header's sizes against the
request, segments contiguous from 0 and page-aligned, the hash in a registered NRR, the module id not loaded yet),
then `boot_map_nro` (`runtime/core/boot/boot.c`) calls `ldr_map_nro` (`runtime/core/loader/nro.c`):

1. the NRO's pages, then the `.bss` buffer's, move into the slot with `mem_map_code` (`memory.md#code-memory`): the NRO
   at the slot's base, its `.bss` right after it, as Atmosphère's `MapNro` places them;
2. the slot is sealed as a module: text RX, rodata R, data and `.bss` RW (`SetNroPerms`), its pages AliasCode /
   AliasCodeData;
3. the dynamic section is read (symbols, relocations, DT_INIT) into the boot's module list;
4. the slot's function table joins the dispatcher (`rt_dispatch_add`): the lifted code becomes callable only now,
   because its pages appear only now.

`ldr:ro` returns the slot's base as the address. From there the SDK's lifted `nn::ro::LoadModule` does what it does on
the console: it fills the NRO's `RoModule`, relocates the NRO against the startup modules and itself, runs its
DT_INIT, and calls `RoModule::BindVariables` on the earlier modules (twice on the boot). The boot log:

```
ldr:ro: MapManualLoadModuleMemory: NRO at 0x143e862000, 0x179e000 bytes (header size 0x179e000), .bss 0x2d60000 bytes at 0x143bb02000
loader: nro0 mapped at 0x7001e00000 size 0x44fe000 (text 0x12e7000, rodata 0x12e7000+0x3af000, data 0x1696000+0x108000, .bss 0x2d60000), 1205 symbols, init 0x7001e01000
boot: nro0: the game's NRO mapped at 0x7001e00000, 60959 lifted functions
kernel: Break notification 0x80000004 info 0x7001e00000+0x80 from 0x7000f80d04 (sdk+0x180d04)
rtld: _Z6Abort_v bound to 0x7002ffa810 (1 slot)
```

The function profile of a boot to the same stop (`fnprof`) has the NRO's DT_INIT (`nro0+0x1000`) entered once, right
after `nn::ro::LoadModule`, and 418 of the NRO's functions entered before the stop (`boot.md`).

### The host's rtld

On the console, `rtld` loads the startup modules, keeps a `RoModule` for each on the auto-load list, binds their jump
slots lazily and hands `nn::ro` five things through SDK variables. The host does rtld's part
(`runtime/core/boot/rtld.c`):

- `rtld_prepare`: a kernel page holds the auto-load and manual-load list heads, the debug flag and the lookup slot;
  each startup module's `RoModule` (at the offset its MOD0 gives, `+0x18`) is filled from its dynamic section and
  linked at the tail of the auto-load list.
- `rtld_publish`: writes the five variables in whichever module defines them (the sdk): `g_pAutoLoadList`,
  `g_pManualLoadList`, `g_pRoDebugFlag`, `g_pLookupGlobalAutoFunctionPointer` (a host function: the first startup
  module, in load order, that defines the name; 0 when none does) and `g_pLookupGlobalManualFunctionPointer` (the slot
  `nn::ro::Initialize` fills with the SDK's own LookupGlobalManual).
- Lazy binding: an import no startup module defines (1.1.1's `main` imports one, `_Z6Abort_v`, which the NRO defines)
  gets a host entry in its jump slots. At its first call the entry asks the slot's function (the SDK's
  LookupGlobalManual over the loaded NROs), keeping the argument registers `x0`-`x8` and `q0`-`q7` as the console's
  resolver does, writes the address into every slot that imports the name and continues the call. No answer is a
  fatal error naming the name and the caller.

### RoModule

The `RoModule` layout is the one 1.1.1's sdk writes in `nn::ro::LoadModule` for an NRO, read from its lifted code
(facts): `+0x00` previous, `+0x08` next (the list's links; insertion at the tail), `+0x10` DT_JMPREL, `+0x18` DT_RELA or
DT_REL, `+0x28` base, `+0x30` the dynamic section, `+0x38` DT_PLTRELSZ, `+0x40` DT_INIT, `+0x48` DT_FINI, `+0x50`/`+0x58`
and `+0xa0`/`+0xa8` the hash table's parts (DT_GNU_HASH when present, else DT_HASH), `+0x60` DT_STRTAB, `+0x68`
DT_SYMTAB, `+0x70` DT_STRSZ, `+0x78` DT_PLTGOT, `+0x80` DT_RELASZ, `+0x88` DT_RELSZ, `+0x90` DT_RELCOUNT, `+0x98`
DT_RELACOUNT, `+0xb0` DT_SONAME, `+0xb8` the size, `+0xc0` the byte 0x14, `+0xc3` flags (2: DT_PLTREL is RELA, 4: bind
now, 0x10: GNU hash), `+0xc8` the lazy-binding entry every jump slot starts at; 0xd0 bytes. The host fills the startup
modules' objects the same way, so `nn::ro`'s own walks of the list (LookupGlobalManual, BindVariables) read what they
expect.

## What the console does

`ro` (a system process) checks the NRO against the registered NRRs, maps it at a random address in the process with
`MapProcessCodeMemory` and sets its permissions; the SDK's `nn::ro::LoadModule` relocates and links it and runs its
initializers; rtld's lookup functions resolve names across the startup modules and the loaded NROs.

## What we do the same and where we differ

- Same: the request's checks and results; the NRO's bytes are the ones the game built; the SDK's own LoadModule,
  relocation, linking, DT_INIT and BindVariables run, lifted; rtld's lists, variables and lazy binding.
- Different: the NRO goes to a fixed slot, not a random address (its lifted code was generated for that address,
  decision 0002); the pages are copied, not aliased; one NRO at most (1.1.1 loads one; a second is a fatal error naming
  it); the NRR's signature is not checked.

## Options

`tools/build/build.py --no-capture`. The runtime's `fnprof` option (the function profile, `build.md#options`).

## How to test it

- `tests/test_gen.py`: an NRO in its slot, end to end (lift, chunks, a manifest of `kind: nro` at the slot's base).
- `tests/test_modules_layout.py`: `recomp/nro.py` (the 0x80-byte header is not code: the lifted range starts after
  it), the slot in the layout.
- Self-tests `ro-checks` (NRR versions 0 and 1, every refusal of `ro_validate_nro`), `ro-session` (the command order
  and argument checks of `ldr:ro`) and `ro-map-code` (`runtime/tests/test_ro.c`).
- The gate: lift coverage of nro0 must have 0 unhandled words; nro0's C must compile (a sample of chunks).
- With the game: the boot log lines above.

## Known problems

- rtld has no self-test without the game: lazy binding and `RoModule` filling are exercised by the boot only.
- Assumption: the byte at `RoModule+0xc0` is always 0x14, the value LoadModule writes; its meaning is not known.
- Assumption: one NRO per process (1.1.1 maps one; the layout reserves one slot).
- Assumption: an unresolved data import (not a function) bound to a lazy entry would fail at its first use, not at
  load; 1.1.1 has none.
- The NRO's 1,203 imports are not surveyed into `docs/coverage.tsv` yet (the survey reads the ExeFS only).
- `UnmapManualLoadModuleMemory` is not implemented (not reached).

## Code files

`tools/build/build.py`, `tools/build/nro_setup.py`; `recomp/nro.py`, `recomp/layout.py`, `recomp/gen.py`;
`runtime/sdk/services/ldr_ro.c`, `ro_checks.c/.h`; `runtime/core/boot/boot.c`, `rtld.c/.h`;
`runtime/core/loader/nro.c`; `runtime/core/memory/mem.c`; `runtime/cpu/dispatch.c`; `runtime/tests/test_ro.c`.
