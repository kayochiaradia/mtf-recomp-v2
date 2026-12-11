// The process entry: checks that this CPU has the instructions the build was compiled for (x86-64-v3), before any
// code compiled for them runs. This file alone is compiled for the baseline x86-64 (tools/build/build.py).
// doc: docs/dev/reference/build.md#the-cpu-level
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cpucheck.h"

int mtf_main(int argc, char **argv);

// The x86-64 micro-architecture levels (psABI): v2 = CMPXCHG16B, LAHF/SAHF, POPCNT, SSE3, SSSE3, SSE4.1, SSE4.2;
// v3 = v2 + AVX, AVX2, BMI1, BMI2, F16C, FMA, LZCNT, MOVBE, OSXSAVE with the YMM state enabled by the OS.
typedef struct {
    const char *name;
    int level;   // the level that brings it
} Feature;

static const Feature FEATURES[] = {
    {"SSE3", 2},  {"SSSE3", 2}, {"SSE4.1", 2}, {"SSE4.2", 2}, {"POPCNT", 2}, {"CMPXCHG16B", 2}, {"LAHF/SAHF", 2},
    {"AVX (with the operating system's YMM state)", 3}, {"AVX2", 3}, {"BMI1", 3}, {"BMI2", 3}, {"F16C", 3},
    {"FMA", 3}, {"LZCNT", 3}, {"MOVBE", 3},
};
#define NFEATURES (int)(sizeof FEATURES / sizeof *FEATURES)

#if defined(__x86_64__)
#include <cpuid.h>

static unsigned long long xgetbv0(void) {
    unsigned lo, hi;
    __asm__ volatile("xgetbv" : "=a"(lo), "=d"(hi) : "c"(0));
    return (unsigned long long)hi << 32 | lo;
}

// Bit i set: this CPU has FEATURES[i].
static unsigned have_features(void) {
    unsigned a, b, c, d, c1 = 0, e1 = 0, b7 = 0;
    if (__get_cpuid(1, &a, &b, &c, &d)) c1 = c;
    if (__get_cpuid(0x80000001, &a, &b, &c, &d)) e1 = c;
    if (__get_cpuid_count(7, 0, &a, &b, &c, &d)) b7 = b;
    int osymm = (c1 >> 27 & 1) && (xgetbv0() & 6) == 6;   // OSXSAVE, then the XMM and YMM state enabled
    const int bits[NFEATURES] = {
        c1 >> 0 & 1,  c1 >> 9 & 1, c1 >> 19 & 1, c1 >> 20 & 1, c1 >> 23 & 1, c1 >> 13 & 1, e1 & 1,
        (c1 >> 28 & 1) && osymm, b7 >> 5 & 1, b7 >> 3 & 1, b7 >> 8 & 1, c1 >> 29 & 1,
        c1 >> 12 & 1, e1 >> 5 & 1, c1 >> 22 & 1,
    };
    unsigned have = 0;
    for (int i = 0; i < NFEATURES; i++) have |= (unsigned)(bits[i] != 0) << i;
    return have;
}
#else
static unsigned have_features(void) { return ~0u; }   // not an x86-64 host: the level does not apply
#endif

// What this CPU has, lowered by MTF_TEST_CPU_LEVEL (1 to 3, the first character; only ever lower): the tests' way to
// see the refusal on a newer CPU.
static unsigned features(void) {
    unsigned have = have_features();
    const char *test = getenv("MTF_TEST_CPU_LEVEL");
    if (test && *test >= '1' && *test <= '3')
        for (int i = 0; i < NFEATURES; i++)
            if (FEATURES[i].level > *test - '0') have &= ~(1u << i);
    return have;
}

int cpu_level(void) {
    unsigned have = features();
    int level = 3;
    for (int i = 0; i < NFEATURES; i++)
        if (!(have >> i & 1) && FEATURES[i].level <= level) level = FEATURES[i].level - 1;
    return level;
}

int main(int argc, char **argv) {
    unsigned have = features();
    char missing[400] = "";
    for (int i = 0; i < NFEATURES; i++) {
        if (have >> i & 1) continue;
        size_t n = strlen(missing);
        snprintf(missing + n, sizeof missing - n, "%s%s", n ? ", " : "", FEATURES[i].name);
    }
    if (missing[0]) {   // the last line is the one the launcher shows (launcher/core/src/output.rs)
        fprintf(stderr, "mtf-recomp: this processor cannot run mtf-recomp, which is built for x86-64-v3 processors "
                        "only (Intel Core from 2013, AMD from 2015, every Ryzen; some later Pentium, Celeron and Atom "
                        "models are not): no build of it runs on older ones. Play on a PC with such a processor.\n");
        fprintf(stderr, "This processor lacks %s.\n", missing);
        return 4;
    }
    return mtf_main(argc, argv);
}
