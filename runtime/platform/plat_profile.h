// The training build's profile (tools/build/build.py --pgo-train, which defines MTF_PGO_TRAIN), written as the process
// ends. doc: docs/dev/reference/build.md#the-profile
// clang's profile runtime writes its file from an atexit handler, and plat_exit ends the process without them
// (TerminateProcess, _exit), so plat_exit calls this first. In every other build it is empty. Both builds call it
// unconditionally: a profile fits a function only while its branches are the same (SavageWindRecomp's tools/pgo).
#pragma once
#include "platform.h"

#ifdef MTF_PGO_TRAIN
int __llvm_profile_write_file(void);   // compiler-rt; 0 when written

static void plat_profile_write(void) {
    static int writing;
    // a second thread that ends the process waits here: its exit would cut the file the first one is writing
    while (__atomic_exchange_n(&writing, 1, __ATOMIC_ACQ_REL)) plat_sleep_ns(1000000000ull);
    __llvm_profile_write_file();
}
#else
static inline void plat_profile_write(void) {}
#endif
