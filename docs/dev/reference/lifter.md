# The lifter (AArch64 to C)

## What it is

The lifter turns the game's AArch64 machine code into C, ahead of time, one C function per guest function. The C is
compiled for the PC and linked with the runtime; nothing interprets or JIT-compiles guest code
(AGENTS.md, "No emulation"). It lives in `recomp/` and writes only under `build/generated/<version>/`.

Phase 2 lifts the two modules of the ExeFS, `main` and `sdk`. The game proper is an NRO that `main` unpacks at run
time; setup captures it as a file ([nro-capture.md](nro-capture.md)) and the same generator lifts it into a reserved slot
([layout.md](layout.md#the-nro-slot)).

## How it works

`recomp/gen.py` drives everything:

1. **Place** the modules ([layout.md](layout.md#guest-addresses)): each gets a fixed guest base; guest address =
   host address.
2. **Load** each module through one interface (`recomp/executable.py`: NSO or NRO, chosen by magic).
3. **Discover** function starts (below), then **check the sites** (below) before a worker starts.
4. **Emit** C for every function, in parallel worker processes, into chunks of about 3 MB
   (`<module>_NNNN.c`), plus `<module>_table.c` (address -> function pointer) and `manifest.json` (counts, every trap
   site, the setjmp owners, the functions with registers in locals).

### Function discovery

Seeds come from the module itself (`recomp/module.py` `seed_sources`): the `.eh_frame_hdr` search table, exported
`FUNC` symbols, `R_AARCH64_RELATIVE` relocation targets that land in `.text`, and `DT_INIT` / `DT_FINI`. Then every
`BL` target, every code address materialised by `ADR` or `ADRP`+`ADD`, and, to a fixpoint, every target of a branch
that leaves the function it is in. A function ends where the next one starts.

### Site tables

`recomp/versions.py` keys by build id the places where the generator emits something other than the game's own
instruction: the scene-scale test, the draw-skip point and bypass, the frame limiter and its rate int, the game-speed
stores, the step counters and their bypasses ([frame-pipeline.md](frame-pipeline.md#steps-without-a-picture)).
`recomp/sites.py` checks every row of a module in the driver, after discovery and before the worker pool, so a bad row
stops the run with its table and offset before any C is written:

- each offset lies in `.text` and decodes to the form its table needs (a `b.cond` to a `ret` for the scene-scale test,
  `add`/`sub` of an unshifted `#1` on a general register for a step counter, one 32-bit float store for a game-speed
  store; the decision point follows a call, the present bypass comes back after one);
- no instruction is a site of two tables, nor a site and a patch-table address;
- a bypass leaves and comes back inside one function, forward, and leaves at a plain instruction that writes no flags
  and does not call the runtime (`regs.ESCAPE`): the flag and register plans take the bypass edge as leaving after that
  instruction, so a flag it writes would be read on the bypass path without having been written;
- the frame limiter is a function start and its rate is an aligned int of the module's `.data` or `.bss`.

An NRO lifted into the layout's NRO slot must be a supported version's (`Version.nro_build_id`) with a row in every
table: otherwise its frame-rate and scene-scale sites would be left out without a word. `--no-sites` lifts such an NRO
anyway (a survey). After the workers, the emitted count of each kind must equal the rows' (`sites.expected`); a
difference is a generator fault the row checks cannot see, and the run stops before the module's table and manifest.

What a row emits is in `recomp/sites.py` too: each table's emit function turns a row into `Site`s, one per instruction
(`sites.emitted`), and the Emitter of `recomp/gen.py` has one path for all of them: a line of C before the instruction
(the decision point, the bypasses' `goto`, the frame limiter's return), the instruction's C rewritten (the game-speed
stores), a conditional branch's condition rewritten (the scene-scale test), or an alternative word under a switch (the
step counters); a bypass's rejoin is a label and an edge of the flag and register plans. A new kind of site is a table
in `recomp/versions.py`, a row of `sites.TABLES`, its check and its emit function. Moving the emits there (2026-12-20)
left the generated C of 1.1.1 byte for byte the same.

### One function in C

Each guest function becomes `void f_<address>(Cpu *c)` over the guest CPU state of `runtime/cpu/cpu.h`. Inside it:

- **Branches inside the function** are `goto`s. A resolved jump table becomes a `switch` over its proved targets
  (124 in `main`, 669 in `sdk`). Pointer branches use `rt_dispatch` (292 and 11,922).
- **Calls** are C calls; a branch to another function is a tail call (`__attribute__((musttail))`).
- **Flags** live in function-local variables (`recomp/flags.py`) and **the 6 most used registers** in C locals
  (`recomp/regs.py`); both are written back to the `Cpu` wherever the runtime can look (calls, exits, SVCs).
- **A backward branch** gets a compiler barrier, so a load another thread changes is read again on every pass of the
  loop. Loops with a call get it too: when a pass can jump over the call, clang may reuse the last pass's load on it,
  and a guest thread then waits on a stale value (a small loop of that shape compiled so with the build's flags). It
  showed no clear cost in matches (98.9 against 100.7, 105.0 against 107.6 and 129.3 against 118.5 frames per second).
  A branch that closes a spin wait calls `rt_spin_gate` instead.

### Jump tables

`recomp/jumptables.py` walks backward from each `br` to the function entry or the preceding block terminator.
It evaluates that straight-line code to tell a computed code address from a function pointer. The window holds
256 instructions. In a scan of all three 1.1.1 modules, 64 instructions missed two NRO tables. Windows of 96,
128 and 256 recovered the same two. The largest tested window leaves the most room for a distant base.

If the window ends inside the block, the branch enters the function-wide table resolver as a candidate. When
the resolver proves local targets, the generator emits their case labels. Otherwise the branch uses the same
all-label fallback as an unresolved computed jump (27 functions in `sdk` use this fallback). The fallback can
reach a case in the middle of the function and passes an address outside the function on to `rt_dispatch`.

Each module's `manifest.json` records one `stats.cut_windows` per emitted `br` whose scan omitted part of its
block, including cuts that the resolver subsequently proved. Each such branch also counts once under either
`jump_tables` or `all_label_fallbacks`. Reaching the block boundary exactly at the limit counts as a complete
window. Run `uv run pytest tests/test_gen.py -k jump -q` for the synthetic table, fallback and boundary cases.

### Instruction classes

`recomp/lifter.py` handles integer, memory, branch and system instructions; `recomp/simd_c.py` lowers FP, AdvSIMD,
crypto (AES, SHA-1/256) and CRC32 to portable C over `runtime/cpu/simd.h` and `simd_fp.h` (bit-exact with the Arm
pseudocode, FPCR rounding modes, flush-to-zero and default NaN included). `tools/cpu/insn_class.py` names the classes
(one table of mask/value rows); the counts below are from `tools/cpu/lift_coverage.py` on 1.1.1.

| Class (ARMv8.x) | main | sdk |
|---|---|---|
| PAC hints (PACIBSP, AUTIBSP...) (8.3) | 1,096 | 25,593 |
| PAC branches (RETAB, RETAA...) (8.3) | 1,045 | 22,612 |
| PAC data (PACIA, XPACI...) (8.3) | 0 | 5 |
| LSE `LD<op>` (8.1) | 12 | 982 |
| CAS (8.1) / CASP | 1 / 0 | 699 / 0 |
| SWP (8.1) | 1 | 250 |
| LDAPR (8.3, RCpc) | 42 | 2,592 |
| LDAR / STLR | 5 / 4 | 689 / 738 |
| LDXR family / STXR family | 0 / 0 | 3 / 2 |
| LDAPUR / STLUR (8.4) | 0 | 0 |
| MTE tag instructions (8.5) | 0 | 1 |
| DMB (full / LD / ST), DSB, ISB | 0 | 96 / 201 / 5, 7, 3 |
| WFE, YIELD, SEV | 0 | 10 |
| CRC32 / AES / SHA | 0 | 48 / 532 / 968 |
| SVC | 0 | 57 |

### Speed

(Plano 4, lote 1.) Changes that make the generated code faster, each ported from totk-pc-recomp or mkw-recomp
(`docs/research/lifter-speed-references.md`) behind a code option of the build (`build.md#code-options`), each
measured alone against the same base and kept on only where it measured better.

How each was measured: Intel Core i9-11900K (8 cores, 16 threads), 64 GB, NVIDIA GeForce RTX 5080 (driver 621.47),
Windows 11 Pro 26200, clang 23.1.5 (llvm-mingw 20261104), 2026-12-08, base = commit ba8900d, `avx2`. Deterministic
first: the `.text` of `mtf-recomp.exe` and of the generated objects per module, and the x86 instructions of the 30
guest functions entered most often in 45 s of the main-menu route with `--gpu null --fnprof 1` (15 of them are `sdk`
PLT stubs; the rest are the audio renderer's pool and voice queries, the OS critical section and TLS reads, a font
lookup and four `nro0` functions), counted with `llvm-objdump` between each function's symbol and the next. Then CPU
time: three runs of `tools/gfx/hw_measure.py`'s Tournament route (150 s, Vulkan), the CPU seconds of every thread of
the process; other agents were compiling on the machine during these runs, so the spread of the three is large (base:
185.5 / 199.2 / 192.8 s, spread 13.7 s) and a difference smaller than the spread is not claimed. A run that ends in
one of the two known crashes that do not come from the generated code (the start-up race of `input.md#known-problems`;
the replay thread's stale texture view, fixed on 2026-12-08: `../symptoms.md`) is run again and counted.

| Item | Option | Default | `.text` of the exe | Hot 30, instructions | CPU s, 3 runs (median, spread) |
|---|---|---|---|---|---|
| base | | | 99,677,830 | 1,552 | 192.8, 13.7 |
| 1.8 `-O1` without LLVM's optional module passes (mkw-recomp f3ed691) | `light-passes` | on | 99,245,670 (-0.43 %) | 1,527 (-1.6 %) | 194.6, 17.8 |

1.8, `light-passes`: the generated objects shrink by 432 KB (`main` -1.3 %, `nro0` -0.6 %, `sdk` +0.2 %); of the hot
30, the OS critical section's enter and leave lose 11 and 16 instructions and the rest stay within two; the 209
generated objects compile in 78.6 s instead of 89.3 s (wall time, 16 jobs). CPU time does not move beyond the spread,
so the option is on for the smaller code and the shorter build. The main-menu boot (2,672 frames in 45 s) and
`lift_diff.py --code-opts light-passes=1` (600 of 600 cases, `avx2` and `noavx2`) agree with the base.

#### Measured and removed

The other items of lote 1 were ported on branch `perf-lifter` (2026-12-08, commits 5ee26dc to 73557d9), each behind its
own code option and checked (`lift_diff.py` 600 or 640 of 640 cases in `avx2` and `noavx2` with it on; the FP forms,
the FCMP conditions and TBL checked against the C over millions of inputs, 0 mismatches; the main-menu boot reaching
about 2,670 frames in 45 s), then measured and left out of the tree: what gains nothing beyond the runs' spread in this
game does not stay behind an option. The sources and what each would have changed are in
`docs/research/lifter-speed-references.md`.

| Item | Option it had | `.text` of the exe with it | Hot 30, instructions |
|---|---|---|---|
| 1.1 the Cpu addressed from `c + 128` (totk-pc-recomp 4533892) | `cpu-rebase` | 93,750,966 (-5.5 %) | 1,643 (+7.6 %) |
| 1.2 Cpu field addresses folded into each access (totk-pc-recomp 050d565) | `cgp-scan` | 99,243,334 | 1,527 |
| 1.2 structure load/store loops unrolled (the same) | `sl-unroll` | 99,335,046 | 1,527 |
| 1.3 the FP check's slow path out of line (totk-pc-recomp 21504e1) | `fp-slim` | 95,687,926 (-3.6 %) | 1,527 |
| 1.4 cheaper exact FP forms (totk-pc-recomp 631d067) | `fp-form` | 98,616,934 (-0.63 %) | 1,527 |
| 1.5 PLT stubs bound at lift time (totk-pc-recomp 39b38b9, e78d6dc) | `plt-direct` | 99,599,078 (+0.35 %) | 1,644 (+7.7 %) |
| 1.6 a B.cond after its FCMP compares directly (totk-pc-recomp 2b5b7b0) | `fcmp-direct` | 98,386,038 (-0.87 %) | 1,527 |
| 1.6 TBL/TBX as PSHUFB (the same) | `tbl-pshufb` | 99,077,062 (-0.17 %) | 1,527 |
| 1.7 no per-op FPCR.RMode test (mkw-recomp f435b69, FP part) | `fp-nearest` | 97,113,574 (-2.1 %) | 1,527 |
| all of 1.1 and 1.3 to 1.7 together | | 87,776,470 (-11.6 %) | 1,773 |

1.2's two options changed no instruction of the hot 30 and measured 196.4 s against 194.0 s (quiet machine), so they
went first. The rest were compared in turn on 2026-12-08 (one Tournament run of each build after a quiet check,
CPU seconds of every thread from `QueryThreadCycleTime`): from the eighth run on, all seven on took 181.25, 174.64 and
178.24 s, the defaults 180.77 and 190.76 s, `cpu-rebase` alone 181.07 and 181.14 s, inside the spread. Since all seven
were the lowest in both rounds, a closing comparison ran on 2026-12-10 (the same machine and frozen builds of 73557d9,
five alternating Tournament runs a side, each after a quiet check; the rule written before the runs: every run with
all seven below every run without, and 2.5 % or more between the medians):

| Build | CPU s, every thread, in run order | Median | Spread |
|---|---|---|---|
| defaults | 191.7, 205.6, 202.3, 201.1, 197.9 | 201.1 | 13.9 |
| all seven on | 193.7, 198.2, 193.9, 199.9, 197.8 | 197.8 (-1.6 %) | 6.2 |

Neither part of the rule held, so the seven options left the code and only `light-passes` came to `main`. Two runs
that ended in the replay thread's stale texture view (fixed since) were run again.

## What the console does

### Memory order

The console's CPU (Arm Cortex-A78C) is weakly ordered; the code orders memory with acquire/release instructions and
barriers. Two kinds of acquire exist: `LDAR` (RCsc: a store-release followed by a load-acquire stays in that order)
and `LDAPR` / `LDAPUR` (RCpc: that pair may be reordered; made for C11 `memory_order_acquire`). The usual C11 to
AArch64 mapping, read backwards, gives what each form must become:

| AArch64 | C11 here | Why |
|---|---|---|
| `LDAR`, `LDAXR` | `__ATOMIC_SEQ_CST` load | RCsc: C11 keeps a release store and a later acquire load in order only when both are seq_cst |
| `STLR`, `STLXR` | `__ATOMIC_SEQ_CST` store | same pair, the store side (on x86-64: `xchg` instead of `mov`) |
| `LDAPR`, `LDAPUR*` | `__ATOMIC_ACQUIRE` | RCpc is exactly C11 acquire |
| `CAS*`, `SWP*`, `LD<op>*` with A or L | `__ATOMIC_SEQ_CST` | what C11 compilers emit for a seq_cst RMW (`CASAL`, `SWPAL`, `LDADDAL`) |
| the same without A and L | `__ATOMIC_RELAXED` | no ordering asked |
| `CAS` failure order | seq_cst with A, else relaxed | a failed CAS is a load: acquire only if A |
| `LDXR` / `STXR` (no A/L) | relaxed load / relaxed CAS | o0 = 0 |

### Barriers

`DMB *LD` orders earlier loads against later accesses: an acquire fence. `DMB *ST` orders stores against stores: a
release fence. Every other `DMB`, `DSB` and `ISB` is a full (seq_cst) fence. `SB` (speculation barrier) and the
cache maintenance instructions (`DC CIVAC`, `IC IVAU`...) have no visible effect on a coherent host and become
nothing; `DC ZVA` zeroes the 64-byte block the console's `DCZID_EL0` announces (no `DC ZVA` occurs in 1.1.1's
`main` or `sdk`).

### Exclusives

`LDXR`/`STXR` pairs are emulated with a compare-and-swap: the load remembers address and value in the `Cpu`, the
store succeeds when memory still holds that value (`runtime/cpu/cpu.h` `EXCL`). `CLREX` drops the remembered address.
`LDXP`/`STXP` of two X registers use a 128-bit CAS (`cmpxchg16b`, x86-64-v3).

### Pointer authentication

The console signs return addresses (`PACIBSP` ... `RETAB`) and some data pointers with keys the kernel sets per
process. Signing puts a code in the pointer's unused high bits; authenticating checks and removes it, and a wrong code
makes the pointer fault when used.

### Memory tagging (MTE)

The instructions exist (one `STG` in `sdk`, in the unwinder's stack retagging, used only for frames whose CIE asks
for MTE tags), but the console runs without tag checks: a tag store changes no data, and loads and stores never fault
on a tag.

### System registers

`CNTFRQ_EL0` reads 31,250,000 (Hz) and `CNTVCT_EL0` counts at that rate; `CTR_EL0` reads `0x8444c004` (64-byte
cache lines) and `DCZID_EL0` reads 4 (`DC ZVA` zeroes 64 bytes). `TPIDR_EL0` is the thread's own register,
`TPIDRRO_EL0` the kernel's thread pointer. `FPCR` holds the rounding mode, flush-to-zero, default NaN and the
half-precision format.

### Undefined words and traps

An undefined instruction raises an exception that ends the process (the game's crash handler reports it). The SDK's
toolchain uses that on purpose: `UDF` with immediates `0x8002`, `0x8005`, `0x8009`, `0x800a` follows failed checks
(`cmp; b.hs ok; udf`) and fills deleted functions (whole functions consisting of one `UDF`). Zero words pad after
calls that never return and between functions.

## What we do the same and where we differ

| Subject | Same as the console | Different, why, measurement |
|---|---|---|
| Memory order | the ordering each instruction promises, mapped as in the table above | stronger than needed in one place: an RCsc acquire is seq_cst, which on x86-64 costs nothing for loads (a plain `mov`) and an `xchg` for `STLR` |
| Barriers | the ordering promised | `DMB *LD` / `*ST` cost nothing on x86-64 (TSO already keeps those orders); a full DMB is an `mfence` |
| Exclusives | a store-exclusive succeeds exactly when no other thread changed the value | ABA: another thread writing the same value back between the pair goes unnoticed (the console's monitor would fail the store). Correct for every lock and counter pattern; documented in `runtime/cpu/cpu.h` |
| Pointer authentication | the value every correct program sees | the identity: no pointer is ever signed, so signing, stripping and authenticating return the pointer unchanged, as on the console for a pointer signed and authenticated with the right modifier. A forged pointer is not caught (the console would fault). `PACGA` gives a stable hash, not the console's MAC (0 occurrences) |
| MTE | the console's behaviour without tag checks: tag stores change no data, `STZG`/`STZ2G` zero their granules, `LDG` reads tag 0 | none |
| System registers | `CNTFRQ_EL0`, `CTR_EL0`, `DCZID_EL0` read the console's values; `MSR FPCR` keeps the four FPCR fields and sets the host's flush-to-zero (`rt_fpcr_sync`) | `CNTVCT_EL0` comes from `rt_ticks()` (runtime, later phase) |
| Undefined words | `rt_udf(c, pc)`: the runtime raises the console's undefined-instruction exception there | none. 32 such words in `main` and 2,227 in `sdk` are reachable by some path from a function start, each with its evidence in the coverage report: zero-word padding after a call that never returns (17 and 2,117); the toolchain's `UDF #0x80xx` trap words (12 and 76: deleted functions, which start with one, and checks that end in one); data words that a relocation points at and that therefore count as function seeds (3 and 2: the module header's first words and a zero word); and words inside the 13 `sdk` functions whose computed `br` is counted as reaching every word (33) |
| Spin waits | the loop's result | a back-edge listed as a spin wait calls `rt_spin_gate` (the runtime may yield there); 2 in `main`, 5 in `sdk` |
| FlagM (`CFINV`, `RMIF`, `SETF8/16`) | not lifted: 0 occurrences in `main` and `sdk` | the lifter refuses them (`Unsupported`), so `lift_coverage` would list them by address if the NRO had any |

## Options

`recomp/gen.py`:

| Option | Default | What it does |
|---|---|---|
| `--exefs DIR` / `--module FILE` | one is required | lift the ExeFS's modules, or one NSO / NRO file alone ([layout.md](layout.md#lifting-one-module-alone)) |
| `--name`, `--base` | file name; the layout's base | `--module`: its name in the layout; its base when the layout has no such name |
| `--out DIR` | `build/generated/<version>` | where the C goes |
| `--modules a,b` | every NSO of the ExeFS | `--exefs`: which ones |
| `--patches FILE` | `build/patches/<version>.txt` when it exists | the patch table (`spin` lines from `tools/cpu/spin_waits.py`) |
| `--jobs N` | CPU count | worker processes |
| `--chunk-fns`, `--chunk-bytes`, `--big-fn` | 3000, 3 MB, 300 kB | chunk sizes |
| `--reg-locals N` | 6 | registers per function kept in C locals |
| `--no-callee-saved-trust` | off | reload X19-X29 and SP after every call (to tell a broken callee from a generator bug) |
| `--limit N` | all | emit only the first N functions of each module |
| `--no-sites` | off | lift an NRO of no supported version without the site tables ([site tables](#site-tables)) |

## How to test it

All of these run on Windows and need no game file except where noted. Measured on an Intel Core i9-11900K
(8 cores, 16 threads, 64 GB), Windows 11 Pro 10.0.26200, Python 3.14.7, clang 23.1.5 (llvm-mingw 20261104),
Unicorn 2.1.4; GPU not involved; no scene (offline tools); 2026-12-06; no commit yet (the repository has none).

- Unit tests: `uv run python -m unittest discover -s tests` (`test_lifter.py`, `test_lift_diff.py`, `test_gen.py`,
  `test_modules_layout.py`, `test_patches_spins.py`).
- The gate's lifter stage (`tools/gate.py`) runs the coverage tool, the generator and the compile check on the game
  copy when `build/game/<version>/exefs` exists.

### Coverage tool

`uv run python tools/cpu/lift_coverage.py --exefs build/game/1.1.1/exefs [--json FILE] [--list N]` lifts every word
of each module's `.text`, counts words by class, and for every word the lifter cannot translate ("unhandled") or
lifts to a trap on purpose, decides whether a path from a function start reaches it, with the evidence (a seed, a
branch, a fall-through, a jump table). Exit status 1 when a module has more unhandled words than `--max-unhandled`
(default 0). 1.1.1: `main` 1,589 functions, 156,576 words, 0 unhandled; `sdk` 47,907 functions, 2,021,700 words,
0 unhandled; 13 s for both.

### Differential test

`uv run --with unicorn python tools/cpu/lift_diff.py [--n 200] [--seed S] [--classes ...] [--code-opts NAME=0|1,...]`
generates random cases per class (one table row per class), lifts them through the whole
generator (`gen.Emitter`: lifter, local flags and registers, spills), compiles them with clang into a shared library
(with the build's code options, or those of `--code-opts`: `build.md#code-options`), and runs each case from the same
registers, flags, FPCR, vector registers and 64 KiB of memory both there and in Unicorn (CPU model "max"), comparing
X0-X30, SP, V0-V31 and the memory. Flags are compared through `cset` of all 14 conditions and `mrs nzcv` appended to
the flag-setting cases. Where Unicorn is not the reference the row says so and uses the Arm pseudocode: the MTE tag
instructions (Unicorn's "max" has no MTE) and `LDSMAX`/`LDSMIN` of a byte, halfword or word (Unicorn 2.1.4 compares
them unsigned: measured, `LDSMAXB` with memory `0x80` and `Rs = 1` leaves `0x80`). Three seeds of 200 cases per class,
9,000 cases: all agree. A run with every 64-bit constant of the C flipped in bit 0 fails 256 of 900 cases, so the
harness sees wrong results; the memory order cannot be seen in one thread and is checked in the C text
(`tests/test_lifter.py`).

### Compile check

`uv run python tools/cpu/compile_check.py [--share main=1,sdk=0.05]` compiles generated chunks into objects with
`-std=gnu11 -O1 -fno-strict-aliasing -march=x86-64-v3 -Wall -Wextra` (`tools/cpu/toolchain.py`) and counts warnings
and errors per flag. 1.1.1: every file of `main` and of `sdk` (56 files, 153 MB of C) in 27 s, 0 warnings, 0 errors.
The compiler is found through `MTF_CLANG`, then `clang` on `PATH`, then `build/toolchain/*/bin/clang`.

### Spin waits

`uv run python tools/cpu/spin_waits.py --exefs build/game/1.1.1/exefs [--write build/patches/1.1.1.txt]` lists the
loops only another thread can end, by a rule written for this project: a natural loop within [head, back-edge] that
calls nothing, stores nothing, computes nothing in FP/SIMD registers, carries no register value from one pass to the
next, and has a way out whose condition depends on a load not based on SP or X29. 1.1.1: 2 in `main`, 5 in `sdk`
(one is the SDK's WFE + `LDAXR` lock wait). `--write` replaces the `spin` lines of the patch file; the generator then
emits `rt_spin_gate(c, head)` on each back-edge.

## Known problems

- The exclusive-pair emulation cannot see ABA (above).
- FlagM instructions are not lifted (none in `main`/`sdk`).
- The spin-wait rule misses a wait whose blocks lie outside [head, back-edge] or that computes in vector registers;
  a missed wait costs host CPU time, not correctness.
- Linux: the generator and tools are portable Python and the C is plain GNU C, but phase 2 was built and tested on
  Windows only.
- `FPSR` cumulative exception bits are not modelled by the SIMD lowering, so the differential test does not compare
  them.

## Code files

| File | Role |
|---|---|
| `recomp/gen.py` | the generator: options, discovery, emission, manifest |
| `recomp/lifter.py` | integer, memory, branch, system instructions |
| `recomp/simd_c.py` | FP, AdvSIMD, crypto, CRC32 |
| `recomp/flags.py`, `recomp/regs.py` | function-local flags and registers |
| `recomp/jumptables.py` | jump table resolution |
| `recomp/branches.py` | direct branch targets |
| `recomp/module.py` | one module: words, seeds, lift cache |
| `recomp/patches.py` | the patch table (`spin`, `site`, `set`) |
| `recomp/sites.py` | the site tables' checks ([site tables](#site-tables)) |
| `runtime/cpu/cpu.h`, `simd.h`, `simd_fp.h`, `dispatch.h` | the C the generated code includes |
| `tools/cpu/lift_coverage.py`, `lift_diff.py`, `compile_check.py`, `spin_waits.py` | the checks above |
| `tools/cpu/insn_class.py`, `modules_cli.py`, `toolchain.py` | their shared parts |
