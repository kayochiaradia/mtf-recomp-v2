// The runtime's self-tests (mtf-recomp --selftest): the kernel, memory, IPC and the CPU layer, without the game.
// They run as guest threads of a synthetic process and call the SVCs the way lifted code does.
// doc: docs/dev/reference/kernel.md#self-tests
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "cpu.h"
#include "ipc/ipc.h"

extern int st_failures, st_checks;
void st_fail(const char *file, int line, const char *what, uint64_t a, uint64_t b);
#define CHECK(cond)                                                                                                    \
    do {                                                                                                               \
        st_checks++;                                                                                                   \
        if (!(cond)) st_fail(__FILE__, __LINE__, #cond, 0, 0);                                                         \
    } while (0)
#define CHECK_EQ(a, b)                                                                                                 \
    do {                                                                                                               \
        uint64_t va_ = (uint64_t)(a), vb_ = (uint64_t)(b);                                                             \
        st_checks++;                                                                                                   \
        if (va_ != vb_) st_fail(__FILE__, __LINE__, #a " == " #b, va_, vb_);                                           \
    } while (0)

// Calls SVC imm with n (up to 8) arguments in x0..x7, as lifted code does; returns x0 (the result):
// st_svc(c, imm, n, arg...). Every argument is converted to uint64_t here: a plain int passed through `...` would
// leave the upper half of its register undefined on Linux (the System V ABI), which once turned a timeout of 0 into
// one of 35 hours there.
#define st_svc(c, imm, ...) st_svc_args((c), (imm), (const uint64_t[]){__VA_ARGS__})
uint64_t st_svc_args(Cpu *c, uint32_t imm, const uint64_t *n_then_args);
// Guest memory for a test: from the heap the self-tests set up (bump allocation, page aligned, zeroed).
uint64_t st_alloc(uint64_t size);
// A guest thread running fn (a host function registered as guest code) with argument arg, on the given core.
uint32_t st_thread(Cpu *c, GuestFn fn, uint64_t arg, int prio, int core);
// Registers a host function as guest code (only while the self-tests are being set up).
uint64_t st_guest_fn(const char *name, GuestFn fn);
// Runs command cmd of an IPC object with a request built by the test (no message encoding); returns the result.
uint32_t st_call(IpcObject *o, uint32_t cmd, const IpcRequest *rq, IpcResponse *rs);
// A GPU test can skip when the device probe says why.
int st_vk_skipped(const char *test);
// <exe dir>/selftest-<name> into out, removed when it was there (each run starts empty); 1 on success.
int st_folder(const char *name, char *out, size_t cap);
// The golden pictures (test_ui.c): the project's font set for a drawing; then the drawing `now` (w x h RGB, or NULL
// when it failed) against the PNG at `rel` in the project, within the tolerance written there.
void st_golden_fonts(void);
void st_golden_check(const char *name, const uint8_t *now, uint32_t w, uint32_t h, const char *rel);

// A synthetic NTAG215 image for the amiibo tests (test_amiibo.c): UID 04 a1 b2 c3 d4 e5 <seed>, the usual capability
// container and the given model block; not a real figure.
void st_amiibo_dump(uint8_t *d, size_t size, uint8_t seed, uint16_t character, uint8_t variant, uint8_t type,
                    uint16_t number, uint8_t series);

typedef struct {
    const char *name;
    void (*setup)(void);   // before the dispatch table is built: register guest functions
    void (*run)(Cpu *c);   // on the main guest thread
} SelfTest;
