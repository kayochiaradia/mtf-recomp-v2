// Device memory: 64 MiB blocks per memory type, carved first-fit (an allocation of 16 MiB or more gets its own), so a
// run makes a few dozen vkAllocateMemory calls instead of one per image; and the upload arenas, host-visible chunks a
// submission writes its banks and staging data into, reused once the GPU finished it.
// doc: docs/dev/reference/vk-memory.md
#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "base/mem_account.h"
#include "vk_int.h"

enum { BLOCK = 64u << 20, DEDICATED = 16u << 20, MAX_BLOCKS = 256, MAX_FREE = 512 };

typedef struct { VkDeviceSize off, size; } Range;
typedef struct {
    VkDeviceMemory mem;
    uint32_t type;
    void *map;
    VkDeviceSize used;
    Range free[MAX_FREE];
    int nfree;
} Block;

static Block g_blocks[MAX_BLOCKS];
static int g_nblocks;
static PlatMutex g_lock;
static uint64_t g_device_bytes, g_dedicated;
// --vk-mem-trim: memory the back end no longer uses goes back to the system during the run (an empty block, an upload
// arena chunk idle for TRIM_IDLE_NS); 0 keeps everything until the end of the run, as before.
// doc: docs/dev/reference/vk-memory.md#giving-memory-back
static int g_trim = -1;
static uint64_t g_blocks_freed, g_chunks_trimmed;
#define TRIM_IDLE_NS 10000000000ull   // a spare chunk not taken again for 10 s: a load's burst is over
#define TRIM_KEEP (32ull << 20)       // spare bytes per kind (banks, staging) kept whatever their age

static int trim_on(void) {
    int t = __atomic_load_n(&g_trim, __ATOMIC_RELAXED);
    if (t < 0) __atomic_store_n(&g_trim, t = (int)cfg_int("vk-mem-trim"), __ATOMIC_RELAXED);
    return t;
}

int vk_mem_trim_set(int on) {   // the setting's applier (vk_live.c); -1 only reads
    if (on >= 0 && __atomic_exchange_n(&g_trim, on, __ATOMIC_RELAXED) != on)
        rt_log("vk mem: giving memory back %s (vk-mem-trim); so far %llu upload arena chunks and %llu blocks given back",
               on ? "on" : "off", (unsigned long long)g_chunks_trimmed, (unsigned long long)g_blocks_freed);
    return trim_on();
}

int vk_mem_type(uint32_t bits, VkMemoryPropertyFlags want) {
    for (uint32_t i = 0; i < g_vk.memp.memoryTypeCount; i++)
        if ((bits >> i & 1) && (g_vk.memp.memoryTypes[i].propertyFlags & want) == want) return (int)i;
    return -1;
}

static int local_type(uint32_t type) {
    return (g_vk.memp.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) != 0;
}
static int heap_of(uint32_t type) { return (int)g_vk.memp.memoryTypes[type].heapIndex; }

// The account's row of the CPU's view of mapped device memory: the pages of a mapped block are in the process's
// address space, and the report's walk finds them there.
static MaRow map_row(uint32_t type) {
    return ma_row(MA_HOST, local_type(type) ? "Vulkan memory mapped: the GPU's own (through its BAR)"
                                            : "Vulkan memory mapped: host memory (staging, arenas)", NULL);
}

static int raw_alloc(VkDeviceSize size, uint32_t type, VkDeviceMemory *mem, void **map) {
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, size, type};
    if (vkAllocateMemory(g_vk.dev, &ai, NULL, mem) != VK_SUCCESS) return 0;
    *map = NULL;
    if (g_vk.memp.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) {
        VK_CHECK(vkMapMemory(g_vk.dev, *mem, 0, VK_WHOLE_SIZE, 0, map));
        ma_range(map_row(type), (uint64_t)(uintptr_t)*map, size);
    }
    if (local_type(type)) g_device_bytes += size;
    return 1;
}

static void raw_free(VkDeviceMemory mem, VkDeviceSize size, uint32_t type, void *map) {
    if (map) ma_range_gone((uint64_t)(uintptr_t)map);
    vkFreeMemory(g_vk.dev, mem, NULL);
    if (local_type(type)) g_device_bytes -= size;
}

// The free bytes inside the blocks, per heap: a row of the account measured at each report.
static void account_probe(void) {
    uint64_t free_bytes[VK_MAX_MEMORY_HEAPS] = {0};
    int has[VK_MAX_MEMORY_HEAPS] = {0};
    plat_mutex_lock(&g_lock);
    for (int i = 0; i < g_nblocks; i++)
        if (g_blocks[i].mem) free_bytes[heap_of(g_blocks[i].type)] += BLOCK - g_blocks[i].used, has[heap_of(g_blocks[i].type)] = 1;
    plat_mutex_unlock(&g_lock);
    for (int h = 0; h < MA_HEAPS; h++)
        if (has[h]) ma_set(ma_row(h, "free inside the back end's 64 MiB blocks", NULL), free_bytes[h], 0);
}

uint32_t vk_mem_budget(uint64_t usage[VK_MAX_MEMORY_HEAPS], uint64_t budget[VK_MAX_MEMORY_HEAPS]) {
    memset(usage, 0, sizeof(uint64_t) * VK_MAX_MEMORY_HEAPS), memset(budget, 0, sizeof(uint64_t) * VK_MAX_MEMORY_HEAPS);
    if (!g_vk.dev) return 0;
    if (g_vk.caps.memory_budget) {
        VkPhysicalDeviceMemoryBudgetPropertiesEXT b = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT};
        VkPhysicalDeviceMemoryProperties2 mp = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2, &b};
        vkGetPhysicalDeviceMemoryProperties2(g_vk.pd, &mp);
        for (uint32_t h = 0; h < g_vk.memp.memoryHeapCount; h++) usage[h] = b.heapUsage[h], budget[h] = b.heapBudget[h];
    }
    return g_vk.memp.memoryHeapCount;
}

static int account_heaps(MaHeap *out, int cap) {
    uint64_t usage[VK_MAX_MEMORY_HEAPS], budget[VK_MAX_MEMORY_HEAPS];
    int n = (int)vk_mem_budget(usage, budget);
    for (int h = 0; h < n && h < cap; h++)
        out[h] = (MaHeap){g_vk.memp.memoryHeaps[h].size, usage[h], budget[h],
                          (g_vk.memp.memoryHeaps[h].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0};
    return n < cap ? n : cap;
}

void vk_mem_account_start(void) {
    ma_probe(account_probe);
    ma_heaps(account_heaps);
}

static int block_take(Block *b, VkDeviceSize size, VkDeviceSize align, VkDeviceSize *off) {
    for (int i = 0; i < b->nfree; i++) {
        Range *r = &b->free[i];
        VkDeviceSize a = (r->off + align - 1) & ~(align - 1);
        if (a + size > r->off + r->size) continue;
        VkDeviceSize end = r->off + r->size;
        if (a > r->off && b->nfree < MAX_FREE) {   // keep the gap before the aligned start
            memmove(&b->free[i + 1], &b->free[i], sizeof *r * (size_t)(b->nfree - i));
            b->nfree++;
            b->free[i].size = a - r->off;
            r = &b->free[++i];
        }
        r->off = a + size, r->size = end - (a + size);
        if (!r->size) memmove(r, r + 1, sizeof *r * (size_t)(b->nfree-- - i - 1));
        *off = a;
        b->used += size;
        return 1;
    }
    return 0;
}

static void block_give(Block *b, VkDeviceSize off, VkDeviceSize size) {
    int i = 0;
    while (i < b->nfree && b->free[i].off < off) i++;
    if (i > 0 && b->free[i - 1].off + b->free[i - 1].size == off) {   // joins the range before
        b->free[i - 1].size += size;
        if (i < b->nfree && b->free[i - 1].off + b->free[i - 1].size == b->free[i].off) {
            b->free[i - 1].size += b->free[i].size;
            memmove(&b->free[i], &b->free[i + 1], sizeof(Range) * (size_t)(b->nfree-- - i - 1));
        }
    } else if (i < b->nfree && off + size == b->free[i].off) {
        b->free[i].off = off, b->free[i].size += size;
    } else if (b->nfree < MAX_FREE) {
        memmove(&b->free[i + 1], &b->free[i], sizeof(Range) * (size_t)(b->nfree - i));
        b->free[i] = (Range){off, size};
        b->nfree++;
    }   // else: the range is lost until the run ends (512 holes in one block: logged by vk_mem_stats)
    b->used -= size;
}

int vk_mem_alloc(const VkMemoryRequirements *reqs, VkMemoryPropertyFlags want, VkAlloc *out, const char *what) {
    memset(out, 0, sizeof *out);
    int type = vk_mem_type(reqs->memoryTypeBits, want);
    if (type < 0) type = vk_mem_type(reqs->memoryTypeBits, want & ~VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (type < 0) {
        rt_log("vk mem: no memory type for %s (types %#x, wanted %#x)", what, reqs->memoryTypeBits, want);
        return 0;
    }
    plat_mutex_lock(&g_lock);
    int ok = 0;
    if (reqs->size >= DEDICATED) {
        void *map;
        if (raw_alloc(reqs->size, (uint32_t)type, &out->mem, &map)) {
            out->size = reqs->size, out->map = map, out->block = UINT32_MAX, ok = 1;
            g_dedicated++;
        }
    } else {
        for (int i = 0; i < g_nblocks && !ok; i++) {
            Block *b = &g_blocks[i];
            if (b->type != (uint32_t)type || !b->mem) continue;
            if (block_take(b, reqs->size, reqs->alignment ? reqs->alignment : 1, &out->off)) {
                out->mem = b->mem, out->size = reqs->size, out->block = (uint32_t)i, ok = 1;
                out->map = b->map ? (uint8_t *)b->map + out->off : NULL;
            }
        }
        int slot = g_nblocks;   // a slot whose block was given back is used again first
        for (int i = 0; i < g_nblocks; i++)
            if (!g_blocks[i].mem) {
                slot = i;
                break;
            }
        if (!ok && slot < MAX_BLOCKS) {
            Block *b = &g_blocks[slot];
            if (raw_alloc(BLOCK, (uint32_t)type, &b->mem, &b->map)) {
                b->type = (uint32_t)type, b->free[0] = (Range){0, BLOCK}, b->nfree = 1, b->used = 0;
                if (slot == g_nblocks) g_nblocks++;
                if (block_take(b, reqs->size, reqs->alignment ? reqs->alignment : 1, &out->off)) {
                    out->mem = b->mem, out->size = reqs->size, out->block = (uint32_t)slot, ok = 1;
                    out->map = b->map ? (uint8_t *)b->map + out->off : NULL;
                }
            }
        }
    }
    plat_mutex_unlock(&g_lock);
    if (!ok) rt_log("vk mem: out of memory for %s (%llu bytes)", what, (unsigned long long)reqs->size);
    if (ok) {   // the account: a row per purpose in the heap of the memory type it landed in
        out->type = (uint32_t)type, out->row = ma_row(heap_of((uint32_t)type), what, NULL);
        ma_add(out->row, (int64_t)out->size);
    }
    return ok;
}

void vk_mem_free(VkAlloc *a) {
    if (!a->mem) return;
    ma_add(a->row, -(int64_t)a->size);
    plat_mutex_lock(&g_lock);
    if (a->block == UINT32_MAX) {
        raw_free(a->mem, a->size, a->type, a->map);
    } else {
        Block *b = &g_blocks[a->block];
        block_give(b, a->off, a->size);
        if (!b->used && trim_on()) {   // empty: given back, unless it is the type's only empty block (kept for the next use)
            int other_empty = 0;
            for (int i = 0; i < g_nblocks; i++)
                other_empty |= &g_blocks[i] != b && g_blocks[i].mem && g_blocks[i].type == b->type && !g_blocks[i].used;
            if (other_empty) {
                raw_free(b->mem, BLOCK, b->type, b->map);
                b->mem = VK_NULL_HANDLE, b->map = NULL, b->nfree = 0;
                g_blocks_freed++;
            }
        }
    }
    plat_mutex_unlock(&g_lock);
    memset(a, 0, sizeof *a);
}

uint64_t vk_mem_device_bytes(void) { return g_device_bytes; }

int vk_buf_make(VkBuf *b, VkDeviceSize size, VkBufferUsageFlags usage, VkMemoryPropertyFlags want, const char *what) {
    memset(b, 0, sizeof *b);
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, size, usage, VK_SHARING_MODE_EXCLUSIVE};
    if (vkCreateBuffer(g_vk.dev, &bi, NULL, &b->buf) != VK_SUCCESS) return 0;
    VkMemoryRequirements r;
    vkGetBufferMemoryRequirements(g_vk.dev, b->buf, &r);
    if (!vk_mem_alloc(&r, want, &b->a, what)) {
        vkDestroyBuffer(g_vk.dev, b->buf, NULL);
        b->buf = VK_NULL_HANDLE;
        return 0;
    }
    VK_CHECK(vkBindBufferMemory(g_vk.dev, b->buf, b->a.mem, b->a.off));
    b->size = size;
    vk_name(VK_OBJECT_TYPE_BUFFER, (uint64_t)b->buf, "%s", what);
    return 1;
}

void vk_buf_free(VkBuf *b) {
    if (b->buf) vkDestroyBuffer(g_vk.dev, b->buf, NULL);
    vk_mem_free(&b->a);
    memset(b, 0, sizeof *b);
}

// ---- upload arenas: chunks of 4 MiB (or the request's size), host-visible and coherent
struct VkArenaChunk {
    VkBuf b;
    VkDeviceSize used;
    int local;                    // made for a banks arena (VkArena::local)
    uint64_t spare_ns;            // when it was handed back (the spare list is in this order, newest first)
    VkArenaChunk *next;
};
static VkArenaChunk *g_spare;   // chunks handed back, for any arena (lock: g_lock)
static int g_local_full;          // the device-local host-visible memory ran out: chunks in host memory from then on
static uint64_t g_chunks_local, g_chunks_host;

// The GPU reads a chunk's banks once per draw that binds them, so the chunk goes where the GPU reads fastest and the
// CPU can still write: device-local host-visible memory (the BAR window of a discrete GPU, any memory of an integrated
// one) while there is some; host memory otherwise. doc: docs/dev/reference/vk-memory.md#upload-arenas
static void chunk_make(VkArenaChunk *c, VkDeviceSize size, int banks) {
    const VkBufferUsageFlags use = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                                   VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                                   VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
                                   VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
    const VkMemoryPropertyFlags host = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    const VkMemoryPropertyFlags local = host | VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    c->local = banks;
    if (banks && !g_local_full && vk_mem_type(~0u, local) >= 0) {
        if (vk_buf_make(&c->b, size, use, local, "upload arena") && c->b.a.map) {
            g_chunks_local++;
            return;
        }
        if (c->b.buf) vk_buf_free(&c->b);
        g_local_full = 1;
        rt_log("vk mem: device-local host-visible memory is full: upload arenas go to host memory from now on (the GPU "
               "reads banks more slowly; docs/dev/reference/vk-memory.md#upload-arenas)");
    }
    if (!vk_buf_make(&c->b, size, use, host, "upload arena") || !c->b.a.map)
        rt_fatal("vk: no host-visible memory for an upload arena of %llu bytes: close other programs that use the GPU "
                 "and start again", (unsigned long long)size);
    g_chunks_host++;
}

void *vk_arena_get(VkArena *a, VkDeviceSize n, VkDeviceSize align, VkBuffer *buf, VkDeviceSize *off) {
    if (!align) align = 16;
    VkArenaChunk *c = a->chunks;
    VkDeviceSize at = c ? (c->used + align - 1) & ~(align - 1) : 0;
    if (!c || at + n > c->b.size) {
        c = NULL;
        plat_mutex_lock(&g_lock);
        for (VkArenaChunk **p = &g_spare; *p; p = &(*p)->next)
            if ((*p)->b.size >= n && (*p)->local == a->local) {
                c = *p, *p = c->next;
                break;
            }
        plat_mutex_unlock(&g_lock);
        if (!c) {
            c = calloc(1, sizeof *c);
            if (!c) rt_fatal("vk: out of host memory for an upload arena");
            chunk_make(c, n > (4u << 20) ? (n + 0xffff) & ~(VkDeviceSize)0xffff : (4u << 20), a->local);
        }
        c->used = 0;
        c->next = a->chunks;
        a->chunks = c;
        at = 0;
    }
    c->used = at + n;
    *buf = c->b.buf, *off = at;
    return (uint8_t *)c->b.a.map + at;
}

void vk_arena_reset(VkArena *a) {
    uint64_t now = plat_now_ns();
    VkArenaChunk *gone = NULL;
    plat_mutex_lock(&g_lock);
    while (a->chunks) {
        VkArenaChunk *c = a->chunks;
        a->chunks = c->next;
        c->spare_ns = now;
        c->next = g_spare, g_spare = c;
    }
    // Trim: a load leaves hundreds of MiB of chunks that no later job needs. The list is newest first and a taker
    // takes the first chunk that fits, so what sits past TRIM_KEEP bytes of its kind and is older than TRIM_IDLE_NS
    // was not needed by any job since. doc: docs/dev/reference/vk-memory.md#giving-memory-back
    if (trim_on()) {
        uint64_t kept[2] = {0, 0};
        for (VkArenaChunk **p = &g_spare; *p;) {
            VkArenaChunk *c = *p;
            int k = c->local != 0;
            if (kept[k] >= TRIM_KEEP && now - c->spare_ns > TRIM_IDLE_NS) {
                *p = c->next;
                c->next = gone, gone = c;
                continue;
            }
            kept[k] += c->b.size;
            p = &c->next;
        }
    }
    plat_mutex_unlock(&g_lock);
    while (gone) {   // outside the lock: freeing takes it
        VkArenaChunk *c = gone;
        gone = c->next;
        vk_buf_free(&c->b);
        free(c);
        g_chunks_trimmed++;
    }
}

void vk_arena_free(VkArena *a) { vk_arena_reset(a); }

// The end of the run: the spare arena chunks, then every block (everything else gave its memory back first).
void vk_mem_destroy(void) {
    while (g_spare) {
        VkArenaChunk *c = g_spare;
        g_spare = c->next;
        vk_buf_free(&c->b);
        free(c);
    }
    for (int i = 0; i < g_nblocks; i++)
        if (g_blocks[i].mem) {
            raw_free(g_blocks[i].mem, BLOCK, g_blocks[i].type, g_blocks[i].map);
            g_blocks[i].mem = VK_NULL_HANDLE;
        }
    g_nblocks = 0, g_device_bytes = 0;
}

void vk_mem_stats_log(void) {
    rt_log("vk mem: %.1f MiB of device-local memory held (%llu allocations of their own, the rest in 64 MiB blocks)",
           g_device_bytes / 1048576.0, (unsigned long long)g_dedicated);
    rt_log("vk mem: upload arena chunks: %llu in device-local host-visible memory, %llu in host memory",
           (unsigned long long)g_chunks_local, (unsigned long long)g_chunks_host);
    rt_log("vk mem: given back during the run: %llu upload arena chunks idle for 10 s, %llu empty 64 MiB blocks%s",
           (unsigned long long)g_chunks_trimmed, (unsigned long long)g_blocks_freed, trim_on() ? "" : " (--vk-mem-trim 0)");
}
