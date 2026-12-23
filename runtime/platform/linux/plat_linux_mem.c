// platform.h on Linux: the guest address space's host memory. doc: docs/dev/reference/memory.md#host-memory
// Written for mtf-recomp-v2 after mkw-recomp runtime/platform/linux_mem.c @ 6de36c19aea8e8818a0b20ae403e7e72a40a162a
// (MIT, Copyright (c) 2026 Adrià): reservations are PROT_NONE, MAP_NORESERVE mappings placed with
// MAP_FIXED_NOREPLACE; a commit is an mprotect (the kernel allocates on first touch); a decommit maps fresh pages.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE   // also set by tools/build/build.py
#endif
#include <errno.h>
#include <sys/mman.h>
#include <unistd.h>

#include "../platform.h"

#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000
#endif

uint64_t plat_page_size(void) { return (uint64_t)sysconf(_SC_PAGESIZE); }

int plat_mem_reserve(uint64_t addr, uint64_t n) {
    void *p = mmap((void *)(uintptr_t)addr, n, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE,
                   -1, 0);
    if (p == MAP_FAILED) return 0;
    if ((uint64_t)(uintptr_t)p != addr) {   // a kernel older than 4.17 treats the flag as a hint
        munmap(p, n);
        return 0;
    }
    return 1;
}

int plat_mem_reserve_blocks(uint64_t addr, uint64_t n, uint64_t chunk, PlatMemBlocks *counts) {
    (void)chunk, (void)counts;
    return plat_mem_reserve(addr, n);
}

void plat_mem_release(uint64_t addr, uint64_t n) { munmap((void *)(uintptr_t)addr, n); }

int plat_mem_commit(uint64_t addr, uint64_t n) {
    return mprotect((void *)(uintptr_t)addr, n, PROT_READ | PROT_WRITE) == 0;
}

int plat_mem_short(void) { return errno == ENOMEM; }   // strict overcommit, or too many mappings

int plat_mem_prefetch(uint64_t addr, uint64_t n) {
    uint64_t lo = addr & ~(plat_page_size() - 1);   // madvise takes a page's start
    return madvise((void *)(uintptr_t)lo, addr + n - lo, MADV_WILLNEED) == 0;
}

int plat_mem_decommit(uint64_t addr, uint64_t n) {
    void *p = mmap((void *)(uintptr_t)addr, n, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED, -1, 0);
    return p != MAP_FAILED;
}

int plat_mem_protect(uint64_t addr, uint64_t n, int prot) {
    int p = prot == PLAT_PROT_RW ? PROT_READ | PROT_WRITE : prot == PLAT_PROT_READ ? PROT_READ
          : prot == PLAT_PROT_RX ? PROT_READ | PROT_EXEC : PROT_NONE;
    return mprotect((void *)(uintptr_t)addr, n, p) == 0;
}

// Not tracked on Linux yet (soft-dirty bits or userfaultfd would): the Vulkan back end then reads pools in place.
int64_t plat_mem_written(uint64_t addr, uint64_t n, uint64_t *pages, int reset) {
    (void)addr, (void)n, (void)pages, (void)reset;
    return -1;
}

void *plat_mem_alloc(size_t n) {
    void *p = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return p == MAP_FAILED ? NULL : p;
}

void *plat_mem_reserve_any(size_t n) {
    void *p = mmap(NULL, n, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    return p == MAP_FAILED ? NULL : p;
}

void plat_mem_free(void *p, size_t n) {
    if (p) munmap(p, n);
}
