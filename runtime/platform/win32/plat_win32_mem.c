// platform.h on Windows: the guest address space's host memory. doc: docs/dev/reference/memory.md#host-memory
// Written for mtf-recomp-v2 after mkw-recomp runtime/platform/win32_mem.c @ 6de36c19aea8e8818a0b20ae403e7e72a40a162a
// (MIT, Copyright (c) 2026 Adrià): reservations at fixed addresses with VirtualAlloc(MEM_RESERVE), commits and
// decommits inside them. Reservations track writes (MEM_WRITE_WATCH) for the GPU's copies of guest memory.
// A region made by plat_mem_reserve_blocks is several adjacent reservations: VirtualAlloc(MEM_COMMIT),
// VirtualFree(MEM_DECOMMIT), VirtualProtect and GetWriteWatch over a range crossing two of them fail and change nothing
// (measured, Windows 11 26200), so every range call below is cut at the reservations' boundaries.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <stdlib.h>

#include "../platform.h"

uint64_t plat_page_size(void) {
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    return si.dwPageSize;
}

int plat_mem_reserve(uint64_t addr, uint64_t n) {
    void *p = VirtualAlloc((void *)(uintptr_t)addr, n, MEM_RESERVE | MEM_WRITE_WATCH, PAGE_NOACCESS);
    if (p && (uint64_t)(uintptr_t)p != addr) {
        VirtualFree(p, 0, MEM_RELEASE);
        return 0;
    }
    return p != NULL;
}

// One entry per region plat_mem_reserve_blocks divided: where its reservations begin. Added at startup by one thread,
// read by every range call without a lock; plat_mem_release unlinks an entry and never frees it.
typedef struct Blocks {
    struct Blocks *next;
    uint64_t base, size, chunk;
    unsigned char whole[];   // one byte per pair: the first reservation also owns the second chunk
} Blocks;
static Blocks *g_blocks;

static uint64_t piece(const Blocks *b, uint64_t offset, uint64_t n) {
    uint64_t pair = 2 * b->chunk;
    uint64_t unit = b->whole[offset / pair] ? pair : b->chunk;
    uint64_t left = unit - (offset & (unit - 1));
    return left < n ? left : n;
}

static const Blocks *layout(uint64_t addr, uint64_t n) {
    for (const Blocks *b = __atomic_load_n(&g_blocks, __ATOMIC_ACQUIRE); b; b = b->next)
        if (addr >= b->base && n <= b->size && addr - b->base <= b->size - n) return b;
    return NULL;
}

static void release_pieces(const Blocks *b, uint64_t n) {
    for (uint64_t off = 0; off < n; off += piece(b, off, n - off))
        VirtualFree((void *)(uintptr_t)(b->base + off), 0, MEM_RELEASE);
}

// doc: docs/dev/reference/memory.md#bounded-reservations
int plat_mem_reserve_blocks(uint64_t addr, uint64_t n, uint64_t chunk, PlatMemBlocks *counts) {
    if (n <= chunk) return plat_mem_reserve(addr, n);
    uint64_t pair = 2 * chunk, pairs = (n - 1) / pair + 1;
    Blocks *b = calloc(1, sizeof *b + pairs);
    if (!b) {
        if (!plat_mem_reserve(addr, n)) return 0;
        counts->fallbacks += (n - 1 + chunk) / pair;
        return 1;
    }
    b->base = addr, b->size = n, b->chunk = chunk;
    PlatMemBlocks made = {0};
    for (uint64_t off = 0; off < n; off += pair) {
        uint64_t at = addr + off, size = n - off < pair ? n - off : pair;
        if (size > chunk) {
            if (plat_mem_reserve(at, chunk)) {
                if (plat_mem_reserve(at + chunk, size - chunk)) {
                    made.split++;
                    continue;
                }
                VirtualFree((void *)(uintptr_t)at, 0, MEM_RELEASE);
            }
            b->whole[off / pair] = 1;
            made.fallbacks++;
        }
        if (!plat_mem_reserve(at, size)) {
            // Something else holds part of the region (it can only have arrived while the pieces were being made,
            // 8 ms for the whole space, or before): give back what was made and claim the region as one reservation,
            // as without the option. That fails, as it would have, while the intruder stays.
            release_pieces(b, off);
            free(b);
            if (!plat_mem_reserve(addr, n)) return 0;
            counts->fallbacks += (n - 1 + chunk) / pair;
            return 1;
        }
    }
    if (!made.split && pairs == 1) {
        free(b);   // the whole region is one ordinary reservation
    } else {
        b->next = __atomic_load_n(&g_blocks, __ATOMIC_RELAXED);
        __atomic_store_n(&g_blocks, b, __ATOMIC_RELEASE);
    }
    counts->split += made.split;
    counts->fallbacks += made.fallbacks;
    return 1;
}

void plat_mem_release(uint64_t addr, uint64_t n) {
    for (Blocks **link = &g_blocks; *link; link = &(*link)->next) {
        Blocks *b = *link;
        if (addr != b->base || n != b->size) continue;
        // Unlinked but never freed: a thread in layout() may still be reading it (a few bytes; only tests release).
        __atomic_store_n(link, b->next, __ATOMIC_RELEASE);
        release_pieces(b, n);
        return;
    }
    VirtualFree((void *)(uintptr_t)addr, 0, MEM_RELEASE);
}

enum { COMMIT, DECOMMIT, PROTECT };
static int change_piece(uint64_t addr, uint64_t n, int op, DWORD prot) {
    void *p = (void *)(uintptr_t)addr;
    DWORD old;
    if (op == COMMIT) return VirtualAlloc(p, n, MEM_COMMIT, PAGE_READWRITE) != NULL;
    if (op == DECOMMIT) return VirtualFree(p, n, MEM_DECOMMIT) != 0;
    return VirtualProtect(p, n, prot, &old) != 0;
}

static int change(uint64_t addr, uint64_t n, int op, DWORD prot) {
    const Blocks *b = layout(addr, n);
    if (!b || piece(b, addr - b->base, n) == n) return change_piece(addr, n, op, prot);
    if (op == PROTECT) {
        // VirtualProtect rejects an uncommitted page without changing any preceding pages.
        MEMORY_BASIC_INFORMATION mi;
        for (uint64_t p = addr; p < addr + n; p = (uintptr_t)mi.BaseAddress + mi.RegionSize)
            if (!VirtualQuery((void *)(uintptr_t)p, &mi, sizeof mi) || mi.State != MEM_COMMIT) return 0;
    }
    while (n) {
        uint64_t part = piece(b, addr - b->base, n);
        if (!change_piece(addr, part, op, prot)) return 0;
        addr += part, n -= part;
    }
    return 1;
}

int plat_mem_commit(uint64_t addr, uint64_t n) { return change(addr, n, COMMIT, 0); }
// The commit limit is reached (a page file the system manages grows meanwhile), or the kernel is short of memory.
int plat_mem_short(void) {
    DWORD e = GetLastError();
    return e == ERROR_COMMITMENT_LIMIT || e == ERROR_NOT_ENOUGH_MEMORY || e == ERROR_NO_SYSTEM_RESOURCES;
}
int plat_mem_prefetch(uint64_t addr, uint64_t n) {
    WIN32_MEMORY_RANGE_ENTRY r = {(void *)(uintptr_t)addr, (SIZE_T)n};
    return PrefetchVirtualMemory(GetCurrentProcess(), 1, &r, 0) != 0;
}
int plat_mem_decommit(uint64_t addr, uint64_t n) { return change(addr, n, DECOMMIT, 0); }

int plat_mem_protect(uint64_t addr, uint64_t n, int prot) {
    DWORD p = prot == PLAT_PROT_RW ? PAGE_READWRITE : prot == PLAT_PROT_READ ? PAGE_READONLY
            : prot == PLAT_PROT_RX ? PAGE_EXECUTE_READ : PAGE_NOACCESS;
    return change(addr, n, PROTECT, p);
}

// doc: docs/dev/reference/memory.md#write-tracking
int64_t plat_mem_written(uint64_t addr, uint64_t n, uint64_t *pages, int reset) {
    const Blocks *b = layout(addr, n);
    const ULONG_PTR room = (ULONG_PTR)(n / 4096);   // the caller's array (platform.h), filled piece after piece
    int64_t used = 0;
    do {
        uint64_t part = b ? piece(b, addr - b->base, n) : n;
        // What is left of the array, not the piece's own page count: an unaligned piece's floor would be 0, and
        // GetWriteWatch fails on a count of 0 (measured), where one call over the range would have succeeded.
        ULONG_PTR got = room - (ULONG_PTR)used;
        DWORD gran;
        if (GetWriteWatch(reset ? WRITE_WATCH_FLAG_RESET : 0, (void *)(uintptr_t)addr, part, (PVOID *)pages,
                          &got, &gran) != 0) return -1;
        used += got;
        pages += got;
        addr += part, n -= part;
    } while (n);
    return used;
}

void *plat_mem_alloc(size_t n) {   // tracked too: the replayer's pools are host memory from here
    return VirtualAlloc(NULL, n, MEM_RESERVE | MEM_COMMIT | MEM_WRITE_WATCH, PAGE_READWRITE);
}
void *plat_mem_reserve_any(size_t n) { return VirtualAlloc(NULL, n, MEM_RESERVE, PAGE_NOACCESS); }
void plat_mem_free(void *p, size_t n) {
    (void)n;
    if (p) VirtualFree(p, 0, MEM_RELEASE);
}
