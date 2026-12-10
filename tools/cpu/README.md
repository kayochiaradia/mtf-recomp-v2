# tools/cpu

Checks of the lifter (phase 2). What each measures and the numbers on 1.1.1:
[docs/dev/reference/lifter.md](../../docs/dev/reference/lifter.md#how-to-test-it).

| File | What it does |
|---|---|
| `lift_coverage.py` | Per module: functions found, words lifted by class, unhandled words, and whether a path reaches each trap or unhandled word, with evidence. Fails above `--max-unhandled` (default 0). |
| `lift_diff.py` | Differential test: random cases per instruction class through the whole generator, compiled with clang, compared with Unicorn (or the Arm pseudocode where Unicorn is wrong). `uv run --with unicorn python tools/cpu/lift_diff.py` |
| `compile_check.py` | Compiles generated chunks into objects with the generated-code flags; counts warnings and errors. `--variant avx2\|noavx2\|both` (the gate: both; objects in `<out>/<variant>`). |
| `spin_waits.py` | Finds the loops only another thread can end and writes them as `spin` lines of the patch table. |
| `insn_class.py` | The class of an instruction word, from one table of mask/value rows. |
| `modules_cli.py` | The `--exefs` / `--module` options and module loading shared by `lift_coverage.py` and `spin_waits.py`. |
| `toolchain.py` | Where clang is (`MTF_CLANG`, `PATH`, `build/toolchain/`) and the flags generated C is compiled with; `VARIANTS` (`avx2` x86-64-v3, `noavx2` x86-64-v2), `gen_flags(variant)`, `FMA_C`; the code options of the generated code (`CODE_OPTS`, `code_opts`, `opt_flags`, `opt_defines`: `docs/dev/reference/build.md#code-options`). |
