# 0016. One CPU level: x86-64-v3 (the `noavx2` variant removed)

Status: accepted (2026-12-11, the owner's decision, during stage I1 of the installer plan). Replaces the two CPU
variants the build had since phase 3 (`build.md#the-cpu-level`). No change to ARCHITECTURE.md's rules.

## Question

The build made the runtime and the game's C in two variants, as mkw-recomp does: `avx2` (`-march=x86-64-v3`) and
`noavx2` (`-march=x86-64-v2`, with a software `fma` in `runtime/cpu/fma.c` so both gave the same floating-point
results). The installer plan (plano-26) then needs, per variant, a runtime library, a link step on the player's PC and
a check in the gate, on Windows and on Linux: four targets. Is the second variant worth that?

## Options weighed

1. **Keep both.** Every PC from 2008 (Intel) or 2011 (AMD) runs the game. Cost: two builds of everything (the gate's
   self-tests, compile checks and link checks twice; two runtime kits, two libvpx builds per system), a software `fma`
   to keep bit-identical, a launcher that picks a variant and messages that name the other one. The game on a
   processor without AVX2 is also the slowest case the project would have to keep playable.
2. **One level, x86-64-v3, as Longshot.** Processors from 2013 (Intel Core, Haswell) and 2015 (AMD Excavator; every
   Ryzen) run it; older ones, and the later Pentium, Celeron and Atom models without AVX2, do not.

The owner chose 2 (2026-12-11): "one level, x86-64-v3, as Longshot; CPUs without AVX2 are not supported".

## Choice, in short

- `tools/build/build.py` builds one program per system, `-march=x86-64-v3`; `--variant` is gone (its callers: the gate,
  the docs). The output keeps the folder names it had (`build/bin/avx2/`, `build/obj/<target>-avx2[-nogame]/`,
  `build/lib/<target>-avx2[-nogame]/`, `build/deps/<target>-avx2/`), so a checkout's builds and the launcher's paths
  stay where they were; `tools/cpu/toolchain.py` `BUILD` is the one owner of that name and of `MARCH`.
- `runtime/cpu/fma.c` is removed: on x86-64-v3 clang emits `vfmadd`, the file was empty there.
- The start-up check (`runtime/app/cpucheck.c`) stays: a processor below x86-64-v3 is told which instructions it lacks
  and that no build runs on it (exit 4), before any x86-64-v3 code runs.
- The launcher has no variant to choose: a processor below x86-64-v3 is told so plainly (`launcher.cpu.too-old`).
- The gate runs each step once (one build, one set of self-tests, one link check, one compile check).
- A checkout no longer writes `build/bin/noavx2/`, `build/obj/*-noavx2*/`, `build/lib/*-noavx2*/` or
  `build/deps/*-noavx2/`; those left from earlier builds are not read and can be deleted.

## What was measured

On the development PC (i9-11900K, 16 logical processors, Windows 11, 2026-12-11; `build.md#measurements`): the whole
gate took 136 s with both variants and 101 s with one, every step passing. The game booted to the same point as before
(`--timeout 20`: both modules linked, 49,498 and 60,959 lifted functions, 102 distinct IPC commands, the title movie's
VP9 decoder started). The x86-64-v3 runtime library lost only the empty object of `fma.c` (154 bytes). On Linux (WSL
Ubuntu 24.04) the one-level runtime built, its self-tests ran as before (183, `mem-account` failing as it did before
this change) and the link check passed.

## Revisit when

A player's report shows a processor without AVX2 that should play, and the owner wants it supported: the variant
would come back as a second `-march` with its own kit, not as a run-time switch.
