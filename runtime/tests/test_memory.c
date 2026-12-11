// Self-tests of the memory SVCs: heap, permissions, map / unmap (a stack move), QueryMemory, GetInfo's memory ids.
// doc: docs/dev/reference/memory.md#how-to-test-it
#include <stdio.h>
#include <string.h>

#include "base/cfg.h"
#include "base/result.h"
#include "kernel/kernel.h"
#include "memory/mem.h"
#include "selftest.h"

static MemInfo query(Cpu *c, uint64_t addr) {
    uint64_t out = st_alloc(0x1000);
    MemInfo mi;
    CHECK_EQ(st_svc(c, 0x06, 3, out, (uint64_t)0, addr), 0);
    memcpy(&mi, (void *)(uintptr_t)out, sizeof mi);
    return mi;
}

static uint64_t info(Cpu *c, uint32_t id) {
    CHECK_EQ(st_svc(c, 0x29, 4, (uint64_t)0, (uint64_t)id, (uint64_t)0xFFFF8001, (uint64_t)0), 0);   // current process
    return c->x[1];
}

static void t_heap_query(Cpu *c) {
    MemRange heap = mem_region("heap");
    // the self-tests' heap: Normal, read-write, where GetInfo says the heap region is
    MemInfo mi = query(c, heap.base);
    CHECK_EQ(mi.base, heap.base);
    CHECK_EQ(mi.state, MEM_NORMAL);
    CHECK_EQ(mi.perm, MEM_PERM_RW);
    CHECK(mi.size >= 64ull << 20);
    CHECK_EQ(info(c, 4), heap.base);
    CHECK_EQ(info(c, 5), heap.size);
    CHECK_EQ(info(c, 2), mem_region("alias").base);
    CHECK_EQ(info(c, 14), mem_region("stack").base);
    CHECK(info(c, 6) > info(c, 7));   // total memory above what is used
    // past the heap's end: free
    mi = query(c, heap.base + (64ull << 20));
    CHECK_EQ(mi.state, MEM_FREE);
    CHECK_EQ(mi.perm, MEM_PERM_NONE);
    // the code of the synthetic module: Code, read-execute
    mi = query(c, 0x6F00000000ull);
    CHECK_EQ(mi.state, MEM_CODE);
    CHECK_EQ(mi.perm, MEM_PERM_RX);
    // an address the guest cannot have: the end of the space
    CHECK_EQ(st_svc(c, 0x01, 2, (uint64_t)0, (uint64_t)0x1001), R_INVALID_SIZE);   // heap size not 2 MiB-aligned
}

// svcSetMemoryPermission on a module's data pages (the synthetic module: its second page on is data).
static void t_permission(Cpu *c) {
    uint64_t a = 0x6F00000000ull + 0x2000;
    CHECK_EQ(st_svc(c, 0x02, 3, a, (uint64_t)0x1000, (uint64_t)MEM_PERM_R), 0);
    MemInfo mi = query(c, a);
    CHECK_EQ(mi.perm, MEM_PERM_R);
    CHECK_EQ(mi.base, a);
    CHECK_EQ(mi.size, 0x1000);
    CHECK_EQ(mi.state, MEM_CODEDATA);
    CHECK_EQ(st_svc(c, 0x02, 3, a, (uint64_t)0x1000, (uint64_t)MEM_PERM_RW), 0);
    CHECK_EQ(query(c, a).perm, MEM_PERM_RW);
    *(volatile uint8_t *)(uintptr_t)a = 1;   // writable again
    CHECK_EQ(st_svc(c, 0x02, 3, a, (uint64_t)0x1000, (uint64_t)MEM_PERM_RX), R_INVALID_NEW_PERMISSION);
    CHECK_EQ(st_svc(c, 0x02, 3, a + 1, (uint64_t)0x1000, (uint64_t)MEM_PERM_R), R_INVALID_ADDRESS);
    CHECK_EQ(st_svc(c, 0x02, 3, 0x6F00000000ull, (uint64_t)0x1000, (uint64_t)MEM_PERM_R), R_INVALID_CURRENT_MEMORY);
    // the permission lock (svcSetMemoryAttribute) keeps it from changing
    CHECK_EQ(st_svc(c, 0x03, 4, a, (uint64_t)0x1000, (uint64_t)MEM_ATTR_PERMISSION_LOCKED,
                    (uint64_t)MEM_ATTR_PERMISSION_LOCKED), 0);
    CHECK_EQ(st_svc(c, 0x02, 3, a, (uint64_t)0x1000, (uint64_t)MEM_PERM_R), R_INVALID_CURRENT_MEMORY);
}

// svcMapMemory: the SDK's thread stacks are heap pages moved into the stack region.
static void t_map_stack(Cpu *c) {
    uint64_t src = st_alloc(0x4000);
    memset((void *)(uintptr_t)src, 0x5a, 0x4000);
    MemRange st = mem_region("stack");
    uint64_t dst = st.base + 0x100000;
    CHECK_EQ(st_svc(c, 0x04, 3, dst, src, (uint64_t)0x4000), 0);
    MemInfo d = query(c, dst), s = query(c, src);
    CHECK_EQ(d.state, MEM_STACK);
    CHECK_EQ(d.perm, MEM_PERM_RW);
    CHECK_EQ(s.attr & MEM_ATTR_LOCKED, MEM_ATTR_LOCKED);
    CHECK_EQ(s.perm, MEM_PERM_NONE);
    CHECK_EQ(*(uint8_t *)(uintptr_t)(dst + 0x3fff), 0x5a);   // the contents moved with the pages
    *(uint8_t *)(uintptr_t)dst = 0x11;
    CHECK_EQ(st_svc(c, 0x04, 3, dst, src, (uint64_t)0x4000), R_INVALID_CURRENT_MEMORY);   // already mapped
    CHECK_EQ(st_svc(c, 0x05, 3, dst, src, (uint64_t)0x4000), 0);
    CHECK_EQ(query(c, dst).state, MEM_FREE);
    CHECK_EQ(query(c, src).perm, MEM_PERM_RW);
    CHECK_EQ(*(uint8_t *)(uintptr_t)src, 0x11);   // back where it came from, with the write
}

// svcMapMemory from a module's data: the SDK's static thread stacks (a .bss array; nn::oe's GPU error handler thread)
// move that way. Horizon accepts any source whose state can alias (CodeData can), read-write, no attributes.
static void t_map_from_data(Cpu *c) {
    uint64_t src = 0x6F00000000ull + 0x8000, dst = mem_region("stack").base + 0x200000;
    memset((void *)(uintptr_t)src, 0x33, 0x2000);
    CHECK_EQ(st_svc(c, 0x04, 3, dst, src, (uint64_t)0x2000), 0);
    MemInfo s = query(c, src);
    CHECK_EQ(s.state, MEM_CODEDATA);
    CHECK_EQ(s.perm, MEM_PERM_NONE);
    CHECK_EQ(s.attr & MEM_ATTR_LOCKED, MEM_ATTR_LOCKED);
    CHECK_EQ(query(c, dst).state, MEM_STACK);
    CHECK_EQ(*(uint8_t *)(uintptr_t)(dst + 0x1fff), 0x33);
    // the source is locked while mapped: its permission cannot change
    CHECK_EQ(st_svc(c, 0x02, 3, src, (uint64_t)0x1000, (uint64_t)MEM_PERM_R), R_INVALID_CURRENT_MEMORY);
    *(uint8_t *)(uintptr_t)dst = 0x44;
    CHECK_EQ(st_svc(c, 0x05, 3, dst, src, (uint64_t)0x2000), 0);
    s = query(c, src);
    CHECK_EQ(s.perm, MEM_PERM_RW);
    CHECK_EQ(s.attr & MEM_ATTR_LOCKED, 0);
    CHECK_EQ(*(uint8_t *)(uintptr_t)src, 0x44);
    // a read-only data page is no source
    CHECK_EQ(st_svc(c, 0x02, 3, src, (uint64_t)0x1000, (uint64_t)MEM_PERM_R), 0);
    CHECK_EQ(st_svc(c, 0x04, 3, dst, src, (uint64_t)0x1000), R_INVALID_CURRENT_MEMORY);
    CHECK_EQ(st_svc(c, 0x02, 3, src, (uint64_t)0x1000, (uint64_t)MEM_PERM_RW), 0);
    // code is no source either
    CHECK_EQ(st_svc(c, 0x04, 3, dst, (uint64_t)0x6F00000000ull, (uint64_t)0x1000), R_INVALID_CURRENT_MEMORY);
}

// svcMapSharedMemory / svcUnmapSharedMemory: the time service's clock page is one (runtime/sdk/services/time.c).
static void t_shared_memory(Cpu *c) {
    KObject *o = kern_shmem_new(0x2000, MEM_PERM_R);
    uint32_t h;
    CHECK_EQ(kern_handle_add(o, &h), 0);
    kern_obj_unref(o);   // the handle holds it now
    uint8_t first[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
    kern_shmem_write(o, 0x1000, first, sizeof first);
    uint64_t a = mem_region("stack").base + 0x400000, b = a + 0x10000;
    CHECK_EQ(st_svc(c, 0x13, 4, (uint64_t)h, a, (uint64_t)0x2000, (uint64_t)MEM_PERM_R), 0);
    MemInfo mi = query(c, a);
    CHECK_EQ(mi.state, MEM_SHARED);
    CHECK_EQ(mi.perm, MEM_PERM_R);
    CHECK_EQ(mi.base, a);
    CHECK_EQ(mi.size, 0x2000);
    CHECK(!memcmp((void *)(uintptr_t)(a + 0x1000), first, sizeof first));   // what was written before the map
    CHECK_EQ(st_svc(c, 0x13, 4, (uint64_t)h, b, (uint64_t)0x2000, (uint64_t)MEM_PERM_R), 0);   // a second view
    uint32_t v = 0xC0FFEE;
    kern_shmem_write(o, 0x10, &v, 4);   // the owner's write reaches every view
    CHECK_EQ(*(uint32_t *)(uintptr_t)(a + 0x10), 0xC0FFEE);
    CHECK_EQ(*(uint32_t *)(uintptr_t)(b + 0x10), 0xC0FFEE);
    uint64_t c2 = b + 0x10000;
    CHECK_EQ(st_svc(c, 0x13, 4, (uint64_t)h, c2, (uint64_t)0x2000, (uint64_t)MEM_PERM_RW), R_INVALID_NEW_PERMISSION);
    CHECK_EQ(st_svc(c, 0x13, 4, (uint64_t)h, c2, (uint64_t)0x1000, (uint64_t)MEM_PERM_R), R_INVALID_SIZE);
    CHECK_EQ(st_svc(c, 0x13, 4, (uint64_t)h, c2 + 1, (uint64_t)0x2000, (uint64_t)MEM_PERM_R), R_INVALID_ADDRESS);
    CHECK_EQ(st_svc(c, 0x13, 4, (uint64_t)h, a, (uint64_t)0x2000, (uint64_t)MEM_PERM_R), R_INVALID_CURRENT_MEMORY);
    CHECK_EQ(st_svc(c, 0x13, 4, (uint64_t)h, mem_region("heap").base, (uint64_t)0x2000, (uint64_t)MEM_PERM_R),
             R_INVALID_MEMORY_REGION);
    CHECK_EQ(st_svc(c, 0x13, 4, (uint64_t)0x1234, c2, (uint64_t)0x2000, (uint64_t)MEM_PERM_R), R_INVALID_HANDLE);
    CHECK_EQ(st_svc(c, 0x14, 3, (uint64_t)h, a, (uint64_t)0x1000), R_INVALID_SIZE);   // not the whole object
    CHECK_EQ(st_svc(c, 0x14, 3, (uint64_t)h, c2, (uint64_t)0x2000), R_INVALID_CURRENT_MEMORY);   // no view there
    CHECK_EQ(st_svc(c, 0x14, 3, (uint64_t)h, a, (uint64_t)0x2000), 0);
    CHECK_EQ(st_svc(c, 0x14, 3, (uint64_t)h, b, (uint64_t)0x2000), 0);
    CHECK_EQ(query(c, a).state, MEM_FREE);
    CHECK_EQ(query(c, b).state, MEM_FREE);
    CHECK_EQ(st_svc(c, 0x16, 1, (uint64_t)h), 0);
}

// svcMapPhysicalMemory / svcUnmapPhysicalMemory: the SDK's allocator grows into the alias region this way (21 calls
// on the boot). Pages count as used memory from the map on, and are committed on first touch.
static void t_physical(Cpu *c) {
    MemRange al = mem_region("alias");
    uint64_t a = al.base + 0x10000000, n = 0x200000;
    uint64_t used = info(c, 7);
    CHECK_EQ(st_svc(c, 0x2C, 2, a, n), 0);
    CHECK_EQ(info(c, 7), used + n);
    MemInfo mi = query(c, a);
    CHECK_EQ(mi.state, MEM_NORMAL);
    CHECK_EQ(mi.perm, MEM_PERM_RW);
    *(volatile uint64_t *)(uintptr_t)a = 0x1122334455667788ull;   // committed on first touch
    *(volatile uint8_t *)(uintptr_t)(a + n - 1) = 0x99;
    CHECK_EQ(*(uint64_t *)(uintptr_t)a, 0x1122334455667788ull);
    CHECK_EQ(st_svc(c, 0x2C, 2, a, n), 0);   // mapping mapped pages again changes nothing
    CHECK_EQ(info(c, 7), used + n);
    CHECK_EQ(*(uint8_t *)(uintptr_t)(a + n - 1), 0x99);
    CHECK_EQ(st_svc(c, 0x2C, 2, a + 1, n), R_INVALID_ADDRESS);
    CHECK_EQ(st_svc(c, 0x2C, 2, a, (uint64_t)0), R_INVALID_SIZE);
    CHECK_EQ(st_svc(c, 0x2C, 2, mem_region("heap").base, n), R_INVALID_MEMORY_REGION);
    CHECK_EQ(st_svc(c, 0x2D, 2, a, n), 0);
    CHECK_EQ(info(c, 7), used);
    CHECK_EQ(query(c, a).state, MEM_FREE);
    CHECK_EQ(st_svc(c, 0x2C, 2, a, (uint64_t)0x1000), 0);   // mapped again: zeroed, as fresh pages are
    CHECK_EQ(*(uint64_t *)(uintptr_t)a, 0);
    CHECK_EQ(st_svc(c, 0x2D, 2, a, (uint64_t)0x1000), 0);
}

// mem_guest_ok answers the same with --mem-check books and fast: the heap and past its end, a chunk the heap grows
// by and gives back, alias pages mapped, unmapped one by one and mapped again (the fast check must not answer from
// what it saw before), a moved stack's source, transfer memory, a module's text, data and data lent as a stack.
// doc: docs/dev/reference/memory.md#the-fast-check
static void guest_ok_cases(Cpu *c) {
    MemRange heap = mem_region("heap"), al = mem_region("alias");
    uint64_t hs = query(c, heap.base).size;
    CHECK(mem_guest_ok(heap.base, 4, 1));
    CHECK(mem_guest_ok(heap.base + hs - 4, 4, 1));
    CHECK(!mem_guest_ok(heap.base + hs - 4, 8, 0));   // runs past the heap's end
    CHECK(!mem_guest_ok(heap.base + hs, 4, 0));
    CHECK_EQ(st_svc(c, 0x01, 2, (uint64_t)0, hs + (2ull << 20)), 0);   // a chunk more: checked, committed, written
    CHECK(mem_guest_ok(heap.base + hs, 0x1000, 1));
    *(volatile uint32_t *)(uintptr_t)(heap.base + hs + 0x10) = 7;
    CHECK_EQ(st_svc(c, 0x01, 2, (uint64_t)0, hs), 0);   // given back: no longer guest memory
    CHECK(!mem_guest_ok(heap.base + hs + 0x10, 4, 0));
    uint64_t a = al.base + 0x20000000, n = 0x200000;
    CHECK(!mem_guest_ok(a, 4, 0));
    CHECK_EQ(st_svc(c, 0x2C, 2, a, n), 0);
    CHECK(mem_guest_ok(a + 0x1000, 8, 1));
    CHECK(mem_guest_ok(a, n, 1));
    CHECK(!mem_guest_ok(a + n - 4, 8, 0));   // runs past the mapping
    *(volatile uint32_t *)(uintptr_t)(a + 0x1000) = 0x55;
    CHECK_EQ(st_svc(c, 0x2D, 2, a + 0x1000, (uint64_t)0x1000), 0);   // one page of the checked chunk unmapped
    CHECK(!mem_guest_ok(a + 0x1000, 4, 0));
    CHECK(!mem_guest_ok(a, 0x2000, 0));
    CHECK(mem_guest_ok(a, 4, 1));
    CHECK(mem_guest_ok(a + 0x2000, 4, 1));
    CHECK_EQ(st_svc(c, 0x2C, 2, a + 0x1000, (uint64_t)0x1000), 0);   // mapped again: fresh, zeroed pages
    CHECK(mem_guest_ok(a + 0x1000, 4, 1));
    CHECK_EQ(*(volatile uint32_t *)(uintptr_t)(a + 0x1000), 0);
    CHECK_EQ(st_svc(c, 0x2D, 2, a, n), 0);
    CHECK(!mem_guest_ok(a, 4, 0));
    CHECK(!mem_guest_ok(a + n - 0x1000, 4, 0));
    uint64_t src = st_alloc(0x4000), dst = mem_region("stack").base + 0x300000;
    CHECK_EQ(st_svc(c, 0x04, 3, dst, src, (uint64_t)0x4000), 0);   // a moved stack's source: Locked, no permission
    CHECK(!mem_guest_ok(src + 0x2000, 4, 0));
    CHECK(!mem_guest_ok(src - 4, 8, 0));
    CHECK(mem_guest_ok(src - 4, 4, 1));   // the page before it is not lent
    CHECK(mem_guest_ok(dst, 4, 1));
    CHECK_EQ(st_svc(c, 0x05, 3, dst, src, (uint64_t)0x4000), 0);
    CHECK(mem_guest_ok(src + 0x2000, 4, 1));
    uint64_t tm = st_alloc(0x2000);
    CHECK_EQ(mem_transfer_lock(tm, 0x2000, MEM_PERM_NONE), 0);   // transfer memory: the owner's pages locked
    CHECK(!mem_guest_ok(tm + 0x1000, 4, 0));
    mem_transfer_unlock(tm, 0x2000);
    CHECK(mem_guest_ok(tm + 0x1000, 4, 1));
    uint64_t mod = 0x6F00000000ull;   // the synthetic module: text (read-execute), then data
    CHECK(mem_guest_ok(mod, 4, 0));
    CHECK(!mem_guest_ok(mod, 4, 1));
    CHECK(mem_guest_ok(mod + 0x8000, 4, 1));
    CHECK_EQ(st_svc(c, 0x04, 3, dst, mod + 0x8000, (uint64_t)0x2000), 0);   // data lent as a stack
    CHECK(!mem_guest_ok(mod + 0x9000, 4, 0));
    CHECK(mem_guest_ok(mod + 0xA000, 4, 1));
    CHECK_EQ(st_svc(c, 0x05, 3, dst, mod + 0x8000, (uint64_t)0x2000), 0);
    CHECK(mem_guest_ok(mod + 0x9000, 4, 1));
    CHECK(!mem_guest_ok(0x1000, 4, 0));   // below the address space
}

static void t_fast_check(Cpu *c) {
    char was[16];
    snprintf(was, sizeof was, "%s", cfg_str("mem-check"));
    cfg_set("mem-check", "books", "self-test");
    guest_ok_cases(c);
    cfg_set("mem-check", "fast", "self-test");
    guest_ok_cases(c);
    cfg_set("mem-check", was, "self-test");
}

const SelfTest st_memory[] = {
    {"memory-physical", NULL, t_physical},
    {"memory-heap-query", NULL, t_heap_query},
    {"memory-permission", NULL, t_permission},
    {"memory-map-stack", NULL, t_map_stack},
    {"memory-map-from-data", NULL, t_map_from_data},
    {"memory-shared", NULL, t_shared_memory},
    {"memory-fast-check", NULL, t_fast_check},
    {NULL, NULL, NULL},
};
