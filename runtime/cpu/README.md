# runtime/cpu

What the generated C (`recomp/gen.py`) includes. Guest addresses are host addresses; memory is accessed through
unaligned, may-alias pointers. The memory-order rules these helpers keep are in
[docs/dev/reference/lifter.md](../../docs/dev/reference/lifter.md#memory-order).

| File | What it does |
|---|---|
| `cpu.h` | The `Cpu` struct (offsets fixed by asserts), the runtime entry points the C calls (`rt_dispatch`, `rt_svc`, `rt_udf`, `rt_spin_gate`...), memory access, exclusives and ordered accesses, LSE min/max loops, flag helpers, the tick rate. |
| `dispatch.h`, `dispatch.c` | (phase 3) The address -> host function tables (one per range of adjacent modules), `rt_dispatch`, the fatal-error and symbolizer hooks (`docs/dev/reference/loader.md#dispatch`). |
| `hostfn.h`, `hostfn.c` | (phase 3) Host functions at synthetic guest addresses in the `hostfn` window; `rt_call` from host into guest code. |
| `sjlj.h`, `sjlj.c` | (phase 3) Guest `setjmp`/`longjmp` through the host's `__builtin_setjmp` (`threads.md#leaving-guest-code`). |
| `fnprof.h`, `fnprof.c` | (phase 3) The function-entry profiler behind `--fnprof` (`FN_ENTER` in the generated C). |
| `abi.h` | Argument and result access for host functions, as a guest caller lays them out (`docs/dev/reference/loader.md#host-functions`). |
| `simd.h` | FP / AdvSIMD / crypto / CRC32 helpers with the Arm pseudocode's semantics (NaNs, FPCR rounding, flush-to-zero, default NaN). |
| `simd_fp.h` | The FP helpers of one precision, included twice by `simd.h`. |

State: `cpu.h` holds no global state of its own except the declarations `g_fnprof` (defined in `fnprof.c`) and
`rt_patch_on` (defined in `core/boot/game_glue.c`, or `game_none.c` in the no-game build).
