# Faster lifted code: what was read in totk-pc-recomp and mkw-recomp (plano 4, lote 1)

The speed work on the generated code of plano 4's first batch: each item ports one change of a reference project,
behind a code option or a generator option whose off value builds what was built before, and keeps it on only where it
measured better. This page says what was read where, what was taken and what changed on the way in; the generated
code's shape and the measurements are in `docs/dev/reference/lifter.md` and `docs/dev/reference/build.md`.

| Project | Where | Licence | Read |
|---|---|---|---|
| totk-pc-recomp | https://github.com/valentderah/totk-pc-recomp, branch `dev` | MIT (Copyright (c) 2026 Valiantsin Dzerakh), `recomp/LICENSE.totk-pc-recomp` | the commits named per item, with `git show` only |
| mkw-recomp | https://github.com/adriadam10/mkw-recomp, branch `main` | MIT (Copyright (c) 2026 Adrià), `recomp/LICENSE.mkw-recomp` | the commits named per item, with `git show` only |

Longshot (GPL-3.0) is named only where a reference credits an idea to it; nothing of its code was read for this work.

## 1.8: the generated code at -O1 without LLVM's optional module passes

Read: mkw-recomp `f3ed6911303e02ca9222315a88d9f609c296f6be` (`tools/build/build.py` `LIGHT_PASSES`, `light_flags`,
`runtime/cpu/cpu.h` `CPU_FL` on every helper). mkw-recomp credits the idea to Longshot's `LIGHT_PASSES` (GPL-3.0, idea
only); the pass list and the probe are mkw-recomp's (MIT).

Taken: the pass list (`-mllvm -opt-disable=...` and `-opt-bisect-verbose=false`) and the rule that the generated code's
helpers are `always_inline` so that they stay expanded without the inliner.

Changed on the way in: the list lives in `tools/cpu/toolchain.py` as the code option `light-passes` of the table
`CODE_OPTS`, which `tools/build/build.py --code-opts` and `tools/cpu/lift_diff.py --code-opts` read, instead of an
environment variable of the build alone, so the differential test compiles the cases as the game's build does; the
probe compiles a one-line file with the flags through the same command the build uses (WSL included) and says so when
the clang refuses them. Our `cpu.h` had its flag helpers `always_inline` already; the exclusive, atomic, ADC/SBC, bit
and FPCR helpers became so too.

Result (`docs/dev/reference/lifter.md#speed`): 0.43 % less code, 1.6 % fewer instructions in the 30 hottest guest
functions, the generated objects compile 12 % faster; CPU time the same within the spread of three runs. On by
default.

## The rest of lote 1: read, tried, removed

Each of these was ported on branch `perf-lifter` (2026-12-08) behind its own code option, checked, measured and left out
of `main` (`docs/dev/reference/lifter.md#measured-and-removed` has the numbers): none gained beyond the runs' spread in
this game. What was read, so that a later attempt starts from the same facts:

| Item | Read | What it does there | Why it gained nothing here, as far as measured |
|---|---|---|---|
| 1.1 | totk-pc-recomp 4533892 (`runtime/cpu.h` `rt_cpu_rebase`, `recomp/gen.py` `fn_head`) | `sp` in `x[31]`'s slot and the Cpu reached from `c + 128`, so x0-x30 and `sp` take 1-byte displacements | the code shrank 5.5 %, but each hot PLT stub grew from 23 to 29 instructions (the rebase, and `c` itself still needed for the tail call) |
| 1.2 | totk-pc-recomp 050d565 (`tools/build_game.py` `CGP_SCAN`, `runtime/simd.h` `SL_UNROLL`) | CodeGenPrepare's address folding past 100 users; the structure load/store loops unrolled | its gain came from V registers kept in a local array, which this lifter does not have (`sl_*` work on `c->v`); no hot instruction changed |
| 1.3 | totk-pc-recomp 21504e1 (`runtime/simd.h` `SNA`, `runtime/simd_fp.h` `rd_*`) | the FP result check's slow path out of line, one entry per operation | 3.6 % less code, the hot 30 unchanged |
| 1.4 | totk-pc-recomp 631d067 | cheaper exact forms of FP operations | 0.63 % less code, the hot 30 unchanged |
| 1.5 | totk-pc-recomp 39b38b9, e78d6dc (`recomp/gen.py` `plt_stubs`, `runtime/pltdirect.h`) | PLT stubs bound at lift time, a guarded direct tail call | each stub call 20 instructions instead of 14 plus `rt_dispatch`'s lookup |
| 1.6 | totk-pc-recomp 2b5b7b0 | a B.cond after its FCMP compares directly; TBL/TBX as PSHUFB | under 1 % of the code, the hot 30 unchanged |
| 1.7 | mkw-recomp f435b69, its FP part (`runtime/cpu/simd_fp.h`, `rt_fpcr_directed`) | no FPCR.RMode test per FP operation (no directed rounding mode set by its game) | the census here found no FPCR write that sets a directed mode either; 2.1 % less code, the hot 30 unchanged |

All seven on together: 11.6 % less code and 1.6 % less CPU time on the Tournament route (medians of five alternating
runs, 2026-12-10), inside the spread. Worth trying again where the CPU limits the frame rate (a Steam Deck or another
slower CPU).
