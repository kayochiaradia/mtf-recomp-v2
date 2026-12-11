# What phase 2 took from mkw-recomp's lifter

Read 2026-12-06 for phase 2 (the lifter). Facts about the source and what was done with it; the rules that resulted
are in [../dev/reference/lifter.md](../dev/reference/lifter.md) and [../dev/reference/layout.md](../dev/reference/layout.md).

## Source

| Project | Where | Commit | Licence |
|---|---|---|---|
| mkw-recomp (Mario Kart World on PC) | https://github.com/adriadam10/mkw-recomp, local copy read-only | 6de36c19aea8e8818a0b20ae403e7e72a40a162a | MIT, Copyright (c) 2026 Adrià (`recomp/LICENSE.mkw-recomp`) |
| totk-pc-recomp, where mkw-recomp's lifter, `simd_c.py` and `runtime/cpu` come from | via mkw-recomp | c3b9a4e (`fma.c`: 34b4fae; removed by decision 0016) | MIT, Copyright (c) 2026 Valiantsin Dzerakh (`recomp/LICENSE.totk-pc-recomp`) |
| LAS Recomp, where totk-pc-recomp's lifter, generator, NSO reader and seeds come from | via the two above | da35b83 | MIT, Copyright (c) 2026 Peiikai |
| musl, `fma.c` / `fmaf.c` inside `runtime/cpu/fma.c` (removed by decision 0016) | via the two above | | MIT, Copyright (c) 2005-2020 Rich Felker and contributors |

Every adapted file names its source, commit and licence in its header; `THIRD_PARTY_NOTICES.md` has one row each.
mkw-recomp is also a Switch 2 project, so its lifter already decoded every instruction class of 1.1.1's `main` and
`sdk` (measured: 0 unhandled words before any change here). The work of this phase was correctness, the module
kinds, and the checks.

## What was taken, and how

| Our file | From mkw-recomp | How |
|---|---|---|
| `recomp/lifter.py` | `recomp/lifter.py` | adapted: changes below |
| `recomp/simd_c.py`, `recomp/flags.py`, `recomp/regs.py`, `recomp/jumptables.py` | the same names | copied: only imports, line wrapping to 120 columns, `mod.exe` for `mod.nso`, ruff's bugbear fixes; every changed line says `mtf-recomp-v2:` |
| `recomp/gen.py` | `recomp/gen.py` | adapted: module kinds, single-module mode, slimmer patch table, marker, trap sites in the manifest |
| `recomp/module.py` | `recomp/module.py` | adapted: the `Executable` interface, seed sources, `DT_INIT`/`DT_FINI` seeds |
| `recomp/layout.py`, `recomp/patches.py` | the same names | adapted: NRO slots and `place`; only `set`/`site`/`spin` lines |
| `recomp/branches.py` | the vectorised branch decoder inside `gen.py`'s `discover` | taken out so four users share one copy |
| `runtime/cpu/cpu.h`, `dispatch.h` | `runtime/cpu/` | adapted: memory order, 128-bit exclusive pair flags, NRO slot in the module list |
| `runtime/cpu/simd.h`, `simd_fp.h`, `fma.c` | `runtime/cpu/` | copied (`fma.c` removed by decision 0016) |
| `recomp/nro.py`, `recomp/executable.py`, everything in `tools/cpu/` | | ours; `lift_diff.py`'s method (DLL from the generated C, Unicorn at the same addresses, the Arm pseudocode where Unicorn is wrong) follows mkw-recomp's `tools/cpu/lift_diff.py`, the code is new |

Not taken: mkw-recomp's inline-asm lifter path (`simd='asm'`, unused by its own generator), patch spans, code mods
and image patches, the plugin override and host-function registry of `dispatch.h` (a later phase decides), and its
spin-wait list and finder, which come from nxnative (ideas only for this project: `tools/cpu/spin_waits.py` uses a
rule written here from the AArch64 semantics).

## What changed, and why

| Change | Why | Measurement or source |
|---|---|---|
| `LDAR`/`LDAXR`/`STLR`/`STLXR` and every `CAS`/`SWP`/`LD<op>` with A or L are seq_cst; `LDAPR`/`LDAPUR` acquire; the rest relaxed | AArch64 acquire/release is RCsc; C11 orders a release store before an acquire load only between seq_cst operations. mkw-recomp used acquire/release for `LDAR`/`STLR` (x86's store buffer then lets `STLR x; LDAR y` pass each other) and seq_cst for every CAS | Arm ARM B2.3; the C11-to-AArch64 mapping. 2,634 `LDAPR` now cost what they should (plain loads); on x86-64 only `STLR` changes code (`xchg`) |
| `DMB *LD` acquire fence, `DMB *ST` release fence, others seq_cst | mkw-recomp made every barrier an `mfence` | 201 `DMB *LD` and 5 `DMB *ST` in `sdk` no longer emit one |
| `LDXR`/`STXR` relaxed, `LDAXR`/`STLXR` seq_cst | mkw-recomp ignored the o0 bit | Arm ARM |
| Strict decoding of reserved fields | mkw-recomp lifted some unallocated encodings as other instructions (`RMIF`/`SETF` space of `ADC`, `CCMP` o2/o3, `SMULH` o0/Ra, extended-register shift above 4, `EXTR` o0/N, PAC Z forms with Rn != 31, branch-register forms) | each one now raises `Unsupported`; 0 such words in `main`/`sdk` |
| New forms: `BRAA`/`BRAB`/`BLRAA`/`BLRAB` (and Z), `LDRAA`/`LDRAB`, `LDAPUR*`/`STLUR*`, `STZG`/`ST2G`/`STZ2G`, `LDG` | the NRO of a later phase may use them | 0 in `main`/`sdk`; each has a differential case |
| `STG` without writeback lifts to nothing | the first version declared an unused address variable: the only warning of the whole compile check | 1 site in `sdk`; 0 warnings after |
| B.cond decoding requires bit 24 = 0 (`recomp/branches.py`) | mkw-recomp's mask accepted an unallocated encoding as B.cond | Arm ARM C4.1 |
| No inline-asm path | unused by mkw-recomp's generator; one lowering is easier to keep right | |
| Module kinds behind `recomp/executable.py`; NRO slot; `--module` | the game is an NRO loaded at run time; its slot must be fixed before it exists | [layout.md](../dev/reference/layout.md) |
| Seeds keep their sources; `DT_INIT`/`DT_FINI` are seeds | a Switch 2 NSO starts with the word `0x1`, not a branch to the entry | the coverage tool shows each seed's source as evidence |
| Generated-file marker in every output, refused by the content check | nothing of the game in git | `tests/test_check_content.py` |

## Where the mkw-recomp shape was kept

The project's design rules ask for small functions and files and for table rows over scattered conditionals. These
parts keep mkw-recomp's shape anyway, so a fix found upstream can be compared and ported line by line:

- `recomp/lifter.py`: the decoder is mkw-recomp's if-chains over the encoding groups (`dp_imm`, `branch_sys`, `ldst`,
  `dp_reg`; `dp_reg` is 133 lines), not a table; new forms were added inside the same chains. The instruction
  classes for reports are a table (`tools/cpu/insn_class.py`).
- `recomp/gen.py`: `Emitter.function` (170 lines), `main` (161) and `discover` (85) keep their upstream structure;
  the parts that were shared or new moved out (`recomp/branches.py`, `recomp/executable.py`, `plan_modules`).
- `recomp/jumptables.py` (about 1,350 lines, over the 1,200-line guide) and `recomp/simd_c.py` are copied whole.
