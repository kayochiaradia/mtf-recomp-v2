// The guest address space and the memory SVCs. doc: docs/dev/reference/memory.md
//
// Adapted from mkw-recomp runtime/core/memory/memory.c @ 6de36c19aea8e8818a0b20ae403e7e72a40a162a (MIT, Copyright (c)
// 2026 Adrià; itself from MacNativeGames' totk services.c/loader.c @ b75be8c and LAS Recomp's main.c, both MIT). Kept:
// one reservation per region, the heap growing in place, thread stacks moved into the stack region by copy, physical
// memory in the alias region mapped page by page against the pool, QueryMemory built from these books, the GetInfo
// memory ids including the Switch 2 ids 29-33. Changed: fixed region addresses instead of a search and re-exec, the
// regions sized as Horizon sizes a 39-bit address space, a moved stack's source reported Locked (attribute 1: mkw
// reported 4, DeviceShared), lazy commit by a fault hook on both hosts, no frozen regions or traps (later phases).
#include "mem.h"

#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "base/cfg_hooks.h"
#include "base/log.h"
#include "base/mem_account.h"
#include "base/mem_wait.h"
#include "base/result.h"
#include "dispatch.h"
#include "platform/platform.h"

#define PAGE 0x1000ull
#define GiB (1ull << 30)
#define MiB (1ull << 20)
#define CHUNK (2 * MiB)     // lazy commit granule
#define MAX_STACK_MAPS 4096
#define MAX_MODULES 8

// doc: docs/dev/reference/memory.md#regions
// Horizon's 39-bit address space (Atmosphère mesosphere, KAddressSpaceInfo): [0x8000000, 2^39), alias region 64 GiB,
// heap region 8 GiB, stack region 2 GiB. The places are ours (fixed, below the modules); the sizes are Horizon's.
#define AS_BASE 0x8000000ull
#define AS_END (1ull << 39)
static const struct { const char *name; uint64_t base, size; } REGIONS[] = {
    {"alias", 0x1000000000ull, 64 * GiB},
    {"heap", 0x2000000000ull, 8 * GiB},
    {"stack", 0x2200000000ull, 2 * GiB},
    {"kernel", 0x2280000000ull, 1 * GiB},   // thread local regions (state ThreadLocal)
    {"map", 0x3000000000ull, 64 * GiB},     // free space the SDK may pick for code, shared or transfer memory
    {"hostfn", 0x7100000000ull, 1 * MiB},   // host functions' guest addresses (cpu/hostfn.c), never mapped
};
enum { R_ALIAS, R_HEAP, R_STACK, R_KERNEL, R_MAP, R_HOSTFN, NREG };

// Application pool of a 12 GB Switch 2: 9809 MiB, mkw-recomp's figure (eden-nx2 MemoryArrangement_12GB, not measured
// on a console). System resource: 32 MiB, the size the game's NPDM asks for (META +0x14).
#define POOL (9809ull * MiB)
#define SYSTEM_RESOURCE (32ull * MiB)

typedef struct { const char *name; uint64_t base, size, text_end, data_off; uint8_t *perm; int alias; } Module;
// Pages lent from src: a moved stack (dst in the stack region), code memory ro mapped (dst in a module slot, reported by
// the module's books), the owner's side of a transfer memory (no dst: src locked) and its mapping (dst Transfered).
// src_state: Normal or CodeData.
enum { SM_STACK, SM_CODE, SM_TM_LOCK, SM_TM_MAP };
typedef struct { uint64_t dst, src, size; uint32_t src_state; uint8_t kind, closing; } StackMap;

static PlatMutex g_lock = PLAT_MUTEX_INIT;   // the books below; the fault hook reads them without it (atomics)
static uint64_t mods_lo, mods_hi;
static Module mods[MAX_MODULES];
static int nmods;
static uint64_t heap_size;                   // atomic for the fault hook
static uint64_t alias_bytes;
static int g_trace_physical;   // trace-svc, set before guest threads start
static uint8_t *alias_pages;                 // one byte per 4 KiB page of the alias region: 1 mapped
static StackMap stack_maps[MAX_STACK_MAPS];
static unsigned nstack_maps;
#define MAX_SHM_MAPS 256
typedef struct { uint64_t addr, size; uint32_t perm; int open; } ShmMap;   // open: mem_shared_open's run of writes
static ShmMap shm_maps[MAX_SHM_MAPS];   // shared memory mapped by the guest (state Shared)
static unsigned nshm_maps;

// ---- the fast check (--mem-check fast). doc: docs/dev/reference/memory.md#the-fast-check
// mem_guest_ok answers for the heap, the alias region's mapped pages and the modules' pages from atomics and two
// bitmaps over the heap and alias regions, without the books' lock and without a system call:
// - g_lent, a bit per 4 KiB page: the page is the source of a moved stack, of code memory or of transfer memory
//   (Locked, no permission). Set before the pages lose their permission; cleared after the source left the books,
//   unless another source still covers the page. A module's lent pages (a static stack in .bss) are listed in
//   g_lent_mod instead, read under a sequence count.
// - g_ready, a bit per 2 MiB chunk: every mapped page of the chunk is committed (mem_fault_retry committed it since its
//   pages last changed), so the check commits nothing. ready_clear raises g_unmap_gen, then clears the bit, before
//   pages of the chunk are decommitted or mapped anew; mem_fault_retry sets it and takes it back if the generation
//   moved meanwhile.
// What is in doubt (a lent page, an unmapped page, past the heap, another region) is answered by the books
// (mem_query), as before. --mem-check books: the books for every check, as before 2026-12-11. Measured (2026-12-11,
// Academy clay court, 127 s profile of 6328e01): mem_guest_ok held 10333 of the process's 63461 busy samples (16 %):
// 7511 in mem_query (4806 of them acquiring its lock) and 2794 in VirtualAlloc(MEM_COMMIT) of chunks already
// committed, nearly all from svcWaitForAddress and svcSignalToAddress on the game's light events.
enum { HEAP_PAGES = (8 * GiB) / PAGE, NPAGES = HEAP_PAGES + (64 * GiB) / PAGE, CHUNK_PAGES = CHUNK / PAGE };
static uint64_t g_lent[NPAGES / 64];                  // 2.25 MiB of zero pages, touched where pages are lent
static uint64_t g_ready[NPAGES / CHUNK_PAGES / 64];
static uint64_t g_unmap_gen;
enum { MAX_LENT_MOD = 16 };
static struct { uint64_t src, size; } g_lent_mod[MAX_LENT_MOD];
static unsigned g_nlent_mod;
static uint64_t g_lent_mod_seq;   // odd while g_lent_mod changes (under lock); ~0: more than it holds, books only
static int g_fast = 1;
static void check_mode(void *ctx, const char *key, const char *value);   // --mem-check, read at mem_init

static int bit_get(const uint64_t *m, uint64_t i) { return (__atomic_load_n(&m[i / 64], __ATOMIC_ACQUIRE) >> (i % 64)) & 1; }
static void bit_set(uint64_t *m, uint64_t i) { __atomic_fetch_or(&m[i / 64], 1ull << (i % 64), __ATOMIC_SEQ_CST); }
static void bit_clear(uint64_t *m, uint64_t i) { __atomic_fetch_and(&m[i / 64], ~(1ull << (i % 64)), __ATOMIC_SEQ_CST); }

static uint64_t align_up(uint64_t v, uint64_t a) { return (v + a - 1) & ~(a - 1); }
static int overlaps(uint64_t a, uint64_t n, uint64_t b, uint64_t m) { return a < b + m && b < a + n; }
static int inside(uint64_t a, uint64_t n, uint64_t b, uint64_t m) { return a >= b && n <= m && a - b <= m - n; }
static int in_reg(uint64_t a, uint64_t n, int r) { return inside(a, n, REGIONS[r].base, REGIONS[r].size); }

// The pages of [a, a+n) in the bitmaps' numbering (the heap's pages, then the alias region's; a chunk is CHUNK_PAGES
// of them); 0 outside both regions.
static int pages_of(uint64_t a, uint64_t n, uint64_t *p0, uint64_t *p1) {
    if (!n) return 0;
    uint64_t first;
    if (in_reg(a, n, R_HEAP)) first = (a - REGIONS[R_HEAP].base) / PAGE;
    else if (in_reg(a, n, R_ALIAS)) first = HEAP_PAGES + (a - REGIONS[R_ALIAS].base) / PAGE;
    else return 0;
    *p0 = first, *p1 = first + ((a & (PAGE - 1)) + n - 1) / PAGE;
    return 1;
}

static uint64_t page_addr(uint64_t q) {   // pages_of's inverse
    return q < HEAP_PAGES ? REGIONS[R_HEAP].base + q * PAGE : REGIONS[R_ALIAS].base + (q - HEAP_PAGES) * PAGE;
}

// Pages of [a, a+n) are about to be decommitted or newly mapped: their chunks are no longer known committed.
static void ready_clear(uint64_t a, uint64_t n) {   // under lock
    uint64_t p0, p1;
    if (!pages_of(a, n, &p0, &p1)) return;
    __atomic_add_fetch(&g_unmap_gen, 1, __ATOMIC_SEQ_CST);
    for (uint64_t c = p0 / CHUNK_PAGES; c <= p1 / CHUNK_PAGES; c++) bit_clear(g_ready, c);
}

MemRange mem_region(const char *name) {
    if (!strcmp(name, "aslr")) return (MemRange){AS_BASE, AS_END - AS_BASE};
    for (int i = 0; i < NREG; i++)
        if (!strcmp(name, REGIONS[i].name)) return (MemRange){REGIONS[i].base, REGIONS[i].size};
    return (MemRange){0, 0};
}

static PlatMemBlocks g_blocks;

void mem_blocks_report(void) {
    if (g_blocks.split || g_blocks.fallbacks)
        rt_log("memory: host reservation pairs split %llu, fallbacks %llu (pairs kept whole)",
               (unsigned long long)g_blocks.split, (unsigned long long)g_blocks.fallbacks);
}

int mem_init(uint64_t lo, uint64_t hi) {
    if (plat_page_size() != PAGE) {
        rt_say("memory: the host's page size is %llu bytes; this runtime needs 4 KiB pages",
               (unsigned long long)plat_page_size());
        return 0;
    }
    mods_lo = lo;
    mods_hi = hi;
    for (int i = 0; i < NREG; i++)
        if (overlaps(lo, hi - lo, REGIONS[i].base, REGIONS[i].size)) {
            rt_say("memory: the modules [%#llx, %#llx) overlap the %s region", (unsigned long long)lo,
                   (unsigned long long)hi, REGIONS[i].name);
            return 0;
        }
    struct { const char *name; uint64_t base, size; } want[NREG + 1];
    for (int i = 0; i < NREG; i++) want[i].name = REGIONS[i].name, want[i].base = REGIONS[i].base, want[i].size = REGIONS[i].size;
    want[NREG].name = "modules", want[NREG].base = lo, want[NREG].size = hi - lo;
    int split = cfg_bool("vk-pool-run-break");
    for (int i = 0; i <= NREG; i++) {
        int ok = split ? plat_mem_reserve_blocks(want[i].base, want[i].size, MEM_RUN_BREAK_PIECE, &g_blocks)
                       : plat_mem_reserve(want[i].base, want[i].size);
        if (!ok) {
            rt_say("memory: cannot reserve the %s region [%#llx, %#llx): something in this process already uses "
                   "that address range (run again; report it if it repeats)",
                   want[i].name, (unsigned long long)want[i].base, (unsigned long long)(want[i].base + want[i].size));
            return 0;
        }
        rt_log("memory: %-7s [%#llx, %#llx) %llu MiB reserved", want[i].name, (unsigned long long)want[i].base,
               (unsigned long long)(want[i].base + want[i].size), (unsigned long long)(want[i].size >> 20));
        // doc: docs/dev/reference/memory-budget.md#host-ram
        static const char *const ROW[NREG + 1] = {
            MEM_ROW_ALIAS, MEM_ROW_HEAP, "guest stack region", "guest kernel pages (thread local regions)",
            "guest map region (shared and transfer memory)", NULL, "guest modules (main, sdk, the NRO slot)"};
        if (ROW[i]) ma_range(ma_row(MA_HOST, ROW[i], NULL), want[i].base, want[i].size);
    }
    alias_pages = plat_mem_alloc(REGIONS[R_ALIAS].size / PAGE);
    if (alias_pages)
        ma_range(ma_row(MA_HOST, "runtime: the alias region's page map", NULL), (uint64_t)(uintptr_t)alias_pages,
                 REGIONS[R_ALIAS].size / PAGE);
    if (!alias_pages) {
        rt_say("memory: no host memory for the alias region's page map");
        return 0;
    }
    rt_log("memory: pool %llu MiB, system resource %llu MiB", (unsigned long long)(POOL >> 20),
           (unsigned long long)(SYSTEM_RESOURCE >> 20));
    g_trace_physical = cfg_bool("trace-svc");
    check_mode(NULL, "mem-check", cfg_str("mem-check"));
    cfg_watch("mem-check", check_mode, NULL);   // the self-tests compare both ways
    return 1;
}

static void must(int ok, const char *what, uint64_t a, uint64_t n) {
    if (!ok) {
        rt_say("memory: %s of [%#llx, +%#llx) failed on the host (out of memory or commit limit)", what,
               (unsigned long long)a, (unsigned long long)n);
        plat_exit(70);
    }
}

// plat_mem_commit, waiting while the host is short of memory. doc: docs/dev/reference/memory.md#waiting-for-memory
typedef struct { uint64_t a, n; } Commit;
static int commit_try(void *arg) {
    const Commit *c = arg;
    return plat_mem_commit(c->a, c->n) ? MEM_TRY_OK : plat_mem_short() ? MEM_TRY_SHORT : MEM_TRY_FAILED;
}
static int commit(uint64_t a, uint64_t n) {
    Commit c = {a, n};
    return mem_wait("a commit of the game's memory", n, commit_try, &c);
}

// ---- modules
int mem_module_commit(uint64_t base, uint64_t size) {
    if (!inside(base, size, mods_lo, mods_hi - mods_lo) || nmods == MAX_MODULES) return 0;
    return commit(base, size);
}

void mem_module_seal(const char *name, uint64_t base, uint64_t text_end, uint64_t data_off, uint64_t size,
                     int alias) {
    plat_mutex_lock(&g_lock);
    Module *m = &mods[nmods];
    *m = (Module){name, base, size, align_up(text_end, PAGE), data_off, NULL, alias};
    m->perm = calloc((size - data_off) / PAGE + 1, 1);
    if (!m->perm) must(0, "module permission table", base, size);
    memset(m->perm, MEM_PERM_RW, (size - data_off) / PAGE);
    // guest code never runs natively: text and rodata are read-only data to the host
    must(plat_mem_protect(base, data_off, PLAT_PROT_READ), "sealing text and rodata", base, data_off);
    __atomic_store_n(&nmods, nmods + 1, __ATOMIC_RELEASE);   // complete before the fast check sees it
    plat_mutex_unlock(&g_lock);
}

static int module_at(uint64_t a) {
    for (int i = 0; i < nmods; i++)
        if (a - mods[i].base < mods[i].size) return i;
    return -1;
}

static unsigned page_perm(const Module *m, uint64_t off) {   // perm | MEM_ATTR_PERMISSION_LOCKED
    if (off < m->data_off) return off < m->text_end ? MEM_PERM_RX : MEM_PERM_R;
    return m->perm[(off - m->data_off) / PAGE];
}

// ---- 0x01 SetHeapSize. doc: docs/dev/reference/memory.md#heap
uint32_t mem_set_heap_size(uint64_t size, uint64_t *addr) {
    if (size % (2 * MiB)) return R_INVALID_SIZE;
    if (size > REGIONS[R_HEAP].size) return R_OUT_OF_MEMORY;
    plat_mutex_lock(&g_lock);
    uint64_t old = heap_size;
    if (size > old && size - old + mem_pool_used() > POOL) {
        plat_mutex_unlock(&g_lock);
        return R_LIMIT_REACHED;
    }
    for (unsigned i = 0; i < nstack_maps && size < old; i++)
        if (overlaps(REGIONS[R_HEAP].base + size, old - size, stack_maps[i].src, stack_maps[i].size)) {
            plat_mutex_unlock(&g_lock);
            return R_INVALID_CURRENT_MEMORY;
        }
    // the chunks that leave or join the heap (a commit racing a shrink may have left one marked)
    if (size != old) ready_clear(REGIONS[R_HEAP].base + (size < old ? size : old), size < old ? old - size : size - old);
    if (size < old) must(plat_mem_decommit(REGIONS[R_HEAP].base + size, old - size), "heap shrink", 0, old - size);
    __atomic_store_n(&heap_size, size, __ATOMIC_RELEASE);   // new pages are committed on first touch
    plat_mutex_unlock(&g_lock);
    if (size != old) rt_log("memory: heap %#llx bytes at %#llx", (unsigned long long)size,
                            (unsigned long long)REGIONS[R_HEAP].base);
    *addr = REGIONS[R_HEAP].base;
    return R_OK;
}

// ---- 0x02 SetMemoryPermission, 0x03 SetMemoryAttribute: a module's data pages (RELRO). doc:
// docs/dev/reference/memory.md#module-pages
static int module_data(uint64_t a, uint64_t n) {
    int i = module_at(a);
    if (i < 0) return -1;
    uint64_t off = a - mods[i].base;
    return off >= mods[i].data_off && n <= mods[i].size - off ? i : -1;
}

uint32_t mem_set_permission(uint64_t a, uint64_t n, uint32_t perm) {
    if (a & (PAGE - 1)) return R_INVALID_ADDRESS;
    if (!n || (n & (PAGE - 1))) return R_INVALID_SIZE;
    if (perm != MEM_PERM_NONE && perm != MEM_PERM_R && perm != MEM_PERM_RW) return R_INVALID_NEW_PERMISSION;
    plat_mutex_lock(&g_lock);
    int i = module_data(a, n);
    if (i < 0) {
        plat_mutex_unlock(&g_lock);
        // Normal memory (heap, alias) can be reprotected on the console; these regions keep one permission here
        if (in_reg(a, n, R_HEAP) || in_reg(a, n, R_ALIAS))
            rt_fatal("memory: svcSetMemoryPermission(%#llx, %#llx, %u) on heap or alias memory is not implemented "
                     "(it needs a per-page permission map of those regions: runtime/core/memory/mem.c)",
                     (unsigned long long)a, (unsigned long long)n, perm);
        return R_INVALID_CURRENT_MEMORY;
    }
    uint8_t *t = mods[i].perm + (a - mods[i].base - mods[i].data_off) / PAGE;
    for (unsigned k = 0; k < nstack_maps; k++)   // a moved stack's source is Locked
        if (stack_maps[k].src && overlaps(a, n, stack_maps[k].src, stack_maps[k].size)) {
            plat_mutex_unlock(&g_lock);
            return R_INVALID_CURRENT_MEMORY;
        }
    for (uint64_t p = 0; p < n / PAGE; p++)
        if (t[p] & MEM_ATTR_PERMISSION_LOCKED) {
            plat_mutex_unlock(&g_lock);
            return R_INVALID_CURRENT_MEMORY;
        }
    memset(t, (int)perm, n / PAGE);
    must(plat_mem_protect(a, n, (int)perm), "module data permission", a, n);
    plat_mutex_unlock(&g_lock);
    rt_log("memory: %s data +%#llx size %#llx perm %u", mods[i].name, (unsigned long long)(a - mods[i].base),
           (unsigned long long)n, perm);
    return R_OK;
}

uint32_t mem_set_attribute(uint64_t a, uint64_t n, uint32_t mask, uint32_t attr) {
    if (a & (PAGE - 1)) return R_INVALID_ADDRESS;
    if (!n || (n & (PAGE - 1))) return R_INVALID_SIZE;
    // Horizon accepts only the permission lock (and the uncached bit, which a module page never takes)
    if (mask != MEM_ATTR_PERMISSION_LOCKED || attr != MEM_ATTR_PERMISSION_LOCKED) return R_INVALID_COMBINATION;
    plat_mutex_lock(&g_lock);
    int i = module_data(a, n);
    if (i >= 0) {
        uint8_t *t = mods[i].perm + (a - mods[i].base - mods[i].data_off) / PAGE;
        for (uint64_t p = 0; p < n / PAGE; p++) t[p] |= MEM_ATTR_PERMISSION_LOCKED;
    }
    plat_mutex_unlock(&g_lock);
    return i < 0 ? R_INVALID_CURRENT_MEMORY : R_OK;
}

// ---- 0x04/0x05 MapMemory, UnmapMemory: a thread stack moves from the heap, the alias region or a module's data
// (a static stack in .bss: CodeData can be aliased on Horizon, mesosphere's KMemoryState_FlagCanAlias) into the stack
// region. The host cannot alias one page at two addresses cheaply, so the pages are copied; the source is
// inaccessible while moved (as on Horizon), so nothing can see two copies. doc: docs/dev/reference/memory.md#stack-moves
static int alias_mapped(uint64_t a, uint64_t n) {   // under lock
    uint64_t first = (a - REGIONS[R_ALIAS].base) / PAGE;
    for (uint64_t i = 0; i < n / PAGE; i++)
        if (!alias_pages[first + i]) return 0;
    return 1;
}

// The fast check's view of lent pages (above): before [src, src+n) loses its permission, and after a source left the
// books (its chunks keep the bit while another source lies in them).
static void lent_mod_change(uint64_t src, uint64_t n, int add) {   // under lock: a module's lent range
    uint64_t seq = __atomic_load_n(&g_lent_mod_seq, __ATOMIC_RELAXED);
    if (seq == ~0ull) return;
    if (add && g_nlent_mod == MAX_LENT_MOD) {
        __atomic_store_n(&g_lent_mod_seq, ~0ull, __ATOMIC_SEQ_CST);
        rt_log("memory: more than %d ranges of module pages lent at once: their checks read the books", MAX_LENT_MOD);
        return;
    }
    __atomic_store_n(&g_lent_mod_seq, seq + 1, __ATOMIC_SEQ_CST);
    if (add) {
        __atomic_store_n(&g_lent_mod[g_nlent_mod].src, src, __ATOMIC_RELAXED);
        __atomic_store_n(&g_lent_mod[g_nlent_mod].size, n, __ATOMIC_RELAXED);
        __atomic_store_n(&g_nlent_mod, g_nlent_mod + 1, __ATOMIC_RELAXED);
    } else {
        for (unsigned i = 0; i < g_nlent_mod; i++)
            if (g_lent_mod[i].src == src && g_lent_mod[i].size == n) {
                unsigned last = g_nlent_mod - 1;
                __atomic_store_n(&g_lent_mod[i].src, g_lent_mod[last].src, __ATOMIC_RELAXED);
                __atomic_store_n(&g_lent_mod[i].size, g_lent_mod[last].size, __ATOMIC_RELAXED);
                __atomic_store_n(&g_nlent_mod, last, __ATOMIC_RELAXED);
                break;
            }
    }
    __atomic_store_n(&g_lent_mod_seq, seq + 2, __ATOMIC_SEQ_CST);
}

static void lent_set(uint64_t src, uint64_t n) {   // under lock
    uint64_t p0, p1;
    if (pages_of(src, n, &p0, &p1))
        for (uint64_t q = p0; q <= p1; q++) bit_set(g_lent, q);
    else if (module_at(src) >= 0)
        lent_mod_change(src, n, 1);
}

static void lent_clear(uint64_t src, uint64_t n) {   // under lock, the source already out of stack_maps
    uint64_t p0, p1;
    if (!pages_of(src, n, &p0, &p1)) {
        if (module_at(src) >= 0) lent_mod_change(src, n, 0);
        return;
    }
    for (uint64_t q = p0; q <= p1; q++) {
        int still = 0;
        for (unsigned i = 0; i < nstack_maps && !still; i++)
            still = stack_maps[i].src && overlaps(page_addr(q), PAGE, stack_maps[i].src, stack_maps[i].size);
        if (!still) bit_clear(g_lent, q);
    }
}

static int page_move_src(int code, uint64_t src, uint64_t n, uint32_t *state) {   // under lock
    *state = MEM_NORMAL;
    int normal = inside(src, n, REGIONS[R_HEAP].base, heap_size) || (in_reg(src, n, R_ALIAS) && alias_mapped(src, n));
    if (normal) return 1;
    if (code) return 0;   // code memory comes from Normal memory only (mesosphere: KMemoryState_FlagCanCodeAlias)
    // module data: every page read-write and not permission-locked (Horizon checks perm RW, attributes none)
    int mi = module_data(src, n);
    int ok = mi >= 0;
    for (uint64_t p = 0; ok && p < n; p += PAGE) ok = page_perm(&mods[mi], src - mods[mi].base + p) == MEM_PERM_RW;
    *state = MEM_CODEDATA;
    return ok;
}

static int page_move_dst(int code, uint64_t dst, uint64_t n) {   // under lock
    if (!code) return in_reg(dst, n, R_STACK);
    return inside(dst, n, mods_lo, mods_hi - mods_lo) && module_at(dst) < 0 && module_at(dst + n - 1) < 0;
}

static uint32_t page_move(int unmap, int code, uint64_t dst, uint64_t src, uint64_t n) {
    if ((dst | src) & (PAGE - 1)) return R_INVALID_ADDRESS;
    if (!n || (n & (PAGE - 1))) return R_INVALID_SIZE;
    plat_mutex_lock(&g_lock);
    uint32_t r = R_OK, src_state;
    if (!page_move_dst(code, dst, n)) {
        r = R_INVALID_MEMORY_REGION;
        goto out;
    }
    if (!page_move_src(code, src, n, &src_state)) {
        r = R_INVALID_CURRENT_MEMORY;
        goto out;
    }
    unsigned found = nstack_maps;
    for (unsigned i = 0; i < nstack_maps; i++)
        if (stack_maps[i].kind <= SM_CODE && stack_maps[i].dst == dst && stack_maps[i].src == src &&
            stack_maps[i].size == n)
            found = i;
    if (unmap) {
        if (found == nstack_maps) {
            r = R_INVALID_CURRENT_MEMORY;
            goto out;
        }
        must(plat_mem_protect(src, n, PLAT_PROT_RW), "moved pages' source", src, n);
        memcpy((void *)(uintptr_t)src, (const void *)(uintptr_t)dst, n);
        must(plat_mem_decommit(dst, n), "moved pages", dst, n);
        stack_maps[found] = stack_maps[--nstack_maps];
        lent_clear(src, n);
    } else {
        if (nstack_maps == MAX_STACK_MAPS) {
            r = R_OUT_OF_RESOURCE;
            goto out;
        }
        for (unsigned i = 0; i < nstack_maps; i++)
            if (overlaps(dst, n, stack_maps[i].dst, stack_maps[i].size) ||
                overlaps(src, n, stack_maps[i].src, stack_maps[i].size)) {
                r = R_INVALID_CURRENT_MEMORY;
                goto out;
            }
        for (unsigned i = 0; i < nshm_maps; i++)
            if (overlaps(dst, n, shm_maps[i].addr, shm_maps[i].size)) {
                r = R_INVALID_CURRENT_MEMORY;
                goto out;
            }
        // the source may be lazily uncommitted; commit it here, under the lock, where a fault would also be served
        must(commit(src, n), "moved pages' source", src, n);
        must(commit(dst, n), "moved pages", dst, n);
        memcpy((void *)(uintptr_t)dst, (const void *)(uintptr_t)src, n);
        lent_set(src, n);
        must(plat_mem_protect(src, n, PLAT_PROT_NONE), "moved pages' source", src, n);
        stack_maps[nstack_maps++] = (StackMap){dst, src, n, src_state, code ? SM_CODE : SM_STACK, 0};
    }
out:
    plat_mutex_unlock(&g_lock);
    return r;
}

uint32_t mem_map(uint64_t dst, uint64_t src, uint64_t n) { return page_move(0, 0, dst, src, n); }

// The main thread's stack, which the kernel maps itself (state Stack) at the top of the stack region. doc:
// docs/dev/reference/memory.md#stack-moves
uint64_t mem_map_main_stack(uint64_t n) {
    n = align_up(n, PAGE);
    uint64_t dst = REGIONS[R_STACK].base + REGIONS[R_STACK].size - n;
    plat_mutex_lock(&g_lock);
    must(commit(dst, n), "main thread stack", dst, n);
    stack_maps[nstack_maps++] = (StackMap){dst, 0, n, 0, SM_STACK, 0};
    plat_mutex_unlock(&g_lock);
    return dst + n;
}
uint32_t mem_unmap(uint64_t dst, uint64_t src, uint64_t n) { return page_move(1, 0, dst, src, n); }

// ---- code memory (ro's MapProcessCodeMemory). The NRO and its .bss buffer move into the NRO's slot by copy, like a
// stack; the caller then seals the slot as a module (mem_module_seal, alias = 1). doc:
// docs/dev/reference/memory.md#code-memory
uint32_t mem_map_code(uint64_t dst, uint64_t src, uint64_t n) { return page_move(0, 1, dst, src, n); }

// ---- 0x13/0x14 MapSharedMemory, UnmapSharedMemory: the pages and the books. Horizon maps state Shared only inside
// the ASLR region and outside the heap and alias regions (mesosphere KPageTableBase::CanContain), on free pages; here
// the free pages there are the stack region's and the map region's. The host keeps one copy of the object's bytes per
// mapping (core/kernel writes host updates to each); a guest write is seen by that mapping only.
// doc: docs/dev/reference/memory.md#shared-memory
static int shm_free(uint64_t a, uint64_t n) {   // under lock
    if (!in_reg(a, n, R_STACK) && !in_reg(a, n, R_MAP)) return 0;
    for (unsigned i = 0; i < nstack_maps; i++)
        if (overlaps(a, n, stack_maps[i].dst, stack_maps[i].size)) return 0;
    for (unsigned i = 0; i < nshm_maps; i++)
        if (overlaps(a, n, shm_maps[i].addr, shm_maps[i].size)) return 0;
    return 1;
}

uint32_t mem_map_shared(uint64_t a, uint64_t n, uint32_t perm, const void *contents) {
    if (a & (PAGE - 1)) return R_INVALID_ADDRESS;
    if (!n || (n & (PAGE - 1))) return R_INVALID_SIZE;
    if (a + n < a) return R_INVALID_CURRENT_MEMORY;
    if (a < AS_BASE || a + n > AS_END || overlaps(a, n, REGIONS[R_HEAP].base, REGIONS[R_HEAP].size) ||
        overlaps(a, n, REGIONS[R_ALIAS].base, REGIONS[R_ALIAS].size))
        return R_INVALID_MEMORY_REGION;
    plat_mutex_lock(&g_lock);
    uint32_t r = R_OK;
    if (!shm_free(a, n)) r = R_INVALID_CURRENT_MEMORY;
    else if (nshm_maps == MAX_SHM_MAPS) r = R_OUT_OF_RESOURCE;
    if (!r) {
        must(commit(a, n), "shared memory", a, n);
        memcpy((void *)(uintptr_t)a, contents, n);
        if (perm != MEM_PERM_RW) must(plat_mem_protect(a, n, PLAT_PROT_READ), "shared memory", a, n);
        shm_maps[nshm_maps++] = (ShmMap){a, n, perm, 0};
    }
    plat_mutex_unlock(&g_lock);
    rt_log("memory: MapSharedMemory %#llx+%#llx perm %u -> %#x", (unsigned long long)a, (unsigned long long)n, perm, r);
    return r;
}

uint32_t mem_unmap_shared(uint64_t a, uint64_t n, void *contents) {
    if (a & (PAGE - 1)) return R_INVALID_ADDRESS;
    if (!n || (n & (PAGE - 1))) return R_INVALID_SIZE;
    plat_mutex_lock(&g_lock);
    uint32_t r = R_INVALID_CURRENT_MEMORY;
    for (unsigned i = 0; i < nshm_maps; i++)
        if (shm_maps[i].addr == a && shm_maps[i].size == n) {
            memcpy(contents, (const void *)(uintptr_t)a, n);
            must(plat_mem_decommit(a, n), "shared memory unmap", a, n);
            shm_maps[i] = shm_maps[--nshm_maps];
            r = R_OK;
            break;
        }
    plat_mutex_unlock(&g_lock);
    return r;
}

void mem_shared_write(uint64_t a, const void *src, uint64_t n) {
    plat_mutex_lock(&g_lock);
    for (unsigned i = 0; i < nshm_maps; i++)
        if (inside(a, n, shm_maps[i].addr, shm_maps[i].size)) {
            const ShmMap *m = &shm_maps[i];
            int closed = m->perm != MEM_PERM_RW && !m->open;
            if (closed) must(plat_mem_protect(m->addr, m->size, PLAT_PROT_RW), "shared memory", a, n);
            memcpy((void *)(uintptr_t)a, src, n);
            if (closed) must(plat_mem_protect(m->addr, m->size, PLAT_PROT_READ), "shared memory", a, n);
            break;
        }
    plat_mutex_unlock(&g_lock);
}

// A run of host writes into a mapping the guest may only read: the pages are made writable once for the whole run
// (open 1) and read-only again at its end (open 0), instead of twice per write. A protection change is a system call
// that interrupts every processor the process runs on: hid's sampler made about a hundred a round, 250 rounds a
// second. doc: docs/dev/reference/kernel.md#shared-memory
void mem_shared_open(uint64_t a, int open) {
    plat_mutex_lock(&g_lock);
    for (unsigned i = 0; i < nshm_maps; i++) {
        ShmMap *m = &shm_maps[i];
        if (m->addr != a || m->perm == MEM_PERM_RW || m->open == (open != 0)) continue;
        must(plat_mem_protect(m->addr, m->size, open ? PLAT_PROT_RW : PLAT_PROT_READ), "shared memory", a, m->size);
        m->open = open != 0;
    }
    plat_mutex_unlock(&g_lock);
}

// ---- transfer memory (0x15 CreateTransferMemory, 0x51 MapTransferMemory, 0x52 UnmapTransferMemory): the pages and
// the books; the object and its checks are the kernel's (kern_transfer.c). Horizon locks the owner's pages with the
// permission the owner keeps (KPageTableBase::LockForTransferMemory: attribute Locked) and maps the same pages
// elsewhere with state Transfered. The host cannot alias a page at two addresses cheaply, so a mapping is a copy and
// the copy goes back at the unmapping, as a moved stack's does; that is the same memory only while the owner cannot
// touch its pages, so an owner permission other than None is refused here (the kernel reports it).
// doc: docs/dev/reference/memory.md#transfer-memory
static int sm_find(int kind, uint64_t dst, uint64_t src, uint64_t n) {   // under lock; -1 when absent
    for (unsigned i = 0; i < nstack_maps; i++)
        if (stack_maps[i].kind == kind && stack_maps[i].src == src && stack_maps[i].size == n &&
            (kind != SM_TM_MAP || stack_maps[i].dst == dst))
            return (int)i;
    return -1;
}

uint32_t mem_transfer_lock(uint64_t a, uint64_t n, uint32_t owner_perm) {
    if (a & (PAGE - 1)) return R_INVALID_ADDRESS;
    if (!n || (n & (PAGE - 1))) return R_INVALID_SIZE;
    if (a + n < a) return R_INVALID_CURRENT_MEMORY;
    if (owner_perm != MEM_PERM_NONE) return R_NOT_IMPLEMENTED;
    plat_mutex_lock(&g_lock);
    uint32_t r = R_OK;
    // Normal read-write memory only: the heap or mapped alias pages (mesosphere: KMemoryState_FlagCanTransfer)
    if (!(inside(a, n, REGIONS[R_HEAP].base, heap_size) || (in_reg(a, n, R_ALIAS) && alias_mapped(a, n))))
        r = R_INVALID_CURRENT_MEMORY;
    for (unsigned i = 0; !r && i < nstack_maps; i++)
        if (stack_maps[i].src && overlaps(a, n, stack_maps[i].src, stack_maps[i].size)) r = R_INVALID_CURRENT_MEMORY;
    if (!r && nstack_maps == MAX_STACK_MAPS) r = R_OUT_OF_RESOURCE;
    if (!r) {
        must(commit(a, n), "transfer memory", a, n);   // lazily committed heap pages
        lent_set(a, n);   // its mapping (SM_TM_MAP) has the same source: covered by this one
        must(plat_mem_protect(a, n, PLAT_PROT_NONE), "transfer memory", a, n);
        stack_maps[nstack_maps++] = (StackMap){0, a, n, MEM_NORMAL, SM_TM_LOCK, 0};
    }
    plat_mutex_unlock(&g_lock);
    return r;
}

static void tm_unlock_locked(int li) {
    StackMap *l = &stack_maps[li];
    uint64_t src = l->src, n = l->size;
    must(plat_mem_protect(src, n, PLAT_PROT_RW), "transfer memory", src, n);
    stack_maps[li] = stack_maps[--nstack_maps];
    lent_clear(src, n);
}

void mem_transfer_unlock(uint64_t a, uint64_t n) {
    plat_mutex_lock(&g_lock);
    int li = sm_find(SM_TM_LOCK, 0, a, n);
    if (li >= 0) {
        int mapped = 0;
        for (unsigned i = 0; i < nstack_maps; i++) mapped |= stack_maps[i].kind == SM_TM_MAP && stack_maps[i].src == a;
        if (mapped) stack_maps[li].closing = 1;   // the mapping still holds the pages: unlocked at its unmapping
        else tm_unlock_locked(li);
    }
    plat_mutex_unlock(&g_lock);
}

uint32_t mem_transfer_map(uint64_t dst, uint64_t src, uint64_t n) {
    if (dst & (PAGE - 1)) return R_INVALID_ADDRESS;
    if (!n || (n & (PAGE - 1))) return R_INVALID_SIZE;
    if (dst + n < dst) return R_INVALID_CURRENT_MEMORY;
    if (!in_reg(dst, n, R_STACK) && !in_reg(dst, n, R_MAP)) return R_INVALID_MEMORY_REGION;
    plat_mutex_lock(&g_lock);
    uint32_t r = R_OK;
    if (sm_find(SM_TM_LOCK, 0, src, n) < 0) r = R_INVALID_STATE;
    else if (!shm_free(dst, n)) r = R_INVALID_CURRENT_MEMORY;
    else if (nstack_maps == MAX_STACK_MAPS) r = R_OUT_OF_RESOURCE;
    if (!r) {
        must(commit(dst, n), "transfer memory mapping", dst, n);
        must(plat_mem_protect(src, n, PLAT_PROT_RW), "transfer memory", src, n);
        memcpy((void *)(uintptr_t)dst, (const void *)(uintptr_t)src, n);
        must(plat_mem_protect(src, n, PLAT_PROT_NONE), "transfer memory", src, n);
        stack_maps[nstack_maps++] = (StackMap){dst, src, n, MEM_NORMAL, SM_TM_MAP, 0};
    }
    plat_mutex_unlock(&g_lock);
    rt_log("memory: MapTransferMemory %#llx+%#llx from %#llx -> %#x", (unsigned long long)dst, (unsigned long long)n,
           (unsigned long long)src, r);
    return r;
}

uint32_t mem_transfer_unmap(uint64_t dst, uint64_t src, uint64_t n) {
    plat_mutex_lock(&g_lock);
    int mi = sm_find(SM_TM_MAP, dst, src, n);
    uint32_t r = mi < 0 ? R_INVALID_CURRENT_MEMORY : R_OK;
    if (!r) {
        must(plat_mem_protect(src, n, PLAT_PROT_RW), "transfer memory", src, n);
        memcpy((void *)(uintptr_t)src, (const void *)(uintptr_t)dst, n);
        must(plat_mem_protect(src, n, PLAT_PROT_NONE), "transfer memory", src, n);
        must(plat_mem_decommit(dst, n), "transfer memory unmap", dst, n);
        stack_maps[mi] = stack_maps[--nstack_maps];
        int li = sm_find(SM_TM_LOCK, 0, src, n);
        if (li >= 0 && stack_maps[li].closing) tm_unlock_locked(li);
    }
    plat_mutex_unlock(&g_lock);
    return r;
}

// ---- 0x2C/0x2D MapPhysicalMemory, UnmapPhysicalMemory: only the still-unmapped pages of the range are mapped (and
// counted against the pool); mapped pages keep their contents. doc: docs/dev/reference/memory.md#physical-memory
static uint32_t alias_map(int unmap, uint64_t a, uint64_t n) {
    if (a & (PAGE - 1)) return R_INVALID_ADDRESS;
    if (!n || (n & (PAGE - 1))) return R_INVALID_SIZE;
    if (!in_reg(a, n, R_ALIAS)) return R_INVALID_MEMORY_REGION;
    uint64_t first = (a - REGIONS[R_ALIAS].base) / PAGE, count = n / PAGE;
    plat_mutex_lock(&g_lock);
    uint32_t r = R_OK;
    uint64_t k = 0;
    for (uint64_t i = 0; i < count; i++) k += unmap ? alias_pages[first + i] : !alias_pages[first + i];
    if (unmap) {
        for (unsigned i = 0; i < nstack_maps; i++)
            if (overlaps(a, n, stack_maps[i].src, stack_maps[i].size)) r = R_INVALID_CURRENT_MEMORY;
        if (!r) {
            ready_clear(a, n);
            must(plat_mem_decommit(a, n), "physical memory unmap", a, n);
            memset(alias_pages + first, 0, count);
            alias_bytes -= k * PAGE;
        }
    } else if (k * PAGE + mem_pool_used() > POOL) {
        r = R_LIMIT_REACHED;   // the SDK turns LimitReached into its recoverable out-of-memory result
    } else {
        if (k) ready_clear(a, n);   // pages mapped now are committed on first touch: their chunks are not ready
        for (uint64_t i = 0; i < count; i++) __atomic_store_n(&alias_pages[first + i], 1, __ATOMIC_RELEASE);
        alias_bytes += k * PAGE;   // committed on first touch (mem_fault_retry)
    }
    uint64_t mapped_mib = alias_bytes >> 20;
    plat_mutex_unlock(&g_lock);
    if (r || g_trace_physical)
        rt_log("memory: %sMapPhysicalMemory %#llx+%#llx -> %#x (alias %llu MiB mapped)", unmap ? "Un" : "",
               (unsigned long long)a, (unsigned long long)n, r, (unsigned long long)mapped_mib);
    return r;
}

uint32_t mem_map_physical(uint64_t a, uint64_t n) { return alias_map(0, a, n); }
uint32_t mem_unmap_physical(uint64_t a, uint64_t n) { return alias_map(1, a, n); }

// ---- lazy commit
// The chunk is known committed (the fast check), unless pages of it changed since gen was read (ready_clear).
static void ready_set(uint64_t c, uint64_t gen) {
    bit_set(g_ready, c);
    if (__atomic_load_n(&g_unmap_gen, __ATOMIC_SEQ_CST) != gen) bit_clear(g_ready, c);
}

static int fault_commit(void *arg) {   // MEM_TRY_*; the books read again at each attempt: they may change meanwhile
    uint64_t addr = *(const uint64_t *)arg;
    uint64_t gen = __atomic_load_n(&g_unmap_gen, __ATOMIC_SEQ_CST);
    uint64_t hb = REGIONS[R_HEAP].base, hs = __atomic_load_n(&heap_size, __ATOMIC_ACQUIRE);
    if (addr - hb < hs) {
        uint64_t lo = (addr - hb) & ~(CHUNK - 1), hi = lo + CHUNK < hs ? lo + CHUNK : hs;
        int ok = plat_mem_commit(hb + lo, hi - lo);
        if (!ok) return plat_mem_short() ? MEM_TRY_SHORT : MEM_TRY_FAILED;
        if (hi - lo == CHUNK) ready_set(lo / CHUNK, gen);   // the heap's chunks come first
        return MEM_TRY_OK;
    }
    uint64_t ab = REGIONS[R_ALIAS].base;
    if (addr - ab < REGIONS[R_ALIAS].size) {
        uint64_t p = (addr - ab) / PAGE;
        if (!__atomic_load_n(&alias_pages[p], __ATOMIC_ACQUIRE)) return MEM_TRY_FAILED;
        uint64_t c0 = p & ~(CHUNK / PAGE - 1), lo = p, hi = p + 1;
        while (lo > c0 && __atomic_load_n(&alias_pages[lo - 1], __ATOMIC_ACQUIRE)) lo--;
        while (hi < c0 + CHUNK / PAGE && __atomic_load_n(&alias_pages[hi], __ATOMIC_ACQUIRE)) hi++;
        int ok = plat_mem_commit(ab + lo * PAGE, (hi - lo) * PAGE);
        if (!ok) return plat_mem_short() ? MEM_TRY_SHORT : MEM_TRY_FAILED;
        // ready only when this run holds every mapped page of the chunk (another run would still be uncommitted)
        int all = 1;
        for (uint64_t q = c0; all && q < c0 + CHUNK / PAGE; q++)
            all = (q >= lo && q < hi) || !__atomic_load_n(&alias_pages[q], __ATOMIC_ACQUIRE);
        if (all) ready_set((HEAP_PAGES + c0) / CHUNK_PAGES, gen);
        return MEM_TRY_OK;
    }
    return MEM_TRY_FAILED;
}

int mem_fault_retry(uint64_t addr) { return mem_wait("a first use of the game's memory", CHUNK, fault_commit, &addr); }

// 1: [a, a+n) is heap, mapped alias or module memory the guest may use that way, committed; -1: the books decide.
static int fast_ok(uint64_t a, uint64_t n, int write) {
    uint64_t p0, p1;
    if (!pages_of(a, n, &p0, &p1)) {   // a module's pages: committed when loaded, never lazily
        uint64_t seq = __atomic_load_n(&g_lent_mod_seq, __ATOMIC_ACQUIRE);
        if (seq & 1) return -1;   // changing, or more lent ranges than listed (~0)
        int count = __atomic_load_n(&nmods, __ATOMIC_ACQUIRE), i = 0;
        while (i < count && a - mods[i].base >= mods[i].size) i++;
        if (i == count || n > mods[i].size - (a - mods[i].base)) return -1;
        const Module *m = &mods[i];
        for (uint64_t off = (a - m->base) & ~(PAGE - 1); off < a + n - m->base; off += PAGE) {
            unsigned perm = off < m->data_off ? page_perm(m, off)
                                              : __atomic_load_n(&m->perm[(off - m->data_off) / PAGE], __ATOMIC_RELAXED);
            if (!(perm & (write ? 2 : 1))) return -1;
        }
        unsigned nl = __atomic_load_n(&g_nlent_mod, __ATOMIC_RELAXED);
        for (unsigned k = 0; k < nl && k < MAX_LENT_MOD; k++)
            if (overlaps(a, n, __atomic_load_n(&g_lent_mod[k].src, __ATOMIC_RELAXED),
                         __atomic_load_n(&g_lent_mod[k].size, __ATOMIC_RELAXED)))
                return -1;
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        return __atomic_load_n(&g_lent_mod_seq, __ATOMIC_RELAXED) == seq ? 1 : -1;
    }
    if (p0 < HEAP_PAGES) {   // the heap: Normal, read-write up to its size
        if (p1 >= __atomic_load_n(&heap_size, __ATOMIC_ACQUIRE) / PAGE) return -1;
    } else {                 // the alias region: Normal, read-write where mapped
        for (uint64_t q = p0; q <= p1; q++)
            if (!__atomic_load_n(&alias_pages[q - HEAP_PAGES], __ATOMIC_ACQUIRE)) return -1;
    }
    for (uint64_t q = p0; q <= p1; q++)
        if (bit_get(g_lent, q)) return -1;
    for (uint64_t c = p0 / CHUNK_PAGES; c <= p1 / CHUNK_PAGES; c++)   // commit now rather than fault in a host copy
        if (!bit_get(g_ready, c)) {
            uint64_t lo = page_addr(c * CHUNK_PAGES);
            mem_fault_retry(lo > a ? lo : a);
        }
    return 1;
}

static void check_mode(void *ctx, const char *key, const char *value) {
    (void)ctx, (void)key;
    int fast = !value || strcmp(value, "books");
    if (value && *value && strcmp(value, "fast") && strcmp(value, "books"))
        rt_say("memory: --mem-check %s is not fast or books: fast", value);
    __atomic_store_n(&g_fast, fast, __ATOMIC_RELEASE);
    rt_log("memory: guest memory checks %s (mem-check, memory.md#the-fast-check)",
           fast ? "answer from the bitmaps where they can" : "always read the books");
}

int mem_guest_ok(uint64_t a, uint64_t n, int write) {
    if (!n) return 1;
    if (a + n < a) return 0;
    if (__atomic_load_n(&g_fast, __ATOMIC_ACQUIRE) && fast_ok(a, n, write) > 0) return 1;
    MemInfo mi;
    for (uint64_t p = a & ~(PAGE - 1); p < a + n;) {
        mem_query(p, &mi);
        int ok = mi.state != MEM_FREE && mi.state != MEM_INACCESSIBLE && (mi.perm & (write ? 2 : 1));
        if (!ok) return 0;
        uint64_t end = mi.base + mi.size < a + n ? mi.base + mi.size : a + n;
        if (mi.state == MEM_NORMAL)   // heap or alias: commit now rather than fault inside a host copy
            for (uint64_t q = p; q < end; q += CHUNK) mem_fault_retry(q);
        if (mi.state == MEM_NORMAL && end > p) mem_fault_retry(end - 1);
        p = mi.base + mi.size;
    }
    return 1;
}

// ---- 0x06 QueryMemory. doc: docs/dev/reference/memory.md#querymemory
// Inside the address space, what none of our regions covers belongs to the host and is answered as taken (state Code,
// RX), as mkw-recomp does, so the SDK never picks it for a mapping of its own.
static void taken_gap(uint64_t a, MemInfo *r) {
    uint64_t lo = AS_BASE, hi = AS_END;
    uint64_t b[NREG + 1], e[NREG + 1];
    for (int i = 0; i < NREG; i++) b[i] = REGIONS[i].base, e[i] = REGIONS[i].base + REGIONS[i].size;
    b[NREG] = mods_lo, e[NREG] = mods_hi;
    for (int i = 0; i <= NREG; i++) {
        if (e[i] <= a && e[i] > lo) lo = e[i];
        if (b[i] > a && b[i] < hi) hi = b[i];
    }
    *r = (MemInfo){.base = lo, .size = hi - lo, .state = MEM_CODE, .perm = MEM_PERM_RX};
}

static void query_module(int mi, uint64_t a, MemInfo *r) {
    const Module *m = &mods[mi];
    uint64_t off = (a - m->base) & ~(PAGE - 1), lo = off, hi = off + PAGE;
    unsigned perm = page_perm(m, off);
    int data = off >= m->data_off;
    uint64_t limit = data ? m->data_off : 0, end = data ? m->size : m->data_off;
    while (lo > limit && page_perm(m, lo - PAGE) == perm) lo -= PAGE;
    while (hi < end && page_perm(m, hi) == perm) hi += PAGE;
    uint32_t state = m->alias ? (data ? MEM_ALIASCODEDATA : MEM_ALIASCODE) : (data ? MEM_CODEDATA : MEM_CODE);
    *r = (MemInfo){.base = m->base + lo, .size = hi - lo, .state = state, .perm = perm & 7,
                   .attr = perm & MEM_ATTR_PERMISSION_LOCKED};
}

static void query_alias(uint64_t a, MemInfo *r) {
    uint64_t ab = REGIONS[R_ALIAS].base, n = REGIONS[R_ALIAS].size / PAGE, p = (a - ab) / PAGE;
    uint8_t v = alias_pages[p];
    uint64_t s = p, e = p + 1;
    while (s > 0 && alias_pages[s - 1] == v) s--;
    while (e < n && alias_pages[e] == v) e++;
    *r = (MemInfo){.base = ab + s * PAGE, .size = (e - s) * PAGE, .state = v ? MEM_NORMAL : MEM_FREE,
                   .perm = v ? MEM_PERM_RW : MEM_PERM_NONE};
}

static void clip_stack_maps(uint64_t a, MemInfo *r) {
    for (unsigned i = 0; i < nshm_maps; i++) {
        const ShmMap *m = &shm_maps[i];
        if (a - m->addr < m->size) {
            *r = (MemInfo){.base = m->addr, .size = m->size, .state = MEM_SHARED, .perm = m->perm};
            return;
        }
        if (r->state == MEM_FREE) {   // a free run ends at a shared mapping
            uint64_t b = m->addr, e = b + m->size, lo = r->base, hi = r->base + r->size;
            if (e <= a && e > lo) lo = e;
            if (b > a && b < hi) hi = b;
            r->base = lo;
            r->size = hi - lo;
        }
    }
    for (unsigned i = 0; i < nstack_maps; i++) {
        const StackMap *m = &stack_maps[i];
        if ((m->kind == SM_STACK || m->kind == SM_TM_MAP) && a - m->dst < m->size) {
            *r = (MemInfo){.base = m->dst, .size = m->size, .state = m->kind == SM_STACK ? MEM_STACK : MEM_TRANSFERED,
                           .perm = MEM_PERM_RW};
            return;
        }
        if (m->src && a - m->src < m->size) {
            *r = (MemInfo){.base = m->src, .size = m->size, .state = m->src_state, .perm = MEM_PERM_NONE,
                           .attr = MEM_ATTR_LOCKED};
            return;
        }
    }
    for (unsigned i = 0; i < nstack_maps; i++) {   // a run of free, normal or data pages ends at a moved stack
        const StackMap *m = &stack_maps[i];
        int has_dst = m->kind == SM_STACK || m->kind == SM_TM_MAP;
        uint64_t b = r->state == MEM_FREE && has_dst ? m->dst : r->state == m->src_state ? m->src : 0;
        uint64_t e = b + m->size;
        if (!b) continue;
        uint64_t lo = r->base, hi = r->base + r->size;
        if (e <= a && e > lo) lo = e;
        if (b > a && b < hi) hi = b;
        r->base = lo;
        r->size = hi - lo;
    }
}

void mem_query(uint64_t a, MemInfo *out) {
    MemInfo r;
    plat_mutex_lock(&g_lock);
    int mi;
    uint64_t hb = REGIONS[R_HEAP].base;
    if (a >= AS_END) {
        r = (MemInfo){.base = AS_END, .size = 0 - AS_END, .state = MEM_INACCESSIBLE};
    } else if (a < AS_BASE) {
        r = (MemInfo){.base = 0, .size = AS_BASE, .state = MEM_INACCESSIBLE};
    } else if (in_reg(a, 1, R_HEAP)) {
        if (a < hb + heap_size) r = (MemInfo){.base = hb, .size = heap_size, .state = MEM_NORMAL, .perm = MEM_PERM_RW};
        else r = (MemInfo){.base = hb + heap_size, .size = REGIONS[R_HEAP].size - heap_size, .state = MEM_FREE};
    } else if (in_reg(a, 1, R_ALIAS)) {
        query_alias(a, &r);
    } else if (in_reg(a, 1, R_STACK) || in_reg(a, 1, R_MAP)) {
        int k = in_reg(a, 1, R_STACK) ? R_STACK : R_MAP;
        r = (MemInfo){.base = REGIONS[k].base, .size = REGIONS[k].size, .state = MEM_FREE};
    } else if ((mi = module_at(a)) >= 0) {
        query_module(mi, a, &r);
    } else if (in_reg(a, 1, R_KERNEL)) {
        r = (MemInfo){.base = REGIONS[R_KERNEL].base, .size = REGIONS[R_KERNEL].size, .state = MEM_THREADLOCAL,
                      .perm = MEM_PERM_RW};
    } else if (in_reg(a, 1, R_HOSTFN) || (a >= mods_lo && a < mods_hi)) {
        uint64_t b = in_reg(a, 1, R_HOSTFN) ? REGIONS[R_HOSTFN].base : mods_lo;
        uint64_t s = in_reg(a, 1, R_HOSTFN) ? REGIONS[R_HOSTFN].size : mods_hi - mods_lo;
        r = (MemInfo){.base = b, .size = s, .state = MEM_INACCESSIBLE};
        if (b == mods_lo)   // the unused rest of the modules' window: between images, say where the next one starts
            for (int i = 0; i < nmods; i++) {
                if (mods[i].base > a && mods[i].base < r.base + r.size) r.size = mods[i].base - r.base;
                if (mods[i].base + mods[i].size <= a && mods[i].base + mods[i].size > r.base) {
                    r.size -= mods[i].base + mods[i].size - r.base;
                    r.base = mods[i].base + mods[i].size;
                }
            }
    } else {
        taken_gap(a, &r);
    }
    clip_stack_maps(a, &r);
    plat_mutex_unlock(&g_lock);
    *out = r;
}

// ---- GetInfo memory ids. doc: docs/dev/reference/memory.md#getinfo
static uint64_t image_bytes(void) {   // an NRO's pages are the game's heap pages: counted there
    uint64_t n = 0;
    for (int i = 0; i < nmods; i++) n += mods[i].alias ? 0 : mods[i].size;
    return n;
}

uint64_t mem_pool_size(void) { return POOL; }
uint64_t mem_pool_used(void) { return image_bytes() + __atomic_load_n(&heap_size, __ATOMIC_RELAXED) + alias_bytes; }

int mem_info(uint32_t id, uint64_t *out) {
    uint64_t v;
    switch (id) {
    case 2: v = REGIONS[R_ALIAS].base; break;
    case 3: v = REGIONS[R_ALIAS].size; break;
    case 4: v = REGIONS[R_HEAP].base; break;
    case 5: v = REGIONS[R_HEAP].size; break;
    case 6: case 21: v = POOL; break;         // TotalMemorySize, TotalNonSystemMemorySize
    case 7: case 22:                          // UsedMemorySize, UsedNonSystemMemorySize
        plat_mutex_lock(&g_lock);
        v = mem_pool_used();
        plat_mutex_unlock(&g_lock);
        break;
    case 12: v = AS_BASE; break;              // AslrRegionAddress / Size: the whole 39-bit space
    case 13: v = AS_END - AS_BASE; break;
    case 14: v = REGIONS[R_STACK].base; break;
    case 15: v = REGIONS[R_STACK].size; break;
    case 16: v = SYSTEM_RESOURCE; break;      // SystemResourceSizeTotal
    case 17: v = 0x10000; break;              // SystemResourceSizeUsed: the kernel's page tables, not modelled
    case 28: v = 0; break;                    // AliasRegionExtraSize
    // Switch 2 ids (mkw-recomp, after eden-nx2's notes): 29/30 a region after the alias region, empty; 31/32 remote
    // memory of the graphics server, none; 33 the page granule nn::os's address manager checks ranges against.
    case 29: v = REGIONS[R_ALIAS].base + REGIONS[R_ALIAS].size; break;
    case 30: case 31: case 32: v = 0; break;
    case 33: v = PAGE; break;
    default: return 0;
    }
    *out = v;
    return 1;
}

// ---- kernel region: thread local regions and other guest-visible kernel pages. A bump allocator with a free list
// per size: threads come and go, their regions are reused. doc: docs/dev/reference/memory.md#kernel-pages
typedef struct KFree { struct KFree *next; uint64_t size; } KFree;
static KFree *kfree_list;
static uint64_t kbump;

uint64_t mem_kernel_alloc(uint64_t size) {
    size = align_up(size, 0x200);
    plat_mutex_lock(&g_lock);
    uint64_t a = 0;
    for (KFree **p = &kfree_list; *p; p = &(*p)->next)
        if ((*p)->size == size) {
            a = (uint64_t)(uintptr_t)*p;
            *p = (*p)->next;
            break;
        }
    if (!a) {
        uint64_t base = REGIONS[R_KERNEL].base;
        if (kbump + size > REGIONS[R_KERNEL].size) {
            plat_mutex_unlock(&g_lock);
            return 0;
        }
        a = base + kbump;
        uint64_t c0 = a & ~(PAGE - 1), c1 = align_up(a + size, PAGE);
        must(commit(c0, c1 - c0), "kernel region", c0, c1 - c0);
        kbump += size;
    }
    memset((void *)(uintptr_t)a, 0, size);
    plat_mutex_unlock(&g_lock);
    return a;
}

void mem_kernel_free(uint64_t a, uint64_t size) {
    if (!a) return;
    size = align_up(size, 0x200);
    plat_mutex_lock(&g_lock);
    KFree *f = (KFree *)(uintptr_t)a;
    f->next = kfree_list;
    f->size = size;
    kfree_list = f;
    plat_mutex_unlock(&g_lock);
}
