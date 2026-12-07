// nv::: the graphics system's start (nv::InitializeGraphics and its allocators), overridden by name.
// doc: docs/dev/reference/vi.md#the-graphics-system
//
// What the console does: nv::SetGraphicsAllocator keeps the functions the NVN driver allocates its own memory with;
// nv::InitializeGraphics aborts when called twice, then asks nn::gs::sdk::CanBootWithRemoteMemory: when the system
// can, the graphics system boots with the system's own memory and the game's block is not checked (this game passes
// NULL, 0, so its console answers yes); when it cannot, the block must be non-null, at least 32 KiB and 4 KiB aligned,
// or the program aborts. Then nn::gs::sdk::BootGraphicsSystem (the graphics supervisor of appletOE). nv::InitCheck
// aborts when InitializeGraphics was never called. (sdk+0x575420 and sdk+0x575750 in 1.1.1.)
// What we do: the remote-memory answer (yes), the same aborts (a fatal naming the check); nothing is booted, the
// runtime is the driver (docs/decisions/0007-graphics-at-nvn2.md). The allocators are kept and never called: the
// driver's own allocations are host memory here, so the game's allocator sees fewer requests than on the console.
#include "overrides.h"

#include <string.h>

#include "abi.h"
#include "base/log.h"
#include "dispatch.h"

static struct { uint64_t alloc, free, realloc, user; int set; } g_alloc;
static struct { uint64_t mem, size; int done; } g_boot;

int ov_nv_booted(uint64_t *mem, uint64_t *size) {
    if (mem) *mem = g_boot.mem;
    if (size) *size = g_boot.size;
    return g_boot.done;
}

// void nv::SetGraphicsAllocator(AllocateFunction, FreeFunction, ReallocateFunction, void *user)
static void set_graphics_allocator(Cpu *c) {
    if (g_alloc.set || g_boot.done) rt_fatal("nv::SetGraphicsAllocator: called %s (the console aborts)", g_alloc.set ? "twice" : "after InitializeGraphics");
    if (!arg_x(c, 0) || !arg_x(c, 1) || !arg_x(c, 2)) rt_fatal("nv::SetGraphicsAllocator: a NULL function (the console aborts)");
    g_alloc.alloc = arg_x(c, 0), g_alloc.free = arg_x(c, 1), g_alloc.realloc = arg_x(c, 2), g_alloc.user = arg_x(c, 3);
    g_alloc.set = 1;
    rt_log("nv: graphics allocator %#llx/%#llx/%#llx kept (the runtime allocates the driver's memory itself)",
           (unsigned long long)g_alloc.alloc, (unsigned long long)g_alloc.free, (unsigned long long)g_alloc.realloc);
}

// void nv::InitializeGraphics(void *memory, size_t size)
static void initialize_graphics(Cpu *c) {
    uint64_t mem = arg_x(c, 0), size = arg_x(c, 1);
    if (g_boot.done) rt_fatal("nv::InitializeGraphics: called twice (the console aborts)");
    // nn::gs::sdk::CanBootWithRemoteMemory is yes: the block is not checked (see above)
    g_boot.mem = mem, g_boot.size = size, g_boot.done = 1;
    rt_log("nv: graphics system started (remote memory; the game's block %#llx, %#llx bytes); not booted: the runtime "
           "is the driver", (unsigned long long)mem, (unsigned long long)size);
}

// void nv::InitCheck(void)
static void init_check(Cpu *c) {
    (void)c;
    if (!g_boot.done) rt_fatal("nv::InitCheck: nv::InitializeGraphics was never called (the console aborts)");
}

#define WHY "the graphics system (gs, nvservices) is not emulated: the runtime is the NVN2 driver (decision 0007)"
const OvrEntry ov_nv_entries[] = {
    {"_ZN2nv20SetGraphicsAllocatorEPFPvmmS0_EPFvS0_S0_EPFS0_S0_mS0_ES0_", set_graphics_allocator, WHY, "test_gfx"},
    {"_ZN2nv18InitializeGraphicsEPvm", initialize_graphics, WHY, "test_gfx"},
    {"_ZN2nv9InitCheckEv", init_check, WHY, "test_gfx"},
};
const int ov_nv_count = (int)(sizeof ov_nv_entries / sizeof *ov_nv_entries);
