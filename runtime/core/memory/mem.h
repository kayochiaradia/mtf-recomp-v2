// The guest address space: its regions, the memory SVCs' semantics (heap, permissions, stack moves, physical memory
// in the alias region, QueryMemory, GetInfo's memory ids) and the kernel's own guest-visible pages (TLS).
// doc: docs/dev/reference/memory.md
#pragma once
#include <stdint.h>

// Horizon memory states, permissions and attributes (svc::MemoryState, MemoryPermission, MemoryAttribute).
enum { MEM_FREE = 0, MEM_CODE = 3, MEM_CODEDATA = 4, MEM_NORMAL = 5, MEM_SHARED = 6, MEM_ALIASCODE = 8,
       MEM_ALIASCODEDATA = 9, MEM_STACK = 0xB, MEM_THREADLOCAL = 0xC, MEM_TRANSFERED = 0xD,
       MEM_INACCESSIBLE = 0x10 };
enum { MEM_PERM_NONE = 0, MEM_PERM_R = 1, MEM_PERM_RW = 3, MEM_PERM_RX = 5 };
enum { MEM_ATTR_LOCKED = 1, MEM_ATTR_PERMISSION_LOCKED = 16 };

// svc::MemoryInfo as svcQueryMemory writes it (0x28 bytes).
typedef struct {
    uint64_t base, size;
    uint32_t state, attr, perm, ipc_refs, device_refs, pad;
} MemInfo;
_Static_assert(sizeof(MemInfo) == 0x28, "MemoryInfo");

typedef struct { uint64_t base, size; } MemRange;

// Reserves every region (the modules' window [mods_lo, mods_hi) included) at its fixed address. 1 on success; on
// failure the log names the region and what holds it.
int mem_init(uint64_t mods_lo, uint64_t mods_hi);
// --vk-pool-run-break 1 (Windows): each region is reserved as adjacent host reservations of this size, so a host query
// of a committed address ends within it. 16 MiB: process exit grows with the square of the reservation count (2 MiB
// pieces, 71,000 reservations: 0.25 s with pages committed in every region, 19 s when a region has none).
// doc: docs/dev/reference/memory.md#bounded-reservations
#define MEM_RUN_BREAK_PIECE (16ull << 20)
void mem_blocks_report(void);   // the end-of-run line: pairs of pieces split, fallbacks (pairs kept whole)
// The memory account's rows of the heap and the alias region (base/mem_account.h): parts of them are named by others.
#define MEM_ROW_HEAP "guest heap"
#define MEM_ROW_ALIAS "guest alias region (memory the game maps)"
MemRange mem_region(const char *name);   // "aslr", "alias", "heap", "stack", "kernel", "map", "hostfn"

// Modules: the loader commits an image read-write, fills it, then seals it (text RX, rodata R, data+bss RW). An
// NSO's pages are Code / CodeData; an NRO's (alias = 1) AliasCode / AliasCodeData, its pages being the game's own
// (mem_map_code), so they are not counted against the pool a second time.
int mem_module_commit(uint64_t base, uint64_t size);
void mem_module_seal(const char *name, uint64_t base, uint64_t text_end, uint64_t data_off, uint64_t size,
                     int alias);
// ro's MapProcessCodeMemory: the pages of [src, src+n) (the game's heap or alias memory, Normal and read-write)
// appear at dst inside a module slot; the source stays Normal but Locked with no permission until unmapped (as a
// moved stack's). doc: docs/dev/reference/memory.md#code-memory
uint32_t mem_map_code(uint64_t dst, uint64_t src, uint64_t n);

// SVCs (result codes of core/base/result.h)
uint32_t mem_set_heap_size(uint64_t size, uint64_t *addr);                   // 0x01
uint32_t mem_set_permission(uint64_t a, uint64_t n, uint32_t perm);           // 0x02
uint32_t mem_set_attribute(uint64_t a, uint64_t n, uint32_t mask, uint32_t attr);   // 0x03
uint32_t mem_map(uint64_t dst, uint64_t src, uint64_t n);                     // 0x04
uint32_t mem_unmap(uint64_t dst, uint64_t src, uint64_t n);                   // 0x05
uint64_t mem_map_main_stack(uint64_t n);   // the kernel's own stack mapping for the main thread; returns its top
void mem_query(uint64_t a, MemInfo *out);                                     // 0x06
// 0x13/0x14 for the kernel's shared memory objects: the pages at a get contents (n bytes) and the guest permission;
// unmapping gives the pages' contents back (the guest may have written them). The object and its checks are the
// kernel's (handle, size, permission against the object's).
uint32_t mem_map_shared(uint64_t a, uint64_t n, uint32_t perm, const void *contents);
uint32_t mem_unmap_shared(uint64_t a, uint64_t n, void *contents);
void mem_shared_open(uint64_t a, int open);   // a run of mem_shared_write into the mapping at a: writable once
void mem_shared_write(uint64_t a, const void *src, uint64_t n);   // host writes into a mapped shared page range
// 0x15/0x51/0x52 for the kernel's transfer memory objects: the owner's pages [a, a+n) locked with the permission it
// keeps (None only: R_NOT_IMPLEMENTED otherwise), mapped at dst (state Transfered, read-write) as a copy that goes back
// at the unmapping; unlocking while mapped waits for the unmapping. doc: docs/dev/reference/memory.md#transfer-memory
uint32_t mem_transfer_lock(uint64_t a, uint64_t n, uint32_t owner_perm);
void mem_transfer_unlock(uint64_t a, uint64_t n);
uint32_t mem_transfer_map(uint64_t dst, uint64_t src, uint64_t n);
uint32_t mem_transfer_unmap(uint64_t dst, uint64_t src, uint64_t n);
uint32_t mem_map_physical(uint64_t a, uint64_t n);                            // 0x2C
uint32_t mem_unmap_physical(uint64_t a, uint64_t n);                          // 0x2D
int mem_info(uint32_t id, uint64_t *out);   // GetInfo's memory ids; 0 when id is not one of them

// The kernel's guest-visible pages (thread local regions): zeroed, read-write, state ThreadLocal.
uint64_t mem_kernel_alloc(uint64_t size);
void mem_kernel_free(uint64_t a, uint64_t size);

// Host code about to touch guest memory it was handed (IPC buffers): 1 when every page of [a, a+n) is mapped
// read-write (or readable, write = 0) in the guest's books. Commits lazily mapped pages, so no fault follows.
int mem_guest_ok(uint64_t a, uint64_t n, int write);

// The fault hook (platform.h): a first touch of a lazily committed page of the heap or the alias region.
int mem_fault_retry(uint64_t addr);

// Pool accounting, for the log and tests.
uint64_t mem_pool_size(void);
uint64_t mem_pool_used(void);
