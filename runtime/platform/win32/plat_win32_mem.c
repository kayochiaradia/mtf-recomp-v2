// platform.h on Windows: the guest address space's host memory. doc: docs/dev/reference/memory.md#host-memory
// Written for mtf-recomp-v2 after mkw-recomp runtime/platform/win32_mem.c @ 6de36c19aea8e8818a0b20ae403e7e72a40a162a
// (MIT, Copyright (c) 2026 Adrià): reservations at fixed addresses with VirtualAlloc(MEM_RESERVE), commits and
// decommits inside them. Reservations track writes (MEM_WRITE_WATCH) for the GPU's copies of guest memory.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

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

void plat_mem_release(uint64_t addr, uint64_t n) {
    (void)n;
    VirtualFree((void *)(uintptr_t)addr, 0, MEM_RELEASE);
}

int plat_mem_commit(uint64_t addr, uint64_t n) {
    return VirtualAlloc((void *)(uintptr_t)addr, n, MEM_COMMIT, PAGE_READWRITE) != NULL;
}

int plat_mem_decommit(uint64_t addr, uint64_t n) {
    return VirtualFree((void *)(uintptr_t)addr, n, MEM_DECOMMIT) != 0;
}

int plat_mem_protect(uint64_t addr, uint64_t n, int prot) {
    DWORD p = prot == PLAT_PROT_RW ? PAGE_READWRITE : prot == PLAT_PROT_READ ? PAGE_READONLY
            : prot == PLAT_PROT_RX ? PAGE_EXECUTE_READ : PAGE_NOACCESS;
    DWORD old;
    return VirtualProtect((void *)(uintptr_t)addr, n, p, &old) != 0;
}

// doc: docs/dev/reference/memory.md#write-tracking
int64_t plat_mem_written(uint64_t addr, uint64_t n, uint64_t *pages, int reset) {
    ULONG_PTR got = (ULONG_PTR)(n / 4096);
    DWORD gran = 0;
    if (GetWriteWatch(reset ? WRITE_WATCH_FLAG_RESET : 0, (void *)(uintptr_t)addr, (SIZE_T)n, (PVOID *)pages, &got,
                      &gran) != 0)
        return -1;
    return (int64_t)got;
}

void *plat_mem_alloc(size_t n) {   // tracked too: the replayer's pools are host memory from here
    return VirtualAlloc(NULL, n, MEM_RESERVE | MEM_COMMIT | MEM_WRITE_WATCH, PAGE_READWRITE);
}
void *plat_mem_reserve_any(size_t n) { return VirtualAlloc(NULL, n, MEM_RESERVE, PAGE_NOACCESS); }
void plat_mem_free(void *p, size_t n) {
    (void)n;
    if (p) VirtualFree(p, 0, MEM_RELEASE);
}
