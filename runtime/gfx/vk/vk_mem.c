// Device memory: 64 MiB blocks per memory type, carved first-fit (an allocation of 16 MiB or more gets its own), so a
// run makes a few dozen vkAllocateMemory calls instead of one per image; and the upload arenas, host-visible chunks a
// submission writes its banks and staging data into, reused once the GPU finished it.
// doc: docs/dev/reference/vk-memory.md
#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "base/mem_account.h"
#include "base/mem_wait.h"
#include "base/step_rate.h"
#include "vk_int.h"

enum { BLOCK = 64u << 20, DEDICATED = 16u << 20, MAX_BLOCKS = 256 };

typedef struct { VkDeviceSize off, size; } Range;
// The free ranges of a block, by offset, joined when they touch. The list grows as needed: it held 512 and dropped a
// range past that until the end of the run; with textures given back during the run (vk-memory.md#textures-given-back)
// holes are the normal case. doc: docs/dev/reference/vk-memory.md#device-memory
typedef struct {
    VkDeviceMemory mem;
    uint32_t type;
    int buffer;
    int target;   // it holds images the GPU draws into (#priorities)
    void *map;
    VkDeviceSize used;
    Range *free;
    int nfree, cap;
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
#define TRIM_KEEP (32ull << 20)       // idle reserve per kind, in one backing allocation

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
    // Ordinary buffers and images cannot use transient or protected heaps. The device feature
    // chain does not enable deviceCoherentMemoryAMD either, even when the type is advertised.
    const VkMemoryPropertyFlags excluded = VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT |
        VK_MEMORY_PROPERTY_PROTECTED_BIT | VK_MEMORY_PROPERTY_DEVICE_COHERENT_BIT_AMD;
    for (uint32_t i = 0; i < g_vk.memp.memoryTypeCount; i++) {
        VkMemoryPropertyFlags flags = g_vk.memp.memoryTypes[i].propertyFlags;
        if ((bits >> i & 1) && !(flags & excluded) && (flags & want) == want) return (int)i;
    }
    return -1;
}

// --vk-mem-priority: the driver is told which memory to keep when video memory is full. A priority belongs to a whole
// vkAllocateMemory, so the images the GPU draws into have blocks of their own.
// Adapted from mkw-recomp runtime/gfx/vk/mem/vk_mem_prio.c @ f2789d61f00ec2027caf1dab62d76b7c084173da (MIT, Copyright
// (c) 2026 Adrià): its values, 0.9 for the blocks of render targets and Vulkan's default 0.5 for the rest, and the change
// of an existing block through the pageable extension. Changed: our allocator instead of VMA's pools, no thread that
// lowers unused textures. doc: docs/dev/reference/vk-memory.md#priorities
#define PRIORITY_TARGET 0.9f
#define PRIORITY_NORMAL 0.5f
static int g_priority;       // the device was made with it (vk_mem_account_start)
static uint64_t g_target_bytes, g_target_max;   // held at the higher priority; g_lock
static VkMemTimes g_times;   // written under g_lock
static VkResult g_refusal;   // the last vkAllocateMemory that failed; g_lock

int vk_mem_is_target(VkImageUsageFlags usage) {
    return (usage & (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT)) != 0;
}

void vk_mem_time_add(VkMemTimes *t, uint64_t ns, int ok, int in_match) {
    t->n++, t->failed += !ok, t->ns += ns;
    if (ns > t->max_ns) t->max_ns = ns;
    if (!in_match) return;
    t->match_n++, t->match_ns += ns;
    if (ns > t->match_max_ns) t->match_max_ns = ns;
}

// Without the lock: the end of a run after an error under it asks too, and a figure a call out of date does no harm.
VkMemTimes vk_mem_times(void) { return g_times; }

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

static void target_bytes(int64_t n) {   // g_lock held
    g_target_bytes += (uint64_t)n;
    if (g_target_bytes > g_target_max) g_target_max = g_target_bytes;
}

static int raw_alloc(VkDeviceSize size, uint32_t type, int target, VkDeviceMemory *mem, void **map) {
    VkMemoryPriorityAllocateInfoEXT pi = {VK_STRUCTURE_TYPE_MEMORY_PRIORITY_ALLOCATE_INFO_EXT, NULL,
                                          target ? PRIORITY_TARGET : PRIORITY_NORMAL};
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, g_priority ? &pi : NULL, size, type};
    VkDeviceMemory allocated;
    uint64_t t0 = plat_now_ns();
    VkResult r = vkAllocateMemory(g_vk.dev, &ai, NULL, &allocated);
    vk_mem_time_add(&g_times, plat_now_ns() - t0, r == VK_SUCCESS, step_rate_in_match());
    if (r != VK_SUCCESS) {
        g_refusal = r;
        return 0;
    }
    *map = NULL;
    if (g_vk.memp.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) {
        if ((r = vkMapMemory(g_vk.dev, allocated, 0, VK_WHOLE_SIZE, 0, map)) != VK_SUCCESS) {
            g_refusal = r;
            vkFreeMemory(g_vk.dev, allocated, NULL);
            *map = NULL;
            return 0;
        }
        ma_range(map_row(type), (uint64_t)(uintptr_t)*map, size);
    }
    *mem = allocated;
    if (local_type(type)) g_device_bytes += size;
    if (target) target_bytes((int64_t)size);
    return 1;
}

static void raw_free(VkDeviceMemory mem, VkDeviceSize size, uint32_t type, int target, void *map) {
    if (target) target_bytes(-(int64_t)size);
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
    g_priority = g_vk.caps.memory_priority && cfg_bool("vk-mem-priority");
    memset(&g_times, 0, sizeof g_times);
}

static void room_for_one(Block *b) {   // g_lock held: the free list can take one more range
    if (b->nfree < b->cap) return;
    int cap = b->cap ? b->cap * 2 : 64;
    Range *r = realloc(b->free, (size_t)cap * sizeof *r);
    if (!r) rt_fatal("vk mem: out of host memory for a block's free list");
    b->free = r, b->cap = cap;
}

static int block_take(Block *b, VkDeviceSize size, VkDeviceSize align, VkDeviceSize *off) {
    for (int i = 0; i < b->nfree; i++) {
        Range *r = &b->free[i];
        VkDeviceSize a = (r->off + align - 1) & ~(align - 1);
        if (a + size > r->off + r->size) continue;
        VkDeviceSize end = r->off + r->size;
        if (a > r->off) {   // keep the gap before the aligned start
            room_for_one(b);
            r = &b->free[i];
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
    } else {
        room_for_one(b);
        memmove(&b->free[i + 1], &b->free[i], sizeof(Range) * (size_t)(b->nfree - i));
        b->free[i] = (Range){off, size};
        b->nfree++;
    }
    b->used -= size;
}

// Linear buffers and optimally tiled images cannot share a granularity page. Keep separate
// blocks where this matters. An empty block can switch uses without another allocation.
// doc: docs/dev/reference/vk-memory.md#device-memory
// Whether an allocation of this kind may go into b. An empty block changes kind; its priority changes with it, where
// the device can do that.
static int block_suits(Block *b, uint32_t type, int buffer, int target) {
    if (!b->mem || b->type != type) return 0;
    if (b->used) return b->buffer == buffer && b->target == target;
    return b->target == target || (g_vk.caps.memory_pageable && vkSetDeviceMemoryPriorityEXT);
}

static void block_becomes(Block *b, int buffer, int target) {
    b->buffer = buffer;
    if (b->target == target) return;
    vkSetDeviceMemoryPriorityEXT(g_vk.dev, b->mem, target ? PRIORITY_TARGET : PRIORITY_NORMAL);
    target_bytes(target ? BLOCK : -(int64_t)BLOCK);
    b->target = target;
}

static int allocate_type(const VkMemoryRequirements *reqs, uint32_t type, int buffer, int target, int existing,
                         VkAlloc *out) {
    int ok = 0;
    if (reqs->size < DEDICATED) {
        for (int i = 0; i < g_nblocks && !ok; i++) {
            Block *b = &g_blocks[i];
            if (!block_suits(b, type, buffer, target)) continue;
            if (block_take(b, reqs->size, reqs->alignment ? reqs->alignment : 1, &out->off)) {
                block_becomes(b, buffer, target);
                out->mem = b->mem, out->size = reqs->size, out->block = (uint32_t)i, ok = 1;
                out->map = b->map ? (uint8_t *)b->map + out->off : NULL;
            }
        }
        if (existing) return ok;
        int slot = g_nblocks;   // a slot whose block was given back is used again first
        for (int i = 0; i < g_nblocks; i++)
            if (!g_blocks[i].mem) {
                slot = i;
                break;
            }
        if (!ok && slot < MAX_BLOCKS) {
            Block *b = &g_blocks[slot];
            if (raw_alloc(BLOCK, type, target, &b->mem, &b->map)) {
                b->type = type, b->buffer = buffer, b->target = target, b->nfree = 0, b->used = 0;
                room_for_one(b);
                b->free[0] = (Range){0, BLOCK}, b->nfree = 1;
                if (slot == g_nblocks) g_nblocks++;
                if (block_take(b, reqs->size, reqs->alignment ? reqs->alignment : 1, &out->off)) {
                    out->mem = b->mem, out->size = reqs->size, out->block = (uint32_t)slot, ok = 1;
                    out->map = b->map ? (uint8_t *)b->map + out->off : NULL;
                }
            }
        }
    }
    // A small resource can still fit when the heap cannot supply a whole 64 MiB block.
    if (!ok && !existing && raw_alloc(reqs->size, type, target, &out->mem, &out->map)) {
        out->target = target, out->size = reqs->size, out->block = UINT32_MAX, ok = 1;
        g_dedicated++;
    }
    return ok;
}

// Keep the upload arena's explicit local-to-host fallback. Image and GPU-only buffer callers
// prefer local memory but can use another compatible heap on devices with little VRAM.
// doc: docs/dev/reference/vk-memory.md#device-memory
// MEM_TRY_*: a refusal is MEM_TRY_SHORT when the driver's last answer was that memory ran out.
enum { NEW = 0, EXISTING = 1, QUIET = 2 };   // QUIET: a refusal is not logged (the caller tries again)
static int allocate(const VkMemoryRequirements *reqs, VkMemoryPropertyFlags want, int buffer, int target, int how,
                    VkAlloc *out, const char *what) {
    memset(out, 0, sizeof *out);
    uint32_t bits = reqs->memoryTypeBits;
    int type = -1, ok = 0, existing = how & EXISTING;
    target = target && g_priority;
    plat_mutex_lock(&g_lock);
    g_refusal = VK_SUCCESS;
    while (bits) {
        type = vk_mem_type(bits, want);
        if (type < 0 && !existing && want == VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) type = vk_mem_type(bits, 0);
        if (type < 0) break;
        if (allocate_type(reqs, (uint32_t)type, buffer, target, existing, out)) {
            ok = 1;
            break;
        }
        bits &= ~(1u << type);
    }
    VkResult refusal = g_refusal;
    plat_mutex_unlock(&g_lock);
    if (!ok && !how)
        rt_log("vk mem: no usable memory for %s (%llu bytes, types %#x, wanted %#x)", what,
               (unsigned long long)reqs->size, reqs->memoryTypeBits, want);
    if (ok) {   // the account: a row per purpose in the heap of the memory type it landed in
        out->type = (uint32_t)type, out->row = ma_row(heap_of((uint32_t)type), what, NULL);
        ma_add(out->row, (int64_t)out->size);
        return MEM_TRY_OK;
    }
    return refusal == VK_ERROR_OUT_OF_HOST_MEMORY || refusal == VK_ERROR_OUT_OF_DEVICE_MEMORY ? MEM_TRY_SHORT
                                                                                              : MEM_TRY_FAILED;
}

// All images allocated here have optimal tiling.
int vk_mem_alloc(const VkMemoryRequirements *reqs, VkMemoryPropertyFlags want, VkAlloc *out, const char *what) {
    return allocate(reqs, want, 0, 0, NEW, out, what) == MEM_TRY_OK;
}

int vk_mem_alloc_image(const VkMemoryRequirements *reqs, VkImageUsageFlags usage, VkAlloc *out, const char *what) {
    return allocate(reqs, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0, vk_mem_is_target(usage), NEW, out, what) == MEM_TRY_OK;
}

static void spare_free(void);
typedef struct { const VkMemoryRequirements *reqs; int target, tries; VkAlloc *out; const char *what; } ImageTry;
static int image_try(void *arg) {
    ImageTry *t = arg;
    if (t->tries++) spare_free();   // what the back end can do without; the GPU's finished jobs add to it meanwhile
    return allocate(t->reqs, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0, t->target, QUIET, t->out, t->what);
}

// doc: docs/dev/reference/memory.md#waiting-for-memory
int vk_mem_alloc_image_wait(const VkMemoryRequirements *reqs, VkImageUsageFlags usage, VkAlloc *out, const char *what) {
    ImageTry t = {reqs, vk_mem_is_target(usage), 0, out, what};
    return mem_wait(what, reqs->size, image_try, &t);
}

// A speculative image must never start a new block or spill to a different heap.
// doc: docs/dev/reference/vk-formats.md#depth-images
int vk_mem_try_image(const VkMemoryRequirements *reqs, VkImageUsageFlags usage, VkAlloc *out) {
    return allocate(reqs, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0, vk_mem_is_target(usage), EXISTING, out, "texture") ==
           MEM_TRY_OK;
}

void vk_mem_free(VkAlloc *a) {
    if (!a->mem) return;
    ma_add(a->row, -(int64_t)a->size);
    plat_mutex_lock(&g_lock);
    if (a->block == UINT32_MAX) {
        raw_free(a->mem, a->size, a->type, a->target, a->map);
    } else {
        Block *b = &g_blocks[a->block];
        block_give(b, a->off, a->size);
        if (!b->used && trim_on()) {   // empty: given back, unless it is the type's only empty block (kept for the next use)
            int other_empty = 0;
            for (int i = 0; i < g_nblocks; i++)
                other_empty |= &g_blocks[i] != b && g_blocks[i].mem && g_blocks[i].type == b->type && !g_blocks[i].used &&
                               (g_blocks[i].target == b->target || g_vk.caps.memory_pageable);
            if (other_empty) {
                raw_free(b->mem, BLOCK, b->type, b->target, b->map);
                b->mem = VK_NULL_HANDLE, b->map = NULL, b->nfree = 0;
                g_blocks_freed++;
            }
        }
    }
    plat_mutex_unlock(&g_lock);
    memset(a, 0, sizeof *a);
}

uint64_t vk_mem_device_bytes(void) { return g_device_bytes; }

static int buf_make(VkBuf *b, VkDeviceSize size, VkBufferUsageFlags usage, VkMemoryPropertyFlags want, int how,
                    const char *what) {   // MEM_TRY_*
    memset(b, 0, sizeof *b);
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, size, usage, VK_SHARING_MODE_EXCLUSIVE};
    VkResult made = vkCreateBuffer(g_vk.dev, &bi, NULL, &b->buf);
    if (made != VK_SUCCESS) {
        b->buf = VK_NULL_HANDLE;
        return made == VK_ERROR_OUT_OF_HOST_MEMORY || made == VK_ERROR_OUT_OF_DEVICE_MEMORY ? MEM_TRY_SHORT : MEM_TRY_FAILED;
    }
    VkMemoryRequirements r;
    vkGetBufferMemoryRequirements(g_vk.dev, b->buf, &r);
    int got = allocate(&r, want, g_vk.caps.limits.bufferImageGranularity > 1, 0, how, &b->a, what);
    if (got != MEM_TRY_OK) {
        vkDestroyBuffer(g_vk.dev, b->buf, NULL);
        b->buf = VK_NULL_HANDLE;
        return got;
    }
    VK_CHECK(vkBindBufferMemory(g_vk.dev, b->buf, b->a.mem, b->a.off));
    b->size = size;
    vk_name(VK_OBJECT_TYPE_BUFFER, (uint64_t)b->buf, "%s", what);
    return MEM_TRY_OK;
}

int vk_buf_make(VkBuf *b, VkDeviceSize size, VkBufferUsageFlags usage, VkMemoryPropertyFlags want, const char *what) {
    return buf_make(b, size, usage, want, NEW, what) == MEM_TRY_OK;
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

static void spare_free(void) {   // every spare chunk, whatever its age: memory is short
    plat_mutex_lock(&g_lock);
    VkArenaChunk *gone = g_spare;
    g_spare = NULL;
    plat_mutex_unlock(&g_lock);
    while (gone) {
        VkArenaChunk *c = gone;
        gone = c->next;
        vk_buf_free(&c->b);
        free(c);
        g_chunks_trimmed++;
    }
}

typedef struct { VkBuf *b; VkDeviceSize size; VkBufferUsageFlags use; VkMemoryPropertyFlags want; int tries; } ChunkTry;
static int chunk_try(void *arg) {
    ChunkTry *t = arg;
    if (t->tries++) spare_free();
    return buf_make(t->b, t->size, t->use, t->want, QUIET, "upload arena");
}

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
    ChunkTry t = {&c->b, size, use, host, 0};
    if (!mem_wait("upload arena", size, chunk_try, &t) || !c->b.a.map)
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

void vk_arena_reset(VkArena *a, uint64_t now) {
    VkArenaChunk *gone = NULL;
    plat_mutex_lock(&g_lock);
    while (a->chunks) {
        VkArenaChunk *c = a->chunks;
        a->chunks = c->next;
        c->spare_ns = now;
        c->next = g_spare, g_spare = c;
    }
    // A 32 MiB reserve spread across blocks kept 304 MiB of unused mapped space after two court loads.
    // Keep the idle reserve in the most recently used allocation of its kind. Recent chunks keep their grace period.
    // doc: docs/dev/reference/vk-memory.md#giving-memory-back
    if (trim_on()) {
        uint64_t kept[2] = {0, 0};
        VkDeviceMemory reserve[2] = {VK_NULL_HANDLE, VK_NULL_HANDLE};
        uint64_t cutoff = now > TRIM_IDLE_NS ? now - TRIM_IDLE_NS : 0;
        for (VkArenaChunk **p = &g_spare; *p;) {
            VkArenaChunk *c = *p;
            int k = c->local != 0;
            if (c->spare_ns < cutoff && (kept[k] + c->b.size > TRIM_KEEP ||
                                         (reserve[k] && c->b.a.mem != reserve[k]))) {
                *p = c->next;
                c->next = gone, gone = c;
                continue;
            }
            kept[k] += c->b.size;
            if (!reserve[k]) reserve[k] = c->b.a.mem;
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

void vk_arena_free(VkArena *a) { vk_arena_reset(a, plat_now_ns()); }

// The end of the run: the spare arena chunks, then every block (everything else gave its memory back first).
void vk_mem_destroy(void) {
    while (g_spare) {
        VkArenaChunk *c = g_spare;
        g_spare = c->next;
        vk_buf_free(&c->b);
        free(c);
    }
    for (int i = 0; i < g_nblocks; i++) {
        if (g_blocks[i].mem) raw_free(g_blocks[i].mem, BLOCK, g_blocks[i].type, g_blocks[i].target, g_blocks[i].map);
        free(g_blocks[i].free);
        memset(&g_blocks[i], 0, sizeof g_blocks[i]);
    }
    g_nblocks = 0, g_device_bytes = 0, g_priority = 0, g_target_bytes = 0, g_target_max = 0;
}

// Every block's free ranges and its allocations add up to the block, in order, none touching the next (self-test
// gfx-vk-mem-holes: a range dropped from the list, as the fixed list of 512 did, shows here). *most: the longest list.
int vk_mem_consistent(int *most) {
    int ok = 1;
    *most = 0;
    plat_mutex_lock(&g_lock);
    for (int i = 0; i < g_nblocks && ok; i++) {
        const Block *b = &g_blocks[i];
        if (!b->mem) continue;
        if (b->nfree > *most) *most = b->nfree;
        VkDeviceSize sum = 0;
        for (int k = 0; k < b->nfree; k++) {
            sum += b->free[k].size;
            if (k && b->free[k - 1].off + b->free[k - 1].size >= b->free[k].off) ok = 0;
        }
        if (sum + b->used != BLOCK) ok = 0;
    }
    plat_mutex_unlock(&g_lock);
    return ok;
}

void vk_mem_stats_log(void) {
    rt_log("vk mem: %.1f MiB of device-local memory held (%llu allocations of their own, the rest in 64 MiB blocks)",
           g_device_bytes / 1048576.0, (unsigned long long)g_dedicated);
    VkMemTimes t = vk_mem_times();
    rt_log("vk mem: vkAllocateMemory: %llu calls (%llu refused), %.1f ms in all, worst %.2f ms; in a match %llu calls, "
           "%.1f ms, worst %.2f ms (the pools' imports not included)", (unsigned long long)t.n,
           (unsigned long long)t.failed, t.ns / 1e6, t.max_ns / 1e6, (unsigned long long)t.match_n, t.match_ns / 1e6,
           t.match_max_ns / 1e6);
    if (g_priority)
        rt_log("vk mem: priorities: %.1f MiB at %.1f for the images drawn into (most %.1f), the rest at %.1f%s",
               g_target_bytes / 1048576.0, PRIORITY_TARGET, g_target_max / 1048576.0, PRIORITY_NORMAL,
               g_vk.caps.memory_pageable ? "" : " (fixed when allocated: no pageable memory)");
    rt_log("vk mem: upload arena chunks: %llu in device-local host-visible memory, %llu in host memory",
           (unsigned long long)g_chunks_local, (unsigned long long)g_chunks_host);
    rt_log("vk mem: given back during the run: %llu upload arena chunks idle for 10 s, %llu empty 64 MiB blocks%s",
           (unsigned long long)g_chunks_trimmed, (unsigned long long)g_blocks_freed, trim_on() ? "" : " (--vk-mem-trim 0)");
}
