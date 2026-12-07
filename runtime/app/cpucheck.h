// The CPU variant this binary was built for, and the level of the CPU it runs on. doc: docs/dev/reference/build.md#cpu-variants
#pragma once

#ifndef MTF_CPU_LEVEL
#define MTF_CPU_LEVEL 3          // tools/build/build.py passes 3 (avx2) or 2 (noavx2)
#endif
#ifndef MTF_VARIANT
#define MTF_VARIANT "avx2"
#endif

int cpu_level(void);         // 1, 2 or 3: the x86-64 micro-architecture level the CPU supports
int cpu_build_level(void);   // MTF_CPU_LEVEL
