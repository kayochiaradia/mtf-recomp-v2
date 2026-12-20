// NVNmemoryPool and GPU addresses; NVNbuffer's cache procedures. doc: docs/dev/reference/nvn-objects.md#memory-pools
//
// What the console does: a pool maps the game's memory into the GPU's address space; a CPU_NO_ACCESS pool has no CPU
// mapping (Map returns NULL); buffers and events are offsets in a pool, and their procedures read the pool's fields.
// Sparse memory: a PHYSICAL pool is storage with no GPU address of its own; a VIRTUAL pool is a GPU address range with
// no storage, whose 64 KiB pages nvnMemoryPoolMapVirtual points at pages of physical pools (or unmaps).
// What we do: the GPU address of a CPU-visible pool is its memory's own address; a CPU_NO_ACCESS or virtual pool gets
// an address in a window nothing maps, so a CPU access through it faults as on the console. The pool object holds the
// driver's fields that the driver's own NVNbuffer and NVNevent code (kind D) reads: flags +0x10, GPU address +0x18,
// CPU mapping +0x30 (NULL without CPU access), size +0x38. A table of pools sorted by GPU address turns a GPU address
// back into memory (nvn_gpu_to_host), through a virtual pool's page table where it lies in one. NVNmappingRequest is
// {physical pool, physical offset, virtual offset, size, storage class, pad} (0x28 bytes, as mkw-recomp 6de36c19
// nvn_api.h reads it on another NVN2 game); every request is checked before any mapping changes.
#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "gfx_backend.h"
#include "memory/mem.h"
#include "nvn_obj.h"

#define POOL_FLAGS 0x10
#define POOL_GPU 0x18
#define POOL_CPU 0x30
#define POOL_SIZE 0x38
#define POOL_DRIVER_BYTES 0x40   // the driver's MemoryPool reaches at least +0x40 (its size at +0x38)
#define F_NO_CPU NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS
#define F_PHYSICAL NVN_MEMORY_POOL_FLAGS_PHYSICAL
#define F_VIRTUAL NVN_MEMORY_POOL_FLAGS_VIRTUAL

// ---- GPU address -> pool
typedef struct { uint64_t gpu, size, serial; uint8_t *mem; NvnPool *virt; } Range;
static Range *g_ranges;
static uint32_t g_nranges, g_cap;
static PlatMutex g_lock;   // the table and the virtual pools' page tables

// doc: docs/dev/reference/nvn-objects.md#memory-pools
// A draw often asks for the same pool thousands of times. A hit uses only the thread's copy,
// never a Range or a pointer to a page table. Writers invalidate before changing either table.
// A reader that sees an earlier epoch is ordered as a lookup just before that change, with the
// same guest memory lifetime as a pointer returned just before releasing the lock.
enum { TRANSLATIONS = 128 };
typedef struct { uint64_t epoch, start, size; uint8_t *base; } Translation;
static _Thread_local Translation translations[TRANSLATIONS];
static _Thread_local uint64_t reuses;
static uint64_t range_epoch;

static void changing_ranges(void) {   // g_lock held
    __atomic_add_fetch(&range_epoch, 1, __ATOMIC_RELEASE);
}

static uint32_t lower_bound(uint64_t gpu) {   // first range with gpu > its start
    uint32_t lo = 0, hi = g_nranges;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        if (g_ranges[mid].gpu <= gpu) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

static void range_add(NvnPool *p) {
    plat_mutex_lock(&g_lock);
    changing_ranges();
    if (g_nranges == g_cap) {
        g_cap = g_cap ? g_cap * 2 : 256;
        if (!(g_ranges = realloc(g_ranges, g_cap * sizeof *g_ranges))) rt_fatal("nvn: out of host memory");
    }
    uint32_t i = lower_bound(p->gpu);
    if ((i > 0 && g_ranges[i - 1].gpu + g_ranges[i - 1].size > p->gpu) || (i < g_nranges && p->gpu + p->size > g_ranges[i].gpu))
        nvn_note("nvnMemoryPoolInitialize", "pool at GPU %#llx overlaps another live pool", (unsigned long long)p->gpu);
    memmove(&g_ranges[i + 1], &g_ranges[i], (g_nranges - i) * sizeof *g_ranges);
    g_ranges[i] = (Range){p->gpu, p->size, p->h.serial, p->mem, p->pages ? p : NULL};
    g_nranges++;
    plat_mutex_unlock(&g_lock);
}

static void range_del(uint64_t serial) {
    plat_mutex_lock(&g_lock);
    for (uint32_t i = 0; i < g_nranges; i++)
        if (g_ranges[i].serial == serial) {
            changing_ranges();
            memmove(&g_ranges[i], &g_ranges[i + 1], (g_nranges - i - 1) * sizeof *g_ranges);
            g_nranges--;
            break;
        }
    plat_mutex_unlock(&g_lock);
}

static const Range *range_at(uint64_t gpu) {   // g_lock held
    uint32_t i = lower_bound(gpu);
    if (!i) return NULL;
    const Range *r = &g_ranges[i - 1];
    return gpu - r->gpu < r->size ? r : NULL;
}

// The host bytes at gpu and how many follow contiguously (to the pool's end, or the 64 KiB page's in a virtual pool).
static uint8_t *host_at(uint64_t gpu, uint64_t *avail, Translation *save) {   // g_lock held
    const Range *r = range_at(gpu);
    uint64_t off = r ? gpu - r->gpu : 0;
    uint8_t *p = NULL;
    uint64_t n = 0;
    if (r && r->virt) {
        uint8_t *page = r->virt->pages[off / NVN_SPARSE_PAGE];
        if (page) p = page + off % NVN_SPARSE_PAGE, n = NVN_SPARSE_PAGE - off % NVN_SPARSE_PAGE;
    } else if (r) {
        p = r->mem + off, n = r->size - off;
    }
    // A later, overlapping range wins at its own start. Leave ambiguous spans to range_at.
    if (save && p && (r + 1 == g_ranges + g_nranges || r[1].gpu - r->gpu >= r->size)) {
        uint64_t before = r->virt ? off % NVN_SPARSE_PAGE : off;
        *save = (Translation){__atomic_load_n(&range_epoch, __ATOMIC_RELAXED), gpu - before, n + before, p - before};
    }
    if (avail) *avail = n;
    return p;
}

uint64_t nvn_gpu_reuses(void) { return reuses; }

// doc: docs/dev/reference/nvn-objects.md#memory-pools
uint8_t *nvn_gpu_to_host(uint64_t gpu, uint64_t *avail) {
    Translation *entry = &translations[((gpu >> 16) ^ (gpu >> 24)) % TRANSLATIONS];
    uint64_t off = gpu - entry->start;
    if (off < entry->size && entry->epoch == __atomic_load_n(&range_epoch, __ATOMIC_ACQUIRE)) {
        reuses++;
        if (avail) *avail = entry->size - off;
        return entry->base + off;
    }
    plat_mutex_lock(&g_lock);
    uint8_t *p = host_at(gpu, avail, entry);
    plat_mutex_unlock(&g_lock);
    return p;
}

// Limit a paged read to this one pool, even if a different pool starts immediately after it.
// doc: docs/dev/reference/vk-formats.md#virtual-textures
uint64_t nvn_gpu_virtual_bytes(uint64_t gpu) {
    plat_mutex_lock(&g_lock);
    const Range *r = range_at(gpu);
    uint64_t bytes = r && r->virt ? r->size - (gpu - r->gpu) : 0;
    plat_mutex_unlock(&g_lock);
    return bytes;
}

uint64_t nvn_gpu_pool(uint64_t gpu) {
    plat_mutex_lock(&g_lock);
    const Range *r = range_at(gpu);
    uint64_t s = r ? r->serial : 0;
    plat_mutex_unlock(&g_lock);
    return s;
}

void nvn_gpu_write(uint64_t gpu, const void *src, uint64_t n, const char *proc) {
    const uint8_t *s = src;
    plat_mutex_lock(&g_lock);
    changing_ranges();   // a new lookup must still wait for this packaged write to finish
    while (n) {
        uint64_t avail;
        uint8_t *d = host_at(gpu, &avail, NULL);
        if (!d) {
            plat_mutex_unlock(&g_lock);
            nvn_fail(proc, "GPU %#llx: no pool or mapping holds it", (unsigned long long)gpu);
        }
        uint64_t k = n < avail ? n : avail;
        memcpy(d, s, k);
        gpu += k, s += k, n -= k;
    }
    plat_mutex_unlock(&g_lock);
}

// ---- memory the host wrote outside NVN
static uint64_t g_host_to_backend, g_host_outside;

void nvn_host_wrote(uint64_t addr, uint64_t size) {
    if (!nvn_gpu_pool(addr)) {
        __atomic_fetch_add(&g_host_outside, 1, __ATOMIC_RELAXED);
        return;
    }
    if (__atomic_fetch_add(&g_host_to_backend, 1, __ATOMIC_RELAXED) == 0)
        rt_log("nvn: the host wrote %#llx bytes at %#llx, inside a memory pool: the back end refreshes it",
               (unsigned long long)size, (unsigned long long)addr);
    GfxHostWrite w = {addr, size, "video decoder"};
    const GfxBackend *b = gfx_backend_if_set();
    if (b) b->host_write(&w);
}

void nvn_host_writes(uint64_t *to_backend, uint64_t *outside_pools) {
    *to_backend = __atomic_load_n(&g_host_to_backend, __ATOMIC_RELAXED);
    *outside_pools = __atomic_load_n(&g_host_outside, __ATOMIC_RELAXED);
}

// ---- the pool object
static void publish(const NvnPool *p) {
    uint8_t *g = p->h.guest;
    uint64_t cpu = (p->flags & F_NO_CPU) || !p->mem ? 0 : (uint64_t)(uintptr_t)p->mem;
    memcpy(g + POOL_FLAGS, &p->flags, 4);
    memcpy(g + POOL_GPU, &p->gpu, 8);
    memcpy(g + POOL_CPU, &cpu, 8);
    memcpy(g + POOL_SIZE, &p->size, 8);
}

static GfxPool info(const NvnPool *p) { return (GfxPool){p->h.serial, p->gpu, p->size, p->mem, p->flags}; }

// ---- the GPU window: addresses of CPU_NO_ACCESS and virtual pools. doc: docs/dev/reference/nvn-objects.md#the-gpu-window
// The range of a finalized pool is free again (first fit by address, in 64 KiB pages, joined with its neighbours) once
// the back end has completed the work queued before the finalize, its fence: until then a job queued earlier may still
// name the old pool. Until 2026-12-10 the window only grew (a bump pointer): about 2 GiB of its 64 GiB per court load,
// "GPU window full" some 30 loads into a session (measured with the LONG route, docs/dev/reference/vk-memory.md). With
// --tex-release 0 it only grows still: that back end keeps a finalized pool's images by address, and a pool made at
// the same address would show them.
typedef struct { uint64_t at, size, fence; } Hole;
enum { WINDOW_LOG_STEP = 1024 };   // MiB: a log line each time the window's high-water mark passes another step
static PlatMutex g_window_lock;    // the holes and the counters; taken alone
static Hole *g_holes;
static uint32_t g_nholes, g_holes_cap;
static uint64_t g_window_next = NVN_GPU_WINDOW_BASE, g_window_used, g_window_reused, g_window_logged;

static uint64_t whole_pages(uint64_t size) { return (size + NVN_SPARSE_PAGE - 1) & ~(NVN_SPARSE_PAGE - 1); }

static uint64_t window_alloc(uint64_t size) {
    if (size > NVN_GPU_WINDOW_SIZE) nvn_fail("nvnMemoryPoolInitialize", "pool exceeds the GPU window");
    int reuse = cfg_bool("tex-release");
    uint64_t n = whole_pages(size), done = reuse ? gfx_backend()->completed() : 0, at = 0;
    plat_mutex_lock(&g_window_lock);
    for (uint32_t i = 0; reuse && i < g_nholes; i++) {
        Hole *h = &g_holes[i];
        if (h->size < n || h->fence > done) continue;
        at = h->at, h->at += n, h->size -= n, g_window_reused++;
        if (!h->size) memmove(h, h + 1, (g_nholes-- - i - 1) * sizeof *h);
        break;
    }
    if (!at && n > NVN_GPU_WINDOW_BASE + NVN_GPU_WINDOW_SIZE - g_window_next) {
        uint64_t used = g_window_used;
        plat_mutex_unlock(&g_window_lock);
        nvn_fail("nvnMemoryPoolInitialize", "GPU window full: %#llx bytes asked, %llu MiB of %llu in use",
                 (unsigned long long)size, (unsigned long long)(used >> 20), NVN_GPU_WINDOW_SIZE >> 20);
    }
    if (!at) at = g_window_next, g_window_next += n;
    g_window_used += n;
    uint64_t high = (g_window_next - NVN_GPU_WINDOW_BASE) >> 20, used = g_window_used >> 20, reused = g_window_reused;
    int log_it = high >= g_window_logged + WINDOW_LOG_STEP;
    if (log_it) g_window_logged = high - high % WINDOW_LOG_STEP;
    plat_mutex_unlock(&g_window_lock);
    if (log_it)
        rt_log("nvn: GPU window: high-water mark %llu MiB of %llu (%llu in use, %llu ranges used again so far)",
               (unsigned long long)high, NVN_GPU_WINDOW_SIZE >> 20, (unsigned long long)used,
               (unsigned long long)reused);
    return at;
}

static void window_free(uint64_t at, uint64_t size) {
    int reuse = cfg_bool("tex-release");
    uint64_t n = whole_pages(size), fence = reuse ? gfx_backend()->fence() : 0;
    plat_mutex_lock(&g_window_lock);
    g_window_used -= n;
    if (!reuse) {
        plat_mutex_unlock(&g_window_lock);
        return;
    }
    uint32_t i = 0;
    while (i < g_nholes && g_holes[i].at < at) i++;
    Hole *prev = i ? &g_holes[i - 1] : NULL, *next = i < g_nholes ? &g_holes[i] : NULL;
    if (prev && prev->at + prev->size == at) {
        prev->size += n, prev->fence = prev->fence > fence ? prev->fence : fence;
        if (next && prev->at + prev->size == next->at) {
            prev->size += next->size, prev->fence = prev->fence > next->fence ? prev->fence : next->fence;
            memmove(next, next + 1, (g_nholes-- - i - 1) * sizeof *next);
        }
    } else if (next && at + n == next->at) {
        next->at = at, next->size += n, next->fence = next->fence > fence ? next->fence : fence;
    } else {
        if (g_nholes == g_holes_cap) {
            g_holes_cap = g_holes_cap ? g_holes_cap * 2 : 256;
            if (!(g_holes = realloc(g_holes, g_holes_cap * sizeof *g_holes))) rt_fatal("nvn: out of host memory");
        }
        memmove(&g_holes[i + 1], &g_holes[i], (g_nholes - i) * sizeof *g_holes);
        g_holes[i] = (Hole){at, n, fence};
        g_nholes++;
    }
    plat_mutex_unlock(&g_window_lock);
}

void nvn_window_counts(uint64_t *in_use, uint64_t *high_water, uint64_t *reused) {
    plat_mutex_lock(&g_window_lock);
    *in_use = g_window_used, *high_water = g_window_next - NVN_GPU_WINDOW_BASE, *reused = g_window_reused;
    plat_mutex_unlock(&g_window_lock);
}

// NVNboolean nvnMemoryPoolInitialize(NVNmemoryPool *pool, const NVNmemoryPoolBuilder *builder). The builder (the
// driver's layout): flags +4, memory +0x10, size +0x18.
NVN_HOST(nvnMemoryPoolInitialize) {
    uint8_t *g = arg_p(c, 0);
    const uint8_t *b = arg_p(c, 1);
    uint32_t flags;
    uint64_t mem, size;
    memcpy(&flags, b + 4, 4), memcpy(&mem, b + 0x10, 8), memcpy(&size, b + 0x18, 8);
    int virt = (flags & F_VIRTUAL) != 0, phys = (flags & F_PHYSICAL) != 0;
    if (virt && phys) nvn_fail("nvnMemoryPoolInitialize", "flags %#x: both physical and virtual", flags);
    uint64_t gran = virt || phys ? NVN_SPARSE_PAGE : 0x1000;
    if ((!virt && !mem) || !size || (mem & 0xFFF) || (size & (gran - 1)))
        nvn_fail("nvnMemoryPoolInitialize", "flags %#x memory %#llx size %#llx (%#llx aligned)", flags,
                 (unsigned long long)mem, (unsigned long long)size, (unsigned long long)gran);
    // doc: docs/dev/reference/nvn-objects.md#pool-memory-is-resident
    // The console pins a pool's pages for the GPU; here the game's heap and alias pages are committed on first touch,
    // so they are committed now: a back end hands them to the driver (Vulkan host import), and NVIDIA 621.47 on Windows
    // refuses an import of reserved, uncommitted pages with VK_ERROR_OUT_OF_DEVICE_MEMORY and then refuses every later
    // host-visible allocation of the process (self-test gfx-vk-import; docs/dev/symptoms.md). Host memory (a replay's
    // pools) is not guest memory and is left alone.
    if (!virt && !mem_guest_ok(mem, size, 0))
        nvn_fail("nvnMemoryPoolInitialize", "memory %#llx size %#llx is not mapped guest memory", (unsigned long long)mem,
                 (unsigned long long)size);
    memset(g, 0, POOL_DRIVER_BYTES);
    NvnPool *p = nvn_obj_new(&nvn_fam_pool, g);
    p->flags = flags & 0x1FFFFF, p->mem = virt ? NULL : (uint8_t *)(uintptr_t)mem, p->size = size;
    if (virt && !(p->pages = calloc(size / NVN_SPARSE_PAGE, sizeof *p->pages))) rt_fatal("nvn: out of host memory");
    if (phys) p->gpu = 0;
    else p->gpu = virt || (flags & F_NO_CPU) ? window_alloc(size) : mem;
    publish(p);
    if (!phys) range_add(p);
    GfxPool i = info(p);
    gfx_backend()->pool(&i, 1);
    ret_x(c, 1);
}

NVN_HOST(nvnMemoryPoolFinalize) {
    NvnPool *p = nvn_pool_of(arg_p(c, 0), "nvnMemoryPoolFinalize");
    GfxPool i = info(p);
    if (p->gpu) range_del(p->h.serial);
    gfx_backend()->pool(&i, 0);
    // doc: docs/dev/reference/nvn-objects.md#the-gpu-window
    if (p->gpu && (p->flags & (F_VIRTUAL | F_NO_CPU))) window_free(p->gpu, p->size);
    free(p->pages);
    nvn_obj_free(&nvn_fam_pool, arg_p(c, 0), "nvnMemoryPoolFinalize");
}

#define POOL(proc) NvnPool *p = nvn_pool_of(arg_p(c, 0), proc)
NVN_HOST(nvnMemoryPoolSetDebugLabel) { POOL("nvnMemoryPoolSetDebugLabel"); nvn_label(&p->h, arg_p(c, 1)); }
NVN_HOST(nvnMemoryPoolMap) {
    POOL("nvnMemoryPoolMap");
    ret_x(c, (p->flags & F_NO_CPU) || !p->mem ? 0 : (uint64_t)(uintptr_t)p->mem);
}
NVN_HOST(nvnMemoryPoolGetBufferAddress) { POOL("nvnMemoryPoolGetBufferAddress"); ret_x(c, p->gpu); }
NVN_HOST(nvnMemoryPoolGetFlags) { POOL("nvnMemoryPoolGetFlags"); ret_x(c, p->flags); }
NVN_HOST(nvnMemoryPoolGetSize) { POOL("nvnMemoryPoolGetSize"); ret_x(c, p->size); }

// ---- sparse mappings
typedef struct { uint64_t physical; int64_t phys_off, virt_off; uint64_t size; int32_t storage_class, pad; } MapRequest;
_Static_assert(sizeof(MapRequest) == 0x28, "NVNmappingRequest");

static const char *check_request(const NvnPool *v, const MapRequest *r, NvnPool **phys) {
    *phys = NULL;
    uint64_t end = (uint64_t)r->virt_off + r->size;
    if (r->virt_off < 0 || r->phys_off < 0 || !r->size) return "a negative or empty range";
    if (((uint64_t)r->virt_off | (uint64_t)r->phys_off | r->size) % NVN_SPARSE_PAGE) return "not 64 KiB aligned";
    if (end < r->size || end > v->size) return "past the virtual pool";
    if (!r->physical) return NULL;   // unmaps
    NvnPool *p = nvn_pool_of((const void *)(uintptr_t)r->physical, "nvnMemoryPoolMapVirtual");
    if (!(p->flags & F_PHYSICAL)) return "the source is not a physical pool";
    uint64_t pend = (uint64_t)r->phys_off + r->size;
    if (pend < r->size || pend > p->size) return "past the physical pool";
    *phys = p;
    return NULL;
}

// NVNboolean nvnMemoryPoolMapVirtual(NVNmemoryPool *pool, int count, const NVNmappingRequest *requests)
NVN_HOST(nvnMemoryPoolMapVirtual) {
    POOL("nvnMemoryPoolMapVirtual");
    int n = nvn_arg_i32(c, 1);
    const MapRequest *r = arg_p(c, 2);
    if (!p->pages) nvn_fail("nvnMemoryPoolMapVirtual", "the pool is not virtual");
    if (n < 0 || (n && !r)) nvn_fail("nvnMemoryPoolMapVirtual", "%d requests at %p", n, (const void *)r);
    for (int i = 0; i < n; i++) {
        NvnPool *src;
        const char *bad = check_request(p, &r[i], &src);
        if (bad) {
            nvn_note("nvnMemoryPoolMapVirtual", "request refused (the console's driver returns false): %s", bad);
            ret_x(c, 0);
            return;
        }
    }
    for (int i = 0; i < n; i++) {
        NvnPool *src;
        check_request(p, &r[i], &src);
        plat_mutex_lock(&g_lock);
        changing_ranges();
        for (uint64_t k = 0; k < r[i].size; k += NVN_SPARSE_PAGE)
            p->pages[((uint64_t)r[i].virt_off + k) / NVN_SPARSE_PAGE] = src ? src->mem + r[i].phys_off + k : NULL;
        plat_mutex_unlock(&g_lock);
        GfxMap m = {p->h.serial, p->gpu + (uint64_t)r[i].virt_off, src ? src->h.serial : 0, (uint64_t)r[i].phys_off, r[i].size};
        gfx_backend()->map(&m);
    }
    ret_x(c, 1);
}

// ---- cache maintenance of a CPU range (MemoryPool/Buffer Flush and Invalidate MappedRange): the host's memory is
// coherent with what the back ends read, so the range is only checked against the pool.
static void mapped_range(NvnPool *p, uint64_t off, uint64_t size, const char *proc) {
    if ((p->flags & F_NO_CPU) || !p->mem) nvn_fail(proc, "the pool has no CPU access");
    if (off > p->size || size > p->size - off) nvn_fail(proc, "range %#llx+%#llx past the pool's %#llx bytes",
                                                        (unsigned long long)off, (unsigned long long)size,
                                                        (unsigned long long)p->size);
}
NVN_HOST(nvnMemoryPoolFlushMappedRange) { POOL("nvnMemoryPoolFlushMappedRange"); mapped_range(p, arg_x(c, 1), arg_x(c, 2), "nvnMemoryPoolFlushMappedRange"); }
NVN_HOST(nvnMemoryPoolInvalidateMappedRange) { POOL("nvnMemoryPoolInvalidateMappedRange"); mapped_range(p, arg_x(c, 1), arg_x(c, 2), "nvnMemoryPoolInvalidateMappedRange"); }

// void nvnBuffer{Flush,Invalidate}MappedRange(const NVNbuffer *buffer, ptrdiff_t offset, size_t size). NVNbuffer is the
// driver's (pool +0x10, offset +0x18, size +0x20).
static void buffer_range(Cpu *c, const char *proc) {
    const uint8_t *b = arg_p(c, 0);
    uint64_t pool, off, size;
    memcpy(&pool, b + 0x10, 8), memcpy(&off, b + 0x18, 8), memcpy(&size, b + 0x20, 8);
    if (arg_x(c, 1) > size || arg_x(c, 2) > size - arg_x(c, 1)) nvn_fail(proc, "range past the buffer");
    mapped_range(nvn_pool_of((const void *)(uintptr_t)pool, proc), off + arg_x(c, 1), arg_x(c, 2), proc);
}
NVN_HOST(nvnBufferFlushMappedRange) { buffer_range(c, "nvnBufferFlushMappedRange"); }
NVN_HOST(nvnBufferInvalidateMappedRange) { buffer_range(c, "nvnBufferInvalidateMappedRange"); }
