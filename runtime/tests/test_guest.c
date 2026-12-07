// The synthetic guest program (tools/build/synth_guest.py): AArch64 code lifted by recomp/gen.py, run on the kernel
// from host code: SVCs from lifted code, a thread it starts, an event across threads, TLS, a direct and an indirect
// call, a guest return into host code. doc: docs/dev/reference/kernel.md#self-tests
#include "hostfn.h"
#include "selftest.h"

extern const uint64_t synth_main;

// offsets of the results block: tools/build/synth_guest.py RESULTS
enum { R_EVENT = 0, R_STACK = 8, R_CREATE = 16, R_WRITE = 24, R_START = 32, R_WAIT = 48, R_CHILD = 56, R_MAIN_TLS = 64,
       R_DOUBLE = 72, R_CHILD_TLS = 80 };

static uint64_t at(uint64_t block, int off) { return *(uint64_t *)(uintptr_t)(block + (uint64_t)off); }

static void t_guest(Cpu *c) {
    uint64_t block = st_alloc(0x1000);
    *(uint64_t *)(uintptr_t)(block + R_STACK) = st_alloc(0x10000) + 0x10000;
    uint64_t sp = c->sp;
    c->sp = st_alloc(0x10000) + 0x10000;
    rt_call(c, synth_main, 1, block);
    c->sp = sp;
    CHECK_EQ(at(block, R_EVENT) & 0xffffffff, 0);
    CHECK_EQ(at(block, R_CREATE) & 0xffffffff, 0);
    CHECK_EQ(at(block, R_START) & 0xffffffff, 0);
    CHECK_EQ(at(block, R_WAIT) & 0xffffffff, 0);
    CHECK_EQ(at(block, R_CHILD), 0x1234);
    CHECK_EQ(at(block, R_MAIN_TLS), c->tpidrro);
    CHECK(at(block, R_CHILD_TLS) && at(block, R_CHILD_TLS) != c->tpidrro);
    CHECK_EQ(at(block, R_DOUBLE), 40);
}

const SelfTest st_guest[] = {
    {"synthetic-guest", NULL, t_guest},
    {NULL, NULL, NULL},
};
