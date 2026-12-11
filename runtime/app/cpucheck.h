// The CPU level this program is built for, and the level of the CPU it runs on.
// doc: docs/dev/reference/build.md#the-cpu-level
#pragma once

#define MTF_CPU_LEVEL 3          // x86-64-v3, the one level (tools/cpu/toolchain.py MARCH; decision 0016)
#ifndef MTF_BUILD
#define MTF_BUILD "avx2"         // the build's name in its folders and logs: tools/build/build.py passes toolchain.BUILD
#endif

// 1, 2 or 3: the x86-64 micro-architecture level this CPU supports, lowered by MTF_TEST_CPU_LEVEL (tests only)
int cpu_level(void);
