// The process entry: checks that this CPU has the instructions the build was compiled for, before any code compiled
// for them runs. This file alone is compiled for the baseline x86-64 (tools/build/build.py), whatever the variant.
// doc: docs/dev/reference/build.md#cpu-variants
#include <stdio.h>
#include <stdlib.h>

#include "cpucheck.h"

int mtf_main(int argc, char **argv);

#if defined(__x86_64__)
#include <cpuid.h>

static unsigned long long xgetbv0(void) {
    unsigned lo, hi;
    __asm__ volatile("xgetbv" : "=a"(lo), "=d"(hi) : "c"(0));
    return (unsigned long long)hi << 32 | lo;
}

// The x86-64 micro-architecture levels (psABI): v2 = CMPXCHG16B, LAHF/SAHF, POPCNT, SSE3, SSSE3, SSE4.1, SSE4.2;
// v3 = v2 + AVX, AVX2, BMI1, BMI2, F16C, FMA, LZCNT, MOVBE, OSXSAVE with the YMM state enabled by the OS.
int cpu_level(void) {
    unsigned a, b, c, d;
    if (!__get_cpuid(1, &a, &b, &c, &d)) return 1;
    unsigned c1 = c;
    int v2 = (c1 >> 0 & 1) && (c1 >> 9 & 1) && (c1 >> 13 & 1) && (c1 >> 19 & 1) && (c1 >> 20 & 1) && (c1 >> 23 & 1);
    if (!__get_cpuid(0x80000001, &a, &b, &c, &d)) return 1;
    unsigned e1 = c;
    v2 = v2 && (e1 & 1);
    if (!v2) return 1;
    int avx = (c1 >> 28 & 1) && (c1 >> 27 & 1) && (xgetbv0() & 6) == 6;
    int fma = c1 >> 12 & 1, movbe = c1 >> 22 & 1, f16c = c1 >> 29 & 1, lzcnt = e1 >> 5 & 1;
    if (!__get_cpuid_count(7, 0, &a, &b, &c, &d)) return 2;
    int avx2 = b >> 5 & 1, bmi1 = b >> 3 & 1, bmi2 = b >> 8 & 1;
    return avx && avx2 && fma && movbe && f16c && lzcnt && bmi1 && bmi2 ? 3 : 2;
}
#else
int cpu_level(void) { return 3; }   // not an x86-64 host: the variants do not apply
#endif

int cpu_build_level(void) { return MTF_CPU_LEVEL; }

#ifdef MTF_CPU_PROBE
// tools/build/build.py's probe: prints this PC's level, which picks the default variant
int main(void) {
    printf("%d\n", cpu_level());
    return 0;
}
#else
int main(int argc, char **argv) {
    int have = cpu_level();
    const char *test = getenv("MTF_TEST_CPU_LEVEL");   // the tests' way to see the refusal on a newer CPU
    if (test && *test >= '1' && *test <= '3' && *test - '0' < have) have = *test - '0';
    if (have < MTF_CPU_LEVEL) {
        fprintf(stderr, "mtf-recomp: this build (%s) needs an x86-64-v%d processor%s; this one is x86-64-v%d.\n",
                MTF_VARIANT, MTF_CPU_LEVEL, MTF_CPU_LEVEL == 3 ? " (AVX2, FMA, BMI1/2)" : " (SSE4.2, POPCNT)", have);
#ifdef _WIN32
#define NOAVX2_BIN "build/bin/noavx2/mtf-recomp.exe"
#else
#define NOAVX2_BIN "build/bin/linux-noavx2/mtf-recomp"
#endif
        if (have >= 2)
            fprintf(stderr, "Use the noavx2 build instead (" NOAVX2_BIN "; tools/build/build.py --variant noavx2).\n");
        else
            fprintf(stderr, "No build of mtf-recomp runs on it: the oldest variant (noavx2) needs x86-64-v2.\n");
        return 4;
    }
    return mtf_main(argc, argv);
}
#endif
