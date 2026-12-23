// Self-tests of the memory SVCs: heap, permissions, map / unmap (a stack move), QueryMemory, GetInfo's memory ids.
// doc: docs/dev/reference/memory.md#how-to-test-it
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "base/mem_wait.h"
#include "base/result.h"
#include "boot/code_ahead.h"
#include "kernel/kernel.h"
#include "memory/mem.h"
#include "platform/platform.h"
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

#ifdef _WIN32
// The committed runs the host reports over [next, end): each a private run of `unit` bytes (the last may be shorter).
typedef struct { uint64_t next, end, unit, runs; } RunCheck;
static int check_run(void *ctx, const PlatMemRegion *r) {
    RunCheck *run = ctx;
    if (r->base + r->size <= run->next) return 1;
    uint64_t want = run->end - run->next < run->unit ? run->end - run->next : run->unit;
    CHECK_EQ(r->base, run->next);
    CHECK_EQ(r->size, want);
    CHECK_EQ(r->kind, PLAT_MEM_PRIVATE);
    run->next = r->base + r->size, run->runs++;
    return run->next < run->end;
}

// The guest's view of memory over the host's reservation pieces, the same with --vk-pool-run-break 0 and 1 (run it
// with each): three pieces of alias pages mapped 2 MiB at a time read as one mapping; the host reports one committed
// run per piece (1) or one run (0); the written pages on both sides of both boundaries, exactly, before and after a
// reset; a stack move over two boundaries; a protection refused at an unmapped page past a boundary leaves the page
// before it writable; pages unmapped and mapped again read zero.
// doc: docs/dev/reference/memory.md#bounded-reservations
static void t_pool_blocks(Cpu *c) {
    const uint64_t P = MEM_RUN_BREAK_PIECE, K = 4096, a = mem_region("alias").base + (768ull << 20), n = 3 * P;
    for (uint64_t off = 0; off < n; off += 2ull << 20) {
        CHECK_EQ(mem_map_physical(a + off, 2ull << 20), 0);
        *(volatile uint8_t *)(uintptr_t)(a + off) = 7;   // committed by the fault hook, 2 MiB at a time
    }
    MemInfo mi = query(c, a);
    CHECK_EQ(mi.base, a);
    CHECK_EQ(mi.size, n);
    CHECK_EQ(mi.perm, MEM_PERM_RW);
    RunCheck runs = {a, a + n, cfg_bool("vk-pool-run-break") ? P : n, 0};
    plat_mem_walk(check_run, &runs, 0);
    CHECK_EQ(runs.next, a + n);

    uint64_t *pages = malloc((n / K + 1) * sizeof *pages);
    CHECK(pages != NULL);
    if (!pages) return;
    CHECK(plat_mem_written(a, n, pages, 1) >= 0);
    const uint64_t at[] = {P / 2, P - K, P, 2 * P - K, 2 * P, 3 * P - K};
    for (int i = 0; i < 6; i++) *(volatile uint8_t *)(uintptr_t)(a + at[i]) = (uint8_t)(i + 1);
    for (int reset = 0; reset <= 1; reset++) {
        CHECK_EQ(plat_mem_written(a, n, pages, reset), 6);
        for (int i = 0; i < 6; i++) CHECK_EQ(pages[i], a + at[i]);
    }
    CHECK_EQ(plat_mem_written(a, n, pages, 0), 0);
    *(volatile uint8_t *)(uintptr_t)(a + P - K) = 1, *(volatile uint8_t *)(uintptr_t)(a + P) = 2;
    CHECK_EQ(plat_mem_written(a + P - 2 * K, 4 * K, pages, 1), 2);   // a range over one boundary
    CHECK_EQ(pages[0], a + P - K);
    CHECK_EQ(pages[1], a + P);
    CHECK_EQ(plat_mem_written(a, n, pages, 0), 0);
    free(pages);

    uint64_t src = a + P - K, dst = mem_region("stack").base + 4 * P - K;
    volatile uint8_t *p = (volatile uint8_t *)(uintptr_t)src;
    p[5] = 11, p[8197] = 33;
    CHECK_EQ(st_svc(c, 0x04, 3, dst, src, 4 * K), 0);   // commit and reprotect over both boundaries
    CHECK_EQ(query(c, src).perm, MEM_PERM_NONE);
    CHECK_EQ(*(uint8_t *)(uintptr_t)(dst + 8197), 33);
    *(uint8_t *)(uintptr_t)(dst + 8197) = 44;
    CHECK_EQ(st_svc(c, 0x05, 3, dst, src, 4 * K), 0);
    CHECK_EQ(query(c, src).perm, MEM_PERM_RW);
    CHECK_EQ(p[5], 11);
    CHECK_EQ(p[8197], 44);
    CHECK_EQ(mem_unmap_physical(src + K, K), 0);   // the first page past the boundary
    CHECK_EQ(query(c, src + K).state, MEM_FREE);
    CHECK(!plat_mem_protect(src, 2 * K, PLAT_PROT_READ));
    p[5] = 9;   // the refusal past the boundary left the page before it writable
    CHECK_EQ(mem_unmap_physical(src, K), 0);
    CHECK_EQ(mem_map_physical(src, 2 * K), 0);
    CHECK_EQ(p[5], 0);
    CHECK_EQ(p[4096], 0);
    CHECK_EQ(p[8197], 44);
    CHECK_EQ(mem_unmap_physical(a, n), 0);
}

// What one sequence of platform calls answered over [B, B + 4.5 pieces), relative to B (t_blocks_twin).
typedef struct {
    int ok[11], runs;
    uint64_t run[8][2];   // the committed runs the host reports after the first commit: offset, size
    int64_t got[3];
    uint64_t pages[3][8];
    uint8_t zero, file_same;
    uint64_t committed;
} TwinTrace;

typedef struct { uint64_t lo, hi, base; TwinTrace *t; } RunList;
static int list_run(void *ctx, const PlatMemRegion *r) {
    RunList *l = ctx;
    if (r->base + r->size <= l->lo) return 1;
    if (r->base >= l->hi) return 0;
    if (l->t->runs < 8) l->t->run[l->t->runs][0] = r->base - l->base, l->t->run[l->t->runs][1] = r->size;
    l->t->runs++;
    return 1;
}

static void twin_run(uint64_t B, uint64_t P, const char *file, TwinTrace *t) {
    const uint64_t K = 4096, n = 4 * P + P / 2, lo = P - 4 * K, hi = 4 * P + 4 * K;
    int k = 0;
    memset(t, 0, sizeof *t);
    uint64_t *pages = malloc((n / K + 1) * sizeof *pages);
    CHECK(pages != NULL);
    if (!pages) return;
    t->ok[k++] = plat_mem_commit(B + lo, hi - lo);   // over the boundaries at P, 2P, 3P and 4P
    RunList runs = {B + lo, B + hi, B, t};
    plat_mem_walk(list_run, &runs, 0);
    t->ok[k++] = plat_mem_written(B, n, pages, 1) >= 0;
    const uint64_t at[] = {P - K, P, 2 * P - K, 2 * P, 3 * P - K, 3 * P, 4 * P - K, 4 * P};
    for (int i = 0; i < 8; i++) *(volatile uint8_t *)(uintptr_t)(B + at[i]) = (uint8_t)(i + 1);
    const uint64_t q[3][3] = {{0, n, 0}, {P - 2 * K, 2 * P + 2 * K, 1}, {0, n, 0}};   // from, to, reset
    for (int i = 0; i < 3; i++) {
        t->got[i] = plat_mem_written(B + q[i][0], q[i][1] - q[i][0], pages, (int)q[i][2]);
        for (int64_t j = 0; j < t->got[i] && j < 8; j++) t->pages[i][j] = pages[j] - B;
    }
    free(pages);
    t->ok[k++] = plat_mem_protect(B + P - K, 2 * K, PLAT_PROT_READ);
    t->ok[k++] = plat_mem_protect(B + P - K, 2 * K, PLAT_PROT_RW);
    *(volatile uint8_t *)(uintptr_t)(B + P) = 0x44;   // writable again past the boundary
    t->ok[k++] = plat_mem_decommit(B + 2 * P, K);
    t->ok[k++] = plat_mem_protect(B + 2 * P - K, 2 * K, PLAT_PROT_READ);   // refused: 2P is not committed
    *(volatile uint8_t *)(uintptr_t)(B + 2 * P - K) = 0x55;   // and nothing changed before it
    t->ok[k++] = plat_mem_commit(B + 2 * P, K);
    t->zero = *(volatile uint8_t *)(uintptr_t)(B + 2 * P) == 0;   // committed again: zero
    // kernel I/O through one buffer over the boundary at 3P: a file written from it and read back into it
    uint8_t *buf = (uint8_t *)(uintptr_t)(B + 3 * P - 32 * K);
    for (uint64_t i = 0; i < 64 * K; i++) buf[i] = (uint8_t)(i * 7 + 3);
    t->ok[k++] = plat_file_write(file, buf, 64 * K);
    memset(buf, 0, 64 * K);
    PlatFile *f = plat_file_open(file);
    t->ok[k++] = f && plat_file_pread(f, buf, 64 * K, 0) == (int64_t)(64 * K);
    if (f) plat_file_close(f);
    t->file_same = 1;
    for (uint64_t i = 0; i < 64 * K; i++) t->file_same &= buf[i] == (uint8_t)(i * 7 + 3);
    t->ok[k++] = plat_mem_decommit(B + lo, hi - lo);
    uint64_t resident;
    t->ok[k++] = plat_mem_usage(B, n, &t->committed, &resident);
}

// The platform's divided reservations against one reservation, the same calls on both, whatever --vk-pool-run-break
// says (so the gate runs it): the committed run ends at each piece's boundary (one run on the twin), and commits,
// write tracking (exact pages, with and without reset, over the whole and over two boundaries), protections (one
// refused at an uncommitted page past a boundary), decommits and a file written and read through one buffer over a
// boundary answer the same on both. doc: docs/dev/reference/memory.md#bounded-reservations
static void t_blocks_twin(Cpu *c) {
    (void)c;
    const uint64_t P = MEM_RUN_BREAK_PIECE, K = 4096, n = 4 * P + P / 2;
    const uint64_t base[2] = {0x5100000000ull, 0x5200000000ull};   // divided, whole: free in the guest's layout
    PlatMemBlocks counts = {0};
    int ok = plat_mem_reserve_blocks(base[0], n, P, &counts);
    CHECK(ok);
    CHECK_EQ(counts.split, 2);   // two pairs; the half-piece tail is one reservation of its own
    CHECK_EQ(counts.fallbacks, 0);
    ok = ok && plat_mem_reserve(base[1], n);
    CHECK(ok);
    char dir[1100], file[1200];
    CHECK(st_folder("blocks", dir, sizeof dir) && plat_mkdir_p(dir));
    snprintf(file, sizeof file, "%s/span.bin", dir);
    TwinTrace t[2];
    for (int i = 0; ok && i < 2; i++) twin_run(base[i], P, file, &t[i]);
    if (ok) {
        // the divided twin's runs end at every boundary: [P-16K, P), three whole pieces, [4P, 4P+16K); the other's
        // is one run
        const uint64_t lo = P - 4 * K, hi = 4 * P + 4 * K, runs[5][2] = {{lo, 4 * K}, {P, P}, {2 * P, P}, {3 * P, P},
                                                                         {4 * P, 4 * K}};
        CHECK_EQ(t[0].runs, 5);
        for (int j = 0; j < 5 && j < t[0].runs; j++) {
            CHECK_EQ(t[0].run[j][0], runs[j][0]);
            CHECK_EQ(t[0].run[j][1], runs[j][1]);
        }
        CHECK_EQ(t[1].runs, 1);
        CHECK_EQ(t[1].run[0][0], lo);
        CHECK_EQ(t[1].run[0][1], hi - lo);
        const int want_ok[11] = {1, 1, 1, 1, 1, 0, 1, 1, 1, 1, 1};   // the fifth protection is the refused one
        const uint64_t want[3][8] = {{P - K, P, 2 * P - K, 2 * P, 3 * P - K, 3 * P, 4 * P - K, 4 * P},
                                     {P - K, P, 2 * P - K, 2 * P},
                                     {3 * P - K, 3 * P, 4 * P - K, 4 * P}};
        const int64_t want_got[3] = {8, 4, 4};
        for (int i = 0; i < 2; i++) {
            for (int j = 0; j < 11; j++) CHECK_EQ(t[i].ok[j], want_ok[j]);
            for (int j = 0; j < 3; j++) {
                CHECK_EQ(t[i].got[j], want_got[j]);
                for (int m = 0; m < want_got[j]; m++) CHECK_EQ(t[i].pages[j][m], want[j][m]);
            }
            CHECK(t[i].zero);
            CHECK(t[i].file_same);
            CHECK_EQ(t[i].committed, 0);   // all of it decommitted at the end
        }
    }
    for (int i = 0; i < 2; i++) plat_mem_release(base[i], n);
    for (int i = 0; ok && i < 2; i++) {   // given back whole: the same range can be reserved again
        CHECK(plat_mem_reserve(base[i], n));
        plat_mem_release(base[i], n);
    }
}

// The refusals plat_mem_reserve_blocks handles: a half refused (the pair kept as one reservation, still tracked), and
// an address taken by someone else in a later pair (the pieces made before it given back, the region refused).
static void t_block_fallback(Cpu *c) {
    (void)c;
    const uint64_t a = 0x5000000000ull, pair = 65536;
    PlatMemBlocks counts = {0};
    // Halves of 32 KiB: the second is refused (a reservation starts at a multiple of 64 KiB), so the pair is
    // reserved whole at the same address, with write tracking.
    int ok = plat_mem_reserve_blocks(a, pair, pair / 2, &counts);
    CHECK(ok);
    if (!ok) return;
    CHECK_EQ(counts.split, 0);
    CHECK_EQ(counts.fallbacks, 1);
    CHECK(plat_mem_commit(a, pair));
    uint64_t pages[16];
    *(volatile uint8_t *)(uintptr_t)(a + pair - 1) = 5;
    CHECK_EQ(plat_mem_written(a, pair, pages, 1), 1);
    CHECK_EQ(pages[0], a + pair - 4096);
    plat_mem_release(a, pair);

    // Something else holds the third pair: the region is refused, its owner keeps it, the first pair is free again.
    ok = plat_mem_reserve(a + 2 * pair, pair);
    CHECK(ok);
    if (!ok) return;
    CHECK(!plat_mem_reserve_blocks(a, 4 * pair, pair, &counts));
    CHECK_EQ(counts.split, 0);
    CHECK_EQ(counts.fallbacks, 1);
    ok = plat_mem_reserve(a, 2 * pair);
    CHECK(ok);
    if (ok) plat_mem_release(a, 2 * pair);
    CHECK(plat_mem_commit(a + 2 * pair, pair));
    plat_mem_release(a + 2 * pair, pair);
}
#endif

// A refused request: tried again while memory is short, at most the time set; any other refusal at once.
// doc: docs/dev/reference/memory.md#waiting-for-memory
typedef struct { int short_for, then, calls; } Refusals;
static int refuse(void *arg) {
    Refusals *r = arg;
    return r->calls++ < r->short_for ? MEM_TRY_SHORT : r->then;
}

static void t_wait(Cpu *c) {
    (void)c;
    uint64_t waits = mem_wait_count();
    mem_wait_set(5);
    Refusals at_once = {0, MEM_TRY_OK, 0}, other = {0, MEM_TRY_FAILED, 0}, later = {3, MEM_TRY_OK, 0};
    CHECK_EQ(mem_wait("self-test", 4096, refuse, &at_once), 1);
    CHECK_EQ(at_once.calls, 1);
    CHECK_EQ(mem_wait("self-test", 4096, refuse, &other), 0);
    CHECK_EQ(other.calls, 1);
    CHECK_EQ(mem_wait_count(), waits);
    CHECK_EQ(mem_wait("self-test", 4096, refuse, &later), 1);
    CHECK_EQ(later.calls, 4);
    CHECK_EQ(mem_wait_count(), waits + 1);
    Refusals turns = {2, MEM_TRY_FAILED, 0}, never = {1 << 30, MEM_TRY_OK, 0}, off = {1, MEM_TRY_OK, 0};
    CHECK_EQ(mem_wait("self-test", 4096, refuse, &turns), 0);   // refused for another reason meanwhile: no further try
    CHECK_EQ(turns.calls, 3);
    mem_wait_set(1);
    uint64_t t0 = plat_now_ns();
    CHECK_EQ(mem_wait("self-test", 4096, refuse, &never), 0);
    uint64_t spent = plat_now_ns() - t0;
    CHECK(spent >= 1000000000ull && spent < 3000000000ull);
    mem_wait_set(0);
    CHECK_EQ(mem_wait("self-test", 4096, refuse, &off), 0);
    CHECK_EQ(off.calls, 1);
    mem_wait_set((int)cfg_int("mem-wait"));
#ifdef _WIN32
    uint64_t page = (uint64_t)(uintptr_t)plat_mem_reserve_any(65536);   // an address nobody reserved: not a shortage
    plat_mem_free((void *)(uintptr_t)page, 65536);
    CHECK(!plat_mem_commit(page, 4096) && !plat_mem_short());
#endif
}

// doc: docs/dev/reference/loader.md#code-read-ahead
static struct { uint64_t next, calls, refuse_at; } g_ahead;
static int fake_prefetch(uint64_t addr, uint64_t n) {
    if (g_ahead.calls++ == g_ahead.refuse_at) return 0;
    CHECK_EQ(addr, g_ahead.next);   // in order, nothing left out
    CHECK(n && n <= 4u << 20);
    g_ahead.next = addr + n;
    return 1;
}

static void t_code_ahead(Cpu *c) {
    (void)c;
    const uint64_t base = 0x140001000, size = (9u << 20) + 123, gib = 1ull << 30;
    g_ahead.next = base, g_ahead.calls = 0, g_ahead.refuse_at = 100;
    CHECK_EQ(code_ahead_read(base, size, fake_prefetch), size);
    CHECK_EQ(g_ahead.calls, 3);
    CHECK_EQ(g_ahead.next, base + size);
    g_ahead.next = base, g_ahead.calls = 0, g_ahead.refuse_at = 1;
    CHECK_EQ(code_ahead_read(base, size, fake_prefetch), 4u << 20);
    PlatProcMem m = {0};
    CHECK(!code_ahead_fits(&m, size));   // the system says nothing of its RAM
    m.ram_free = 2 * gib + size;
    CHECK(code_ahead_fits(&m, size));
    m.ram_free--;
    CHECK(!code_ahead_fits(&m, size));
    m.ram_free = size - 1;
    CHECK(!code_ahead_fits(&m, size));
    uint64_t code, n, here = (uint64_t)(uintptr_t)t_code_ahead;
    CHECK(plat_exe_code(&code, &n) && here - code < n);
    CHECK(plat_mem_prefetch(here, 1));
    char dir[1024];
    CHECK_EQ(plat_path_seeks("Z:/a folder that is not there"), 0);
    if (plat_exe_dir(dir, sizeof dir)) CHECK(plat_path_seeks(dir) == 0 || plat_path_seeks(dir) == 1);
}

const SelfTest st_memory[] = {
    {"memory-wait", NULL, t_wait},
    {"code-ahead", NULL, t_code_ahead},
#ifdef _WIN32
    {"memory-pool-blocks", NULL, t_pool_blocks},
    {"memory-blocks-twin", NULL, t_blocks_twin},
    {"memory-block-fallback", NULL, t_block_fallback},
#endif
    {"memory-physical", NULL, t_physical},
    {"memory-heap-query", NULL, t_heap_query},
    {"memory-permission", NULL, t_permission},
    {"memory-map-stack", NULL, t_map_stack},
    {"memory-map-from-data", NULL, t_map_from_data},
    {"memory-shared", NULL, t_shared_memory},
    {"memory-fast-check", NULL, t_fast_check},
    {NULL, NULL, NULL},
};
