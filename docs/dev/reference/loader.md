# The loader: modules, linking and the boot

## What it is

What the console's loader and its runtime linker (rtld) do before the game's first instruction: put the ExeFS modules
(`main`, `sdk`) at their bases, apply their relocations, bind each module's imports to the module that defines the
name, run the module initializers, and start the main thread in `nn::init::Start`. Here the modules' code is the
lifted C linked into the executable; their data comes from the player's NSO files. `runtime/core/loader/` and
`runtime/core/boot/`.

## How it works

### Modules

`ldr_load_nso` reads an NSO from `build/game/<version>/exefs/`: the header, the three segments (LZ4 block format,
each checked against its SHA-256 in the header), MOD0, and the dynamic section (symbol and string tables, RELA, PLT
relocations, RELR, DT_INIT, init array, DT_GNU_HASH for the symbol count). The image is committed at the module's
base from `layout.h` (`layout.md`): text, rodata and data at their offsets, `.bss` zeroed. 1.1.1: `main` at
`0x7000000000` (353 symbols), `sdk` at `0x7000e00000` (27,867 symbols). After linking, `ldr_seal` makes text and
rodata read-only to the host (`memory.md#module-pages`).

### Relocations and import binding

For each module, in load order: `R_AARCH64_RELATIVE`, `GLOB_DAT`, `JUMP_SLOT`, `ABS64` (RELA and PLT), and RELR
words. A symbol is resolved in this order: an SDK override registered under the name (below), then the
first module in load order that defines it, then a weak name resolves to 0. A strong name nothing defines is counted
and logged by name; the boot binds it to a trap of its own that names it when called (exit 70 with
`boot: the guest called <name> (from <caller>), which no module defines and the host does not implement`). The
console's rtld binds lazily, so such an import fails only if it is called. 1.1.1: `main` imports `Abort()`
(`_Z6Abort_v`), which no module defines and the boot never calls:

```
loader: main imports _Z6Abort_v, which no module defines and no host function replaces
loader: main linked: 112 RELA, 246 PLT, 25 RELR words, 1 unresolved
loader: sdk linked: 11251 RELA, 9653 PLT, 504 RELR words, 0 unresolved
```

The lifted code itself needs no binding: an import is a data word (a GOT slot) that the lifted code loads and
branches through `rt_dispatch`, so binding the slot to the defining module's guest address is enough.

### The rtld lookup slot

Every module that exports `nn::ro::detail::g_pLookupGlobalManualFunctionPointer` gets, from rtld, the address of one
process-wide writable slot, through which the SDK's `nn::ro` installs its `LookupGlobalManual` (nxnative's
`services.md`, "Runtime linker callback": `rtld+0x888` on the console). The host plays rtld, so the slot is a word of
a kernel-region page here. Without it `nn::ro::InitializeWithPortName` stores through a null pointer (exit 78, the
first symptom of `docs/dev/symptoms.md` for this phase). Nothing on the host calls through the slot in this phase (no
NRO is linked).

### Host functions

A host function callable from guest code gets a synthetic guest address in the `hostfn` window (`0x7100000000`, 16
bytes apart, never mapped), registered with a name; `rt_dispatch` finds it like lifted code, and crash reports name it
(`<rtld: module initializers>`). `rt_call(cpu, addr, n, args...)` calls guest code from the host with the AAPCS64
argument registers and returns `x0`. The boot uses both for rtld's callbacks and the main thread's entry; the
self-tests use them for their guest-side workers.

### SDK overrides

The few SDK names whose lifted code cannot run on a PC, because they drive hardware or a system the runtime replaces
(decision 0003; the graphics driver and the display, decision 0007), are taken over by host functions
(`runtime/core/loader/override.c`). Each area adds a table of `{symbol, host function, why, test}` before the boot
(`runtime/sdk/override/overrides.c` for `nv::` and `nn::vi`, `runtime/gfx/nvn/nvn_procs.c` for `nvnBootstrapLoader`);
an area that hands host functions out at run time instead of binding them by name (the NVN procedures) adds a
registrar. The boot (`ovr_bind`) registers each entry's host function in the hostfn window, then runs the registrars,
before the dispatch table is built; the startup linker and rtld's `LookupGlobalAuto` (for the NRO) ask `ovr_lookup`
first and count the binds. A name registered twice is fatal. 1.1.1: 12 names (3 `nv::`, 8 `nn::vi`,
`nvnBootstrapLoader`) and one registrar:

```
override: 12 SDK names taken over by host functions, 1 registrars run
```

### Dispatch

Indirect branches (`BLR`, `BR` without a jump table, returns through a register the lifter cannot prove) call
`rt_dispatch(cpu, target)`: one flat table of 32-bit offsets from an anchor function per range of adjacent modules,
one slot per guest instruction (`(pc - lo) >> 2`), so a lookup is one range check and one load; the generated C jumps
with `musttail`. The module window and the hostfn window are 4 GiB apart, so each has its own table. A miss first asks
the guest's setjmp owners (`threads.md#leaving-guest-code`), then is a fatal error naming the address and the nearest
symbol (a symbol names an address only inside its own size). 49,496 lifted functions are in the tables for 1.1.1.
Every indirect call also checks `cpu->preempt` (`threads.md#virtual-cores`).

### The game glue

The runtime is built either with a game's generated C (`runtime/core/boot/game_glue.c`, which includes
`build/generated/<version>/layout.h` and the function-table declarations `tools/build/build.py` writes from
`layout.json`) or without (`game_none.c`, the `--no-game` self-test build). `GameGlue` gives the boot the version, the
module slots in load order (an NRO slot has no functions until `nn::ro` loads it) and the address range to reserve.
No other runtime file includes generated headers.

### Boot sequence

1. Read `exefs/main.npdm` (`kernel.md#the-process`); reserve the address space (`memory.md#regions`); start the
   kernel.
2. Load `main` and `sdk` (the NRO slot is skipped: filled at run time).
3. Register rtld's three callbacks and the main thread's entry as host functions.
4. Link (above); bind unresolved names to traps; give the rtld lookup slot.
5. Seal the modules; build the dispatch tables; install the symbolizer for crash reports.
6. Create the main thread (NPDM priority, core and stack size; stack in the stack region) and run it. It calls
   `nn::init::Start(handle, 0, modules-linked, module-initializers, module-finalizers)`; the SDK calls the second
   callback, which runs each module's DT_INIT in load order (`rt_call`).
7. From here the game's own code runs: `docs/dev/game/boot.md` has the measured sequence to the NRO capture.

## What the console does

The loader process (`ldr`) maps the NSOs with the permissions their segments ask for and starts the process at rtld,
which relocates and links every module, resolves imports by name in load order (lazily for PLT slots), and calls
`nn::init::Start`. rtld keeps process-wide state the SDK reaches through exported pointers (the lookup slot).

## What we do the same and where we differ

| Subject | Same | Different, and why |
|---|---|---|
| Load order, bases | Horizon's order (`main`, `subsdk*`, `sdk`) | bases fixed by `recomp/layout.py` (decision 0001), not randomized |
| Relocation types and resolve order | yes | imports bound eagerly at boot (no lazy PLT): the lifted code has no PLT stubs to patch; the result is the same for every name that resolves |
| Unresolved strong names | fail only when called | the trap names the symbol and the caller |
| rtld | its callbacks and the lookup slot | played by host code |
| Code pages | read-only | the host never executes them (the lifted C runs instead) |

## Options

`game-dir` (where `exefs/` is), `fnprof` (`build.md#options`).

## How to test it

- The self-test `synthetic-guest` (`runtime/tests/test_guest.c`): a tiny guest module assembled by
  `tools/build/synth_guest.py`, linked with its own generated function table, that goes through `rt_dispatch`,
  host functions, threads and events.
- `tests/test_build.py` `SynthGuestTests`: the synthetic module's result offsets match the C test, and it compiles
  in both variants.
- The boot itself: `build/bin/avx2/mtf-recomp.exe --timeout 20` must log both modules linked with 1 unresolved name
  in `main` and reach the NRO capture (exit 0).
- Self-test `gfx-nvn-procs` (`runtime/tests/test_gfx.c`): the overrides' tables are registered and
  `nvnBootstrapLoader`'s entry answers through the registry.

## Known problems

- NRO linking (`nn::ro` loading a lifted NRO at run time) is a later phase; the slot is reserved.
- An SDK override's host function must keep the SDK function's contract; each names the self-test that checks it
  (`ovr_entry(i)->test`, a file under `runtime/tests/`).

## Code files

`runtime/core/loader/nso.c`, `link.c`, `npdm.c`, `module.h`, `npdm.h`, `override.c/.h`; `runtime/sdk/override/`; `runtime/core/boot/boot.c`, `boot.h`,
`game.h`, `game_glue.c`, `game_none.c`; `runtime/cpu/dispatch.c`, `dispatch.h`, `hostfn.c`, `hostfn.h`.
