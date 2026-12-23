// The game's memory pools as Vulkan buffers: each pool with host memory behind it (CPU-visible pools and physical
// pools) is imported whole (VK_EXT_external_memory_host), so the GPU reads and writes the game's own bytes: no copy,
// no write-back, and what the CPU wrote before a submission is what the GPU sees. A virtual pool has no memory of its
// own; its addresses reach a physical pool's import through the front end's page table (gfx_gpu_to_host).
// doc: docs/dev/reference/vk-memory.md#pools
//
// A discrete GPU reads imported memory over its bus: measured on the court, ~19 ms of GPU work a frame instead of
// ~1.6 ms (vk-memory.md#mirrors). There a pool the GPU reads gets a mirror, a device-local copy at the same offsets:
// - draws read vertices, indices, uniform and read-only storage buffers from the mirror (vk_pool_read);
// - before a job's commands run, the pages the CPU wrote since the mirror's last refresh (the host's write tracking)
//   are copied from the import into the mirror by the GPU, for each pool the job reads through its mirror, so a job
//   sees the bytes as of its start (vk_pool_sync_used; --vk-mirror-sync job: at its start, vk_pool_sync);
// - a pool's mirror is made, and filled whole, after the first job that reads it (that job reads the import); with
//   --vk-mirror-early it is made during recording and filled before use (only the granules read with sync lazy).
//   with --vk-mirror-ahead it is made and filled at a present before any job reads it (vk_pool_present);
// - what the GPU writes (storage stores, copies, fills, uniform updates) goes to the import as before, and the 64 KiB
//   granules it wrote are read from the import from then on (vk_pool_wrote), so no write-back is needed.
// Without write tracking, on an integrated GPU (its memory is the host's) or with --vk-pools import, pools are read
// in place.
//
// A driver without host import (or --vk-pools copy) gets copies (vk_pool_copy.c, vk-memory.md#copy-mode). When a pool
// is imported (--vk-pools-lazy): vk_pool_lazy.c and the helper thread's vk_pool_import.c (vk-memory.md#lazy-import).
#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "base/mem_account.h"
#include "memory/mem.h"
#include "nvn/nvn.h"
#include "vk_hold.h"
#include "vk_int.h"
#include "vk_pool_import.h"
#include "vk_pool_int.h"
#include "vk_pool_reads.h"
#include "vk_tex_prefetch.h"

Import *g_pool_imp;
uint32_t g_pool_nimp;
static uint32_t g_cap;
PlatMutex g_pool_lock;
int g_pool_mode = POOLS_UNDECIDED;
static int g_last_mode = POOLS_UNDECIDED;   // kept after the end (self-tests)
static uint64_t g_mirror_bytes, g_mirror_budget, g_wanted;
static uint64_t g_scan_ns, g_scans, g_sync_jobs, g_copied, g_regions, g_refused, g_gpu_granules, g_made_mirrors;

// --vk-mirror-sync: when a job's mirrors are brought up to date. doc: docs/dev/reference/vk-memory.md#mirror-refresh
// - use (the default): only the 64 KiB granules the job's commands read through a mirror are asked for their written
//   pages, after the job is recorded; the copies go into a command buffer submitted just before the job's
//   (vk_pool_sync_used).
// - job (as before 2026-12-11): at the job's start, every pool read in the last three jobs, whole: 40 GetWriteWatch
//   calls a job on the Academy clay court (RTX 5080, 2026-12-11, 433377c). use: 15 a job, and the replay thread's
//   recording 1.1 ms a frame shorter (vk-memory.md#mirror-refresh).
enum { SYNC_JOB, SYNC_USE };
static int g_sync = SYNC_USE;
static int g_lazy_fill;       // sync lazy: like use, but fill an early mirror one granule at a time
static int g_direct_uncached;
static VkReadCache g_read_cache;
static VkArena *g_banks;       // the part being recorded copies small reads there (snapshot)
static uint64_t g_job;         // the replay thread's job count (vk_pool_job_begin)
static uint64_t g_job_seq;     // the job whose parts are being recorded: one submission of the game's
static uint64_t g_asked_skips; // granules an earlier part of the same job had already asked for
static uint64_t g_snaps, g_snap_bytes, g_snap_again;   // --vk-frame-overlap: small reads copied when recorded (snapshot)
static int g_overlap;          // --vk-frame-overlap: mirrors are filled from copies made at the recording
static unsigned g_holds;       // VK_HOLD_* of the job being recorded (replay thread)
static int g_job_use;          // the job being recorded refreshes the mirrors it reads after its recording
static uint64_t g_reads;       // use: mirrors read, summed over the jobs (the end line: pools a job)
static uint64_t g_scan_bytes;  // bytes whose written pages were asked for (the end line: MiB a job)
enum { RG_JOIN = 8 };          // use: read runs this many granules apart (512 KiB) or closer are asked in one call
static uint64_t *g_pages;      // plat_mem_written's output (replay thread, under g_pool_lock)
static uint64_t g_pages_cap;
// --vk-mirror-early (use only): a pool's mirror is made when a job's recording first reads the pool, so that job reads
// device-local memory, not the import over the bus. doc: docs/dev/reference/vk-memory.md#mirror-early
static int g_early;
static uint64_t g_early_made;  // the mirrors made so (the end line; the self-test)
// --vk-mirror-ahead (use only): at each present of the replay thread, up to AHEAD_BYTES of the mirrors of the pools the
// CPU wrote are made and filled, oldest pool first, so the job that first reads them finds them.
// doc: docs/dev/reference/vk-memory.md#mirror-ahead
// 2 MiB a present: the copies read the import over the bus at 122.6 MiB / 43.6 ms (RTX 5080, Academy clay, 2026-12-12,
// vk-memory.md#mirror-early), so 2 MiB is ~0.7 ms of the present job's GPU time, 4 % of a 60 fps frame. The court's
// 199 MiB then take ~100 presents (1.7 s at 60 fps) of a loading screen that lasts longer; the rest is made by the early
// path when the court's first job reads it.
enum { OVERLAP_STAGE_MAX = 8 << 20 };   // a job copies ~0.4 MiB in a match (RTX 5080, 2026-12-22); 8 MiB is ~1 ms
enum { AHEAD_BYTES = 2 << 20, AHEAD_SCANS = 8, AHEAD_RETRY = 30 };
static int g_ahead;                      // on: use sync, mirror mode (atomic: the replay thread reads, the start writes)
static uint64_t g_ahead_budget = AHEAD_BYTES;   // a present's bytes (a self-test lowers it)
static uint64_t g_ahead_presents, g_ahead_made, g_ahead_used, g_ahead_copied, g_ahead_tail;
static uint64_t g_ahead_held;   // presents that did nothing: the import helper had a pool to import (vk_pool_present)
static uint64_t g_unused_bytes, g_unused_limit;   // mirrors made ahead and not read yet; the most they may hold
static VkBufferCopy *g_cp;
static uint32_t g_cp_cap;

static VkBuf g_zero;
static uint64_t g_failed, g_next_id;

static int g_import_heap = -1;   // the heap the driver counts imported host memory in (the account's row); -1 none yet
                                 // (atomic: written by whichever thread imports)

void vk_pool_count_failed(void) { __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); }

int vk_pool_import_range(uint8_t *lo, uint64_t size, VkBuffer *buf, VkDeviceMemory *mem) {
    VkMemoryHostPointerPropertiesEXT hp = {VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT};
    VkResult r = vkGetMemoryHostPointerPropertiesEXT(g_vk.dev, VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT,
                                                     lo, &hp);
    if (r != VK_SUCCESS || !hp.memoryTypeBits) {
        rt_log("vk pool: the driver cannot import host memory at %p (%s)", (void *)lo, vk_result_name(r));
        return 0;
    }
    VkExternalMemoryBufferCreateInfo eb = {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, NULL,
                                           VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT};
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, &eb, 0, size, VK_POOL_USAGE, VK_SHARING_MODE_EXCLUSIVE};
    VK_CHECK(vkCreateBuffer(g_vk.dev, &bi, NULL, buf));
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(g_vk.dev, *buf, &req);
    int type = vk_mem_type(req.memoryTypeBits & hp.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (type < 0) type = vk_mem_type(req.memoryTypeBits & hp.memoryTypeBits, 0);
    if (type < 0) {
        rt_log("vk pool: no memory type both the buffer (%#x) and the import (%#x) allow", req.memoryTypeBits,
               hp.memoryTypeBits);
        vkDestroyBuffer(g_vk.dev, *buf, NULL);
        return 0;
    }
    VkImportMemoryHostPointerInfoEXT ii = {VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT, NULL,
                                           VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, lo};
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &ii, size, (uint32_t)type};
    r = vkAllocateMemory(g_vk.dev, &ai, NULL, mem);
    if (r == VK_SUCCESS) __atomic_store_n(&g_import_heap, (int)g_vk.memp.memoryTypes[type].heapIndex, __ATOMIC_RELAXED);
    if (r != VK_SUCCESS) {
        rt_log("vk pool: importing %llu bytes at %p failed (%s)", (unsigned long long)size, (void *)lo,
               vk_result_name(r));
        vkDestroyBuffer(g_vk.dev, *buf, NULL);
        return 0;
    }
    VK_CHECK(vkBindBufferMemory(g_vk.dev, *buf, *mem, 0));
    return 1;
}

// The first pool decides how pools are read: in place, or through mirrors (above).
static void decide(const uint8_t *lo, uint64_t n) {   // g_pool_lock held
    g_scan_ns = g_scans = g_sync_jobs = g_copied = g_regions = g_refused = g_gpu_granules = g_made_mirrors = 0;
    vk_pool_lazy_start();
    const char *want = g_vkcfg.pools && *g_vkcfg.pools ? g_vkcfg.pools : "auto";
    uint64_t heap = 0;
    for (uint32_t i = 0; i < g_vk.memp.memoryHeapCount; i++)
        if (g_vk.memp.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT && g_vk.memp.memoryHeaps[i].size > heap)
            heap = g_vk.memp.memoryHeaps[i].size;
    g_mirror_budget = heap / 2;   // the rest for textures and render targets
    g_pages_cap = n / 4096 + 1;
    g_pages = malloc(g_pages_cap * sizeof *g_pages);
    int tracked = g_pages && plat_mem_written((uint64_t)(uintptr_t)lo, n, g_pages, 0) >= 0;
    vk_pool_copy_start();
    const char *why;
    if (!strcmp(want, "copy") || !g_vk.caps.host_import) {
        why = g_vk.caps.host_import ? "--vk-pools copy" : "the driver cannot import host memory";
        if (!tracked)
            rt_fatal("vk: %s and this host does not say which pages the CPU wrote, so the game's memory cannot reach "
                     "the GPU. Use a driver with VK_EXT_external_memory_host (docs/dev/reference/vk-caps.md#host-import)",
                     why);
        g_pool_mode = g_last_mode = POOLS_COPY;
        rt_log("vk pool: pools are copied to device buffers (%s): the CPU's writes go up at each job's start, the GPU's "
               "come back at its end (vk-memory.md#copy-mode)", why);
        return;
    }
    if (!strcmp(want, "import")) g_pool_mode = POOLS_IMPORT, why = "--vk-pools import";
    else if (!tracked) g_pool_mode = POOLS_IMPORT, why = "this host does not tell which pages the CPU wrote";
    else if (!strcmp(want, "mirror")) g_pool_mode = POOLS_MIRROR, why = "--vk-pools mirror";
    else if (g_vk.caps.discrete) g_pool_mode = POOLS_MIRROR, why = "a discrete GPU reads host memory over its bus";
    else g_pool_mode = POOLS_IMPORT, why = "this GPU is not discrete: host memory is its own";
    g_last_mode = g_pool_mode;
    const char *sync = cfg_str("vk-mirror-sync");
    g_sync = sync && !strcmp(sync, "job") ? SYNC_JOB : SYNC_USE;
    g_lazy_fill = sync && !strcmp(sync, "lazy");
    g_early = cfg_bool("vk-mirror-early"), g_early_made = 0;
    g_overlap = cfg_bool("vk-frame-overlap");
    g_snaps = g_snap_bytes = g_snap_again = 0;
    if (sync && *sync && strcmp(sync, "job") && strcmp(sync, "use") && !g_lazy_fill)
        rt_say("vk: --vk-mirror-sync %s is not use, lazy or job: use", sync);
    g_unused_limit = g_mirror_budget / 4 < (512ull << 20) ? g_mirror_budget / 4 : (512ull << 20);
    g_ahead_presents = g_ahead_made = g_ahead_used = g_ahead_copied = g_ahead_tail = g_unused_bytes = g_ahead_held = 0;
    __atomic_store_n(&g_ahead, g_pool_mode == POOLS_MIRROR && g_sync == SYNC_USE && cfg_bool("vk-mirror-ahead"),
                     __ATOMIC_RELEASE);
    g_direct_uncached = !strcmp(want, "auto") && g_sync == SYNC_USE && !g_lazy_fill;
    g_reads = 0;
    if (g_pool_mode == POOLS_MIRROR)
        rt_log("vk pool: pools the GPU reads get a device-local mirror (%s; up to %llu MiB, refreshed %s, "
               "vk-memory.md#mirrors)", why, (unsigned long long)(g_mirror_budget >> 20),
               g_lazy_fill ? "for the pools each job reads (vk-mirror-sync lazy)" :
               g_sync == SYNC_USE ? "for the pools each job reads (vk-mirror-sync use)"
                                  : "at each job's start for the pools read in the last three (vk-mirror-sync job)");
    else
        rt_log("vk pool: pools are read in place, in host memory (%s; vk-memory.md#mirrors)", why);
}

void vk_pool_made(const GfxPool *p) {
    if (!p->mem || !p->size) return;   // a virtual pool: its pages are imported as part of physical pools
    uint64_t a = g_vk.caps.host_import && g_vk.caps.import_align ? g_vk.caps.import_align : 4096;
    uint8_t *lo = (uint8_t *)((uintptr_t)p->mem & ~(uintptr_t)(a - 1));
    uint8_t *hi = (uint8_t *)(((uintptr_t)p->mem + p->size + a - 1) & ~(uintptr_t)(a - 1));
    plat_mutex_lock(&g_pool_lock);
    if (g_pool_mode == POOLS_UNDECIDED) decide(lo, (uint64_t)(hi - lo));
    int lazy = vk_pool_lazy_mode();
    for (uint32_t i = 0; i < g_pool_nimp; i++)   // two pools in one aligned stretch: a page shared at the seam
        if (!g_pool_imp[i].dead_after && lo < g_pool_imp[i].hi && hi > g_pool_imp[i].lo) {
            rt_log("vk pool: pool %llu at %p overlaps import of pool %llu: its seam pages are imported once",
                   (unsigned long long)p->serial, (void *)p->mem, (unsigned long long)g_pool_imp[i].serial);
            if (lo < g_pool_imp[i].hi && lo >= g_pool_imp[i].lo) lo = g_pool_imp[i].hi;
            if (hi > g_pool_imp[i].lo && hi <= g_pool_imp[i].hi) hi = g_pool_imp[i].lo;
        }
    plat_mutex_unlock(&g_pool_lock);
    if (hi <= lo) return;
    VkBuffer buf = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    VkBuf own = {0};
    int copy = g_pool_mode == POOLS_COPY;
    uint64_t n = (uint64_t)(hi - lo);
    // doc: docs/dev/reference/vk-memory.md#lazy-import
    // A texture or shader pool often has no buffer users at all. Even a background host import can
    // serialize unrelated queue submissions in the driver. Only stage fully owned, write-tracked pages.
    // doc: docs/dev/reference/vk-memory.md#staging-mirrors
    int uncached = p->flags == (NVN_MEMORY_POOL_FLAGS_CPU_CACHED | NVN_MEMORY_POOL_FLAGS_GPU_UNCACHED);
    // A direct pool cannot benefit from staging. Let the helper fault in and import it before first use.
    int direct = g_pool_mode == POOLS_MIRROR && g_direct_uncached && uncached;
    int staged = lazy == 3 && g_pool_mode == POOLS_MIRROR && g_sync == SYNC_USE && g_early &&
                 !direct && lo == p->mem && hi == p->mem + p->size;
    // Of the game's pools the CPU cannot access, only its GPU buffers' has these flags: the helper imports it early.
    // Not with whole host reservations: its pages, committed that soon, lengthen the walk of every later import.
    int buffers = lazy >= 2 && cfg_bool("vk-pool-run-break") &&
                  p->flags == (NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS | NVN_MEMORY_POOL_FLAGS_GPU_CACHED |
                               NVN_MEMORY_POOL_FLAGS_COMPRESSIBLE);
    int imp = copy || !lazy                                      ? IMP_DONE
              : buffers                                          ? IMP_QUEUED
              : p->flags & NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS ? IMP_LAZY
              : staged                                         ? IMP_STAGED
              : lazy >= 2                                      ? IMP_QUEUED
                                                               : IMP_DONE;
    if (imp == IMP_DONE && (copy ? !vk_pool_copy_make(lo, n, &own) : !vk_pool_import_range(lo, n, &buf, &mem))) {
        vk_pool_count_failed();
        rt_say("vk: pool %llu (%llu bytes, flags %#x) could not be %s: draws reading it read zeros",
               (unsigned long long)p->serial, (unsigned long long)p->size, p->flags, copy ? "copied" : "imported");
        return;
    }
    uint64_t *dirty = NULL, *wb = NULL;
    if (copy) {
        buf = own.buf;
        dirty = calloc((size_t)((n >> 12) + 63) / 64, 8), wb = calloc((size_t)(n >> 12) + 1, 8);
        if (!dirty || !wb) rt_fatal("vk: out of host memory for a pool copy's page lists");
    }
    if (buf) vk_name(VK_OBJECT_TYPE_BUFFER, (uint64_t)buf, "pool %llu flags %#x", (unsigned long long)p->serial, p->flags);
    plat_mutex_lock(&g_pool_lock);
    vk_reads_changed(&g_read_cache);
    if (g_pool_nimp == g_cap) {
        g_cap = g_cap ? g_cap * 2 : 256;
        g_pool_imp = realloc(g_pool_imp, g_cap * sizeof *g_pool_imp);
        if (!g_pool_imp) rt_fatal("vk: out of host memory for the pools' table");
    }
    uint32_t i = 0;
    while (i < g_pool_nimp && g_pool_imp[i].lo < lo) i++;
    memmove(&g_pool_imp[i + 1], &g_pool_imp[i], (g_pool_nimp - i) * sizeof *g_pool_imp);
    uint64_t id = ++g_next_id;
    // The driver can require a wider aligned range. Never touch padding outside the game's pool.
    int prefault = imp == IMP_QUEUED && lo >= p->mem && hi <= p->mem + p->size && (uncached || buffers);
    // A tiny buffer read can otherwise trigger a 256 MiB fill. Keep tracking GPU writes for texture checks.
    // doc: docs/dev/reference/vk-memory.md#mirrors
    g_pool_imp[i] = (Import){.lo = lo, .hi = hi, .serial = p->serial, .flags = p->flags, .buf = buf, .mem = mem,
                        .mstate = direct ? M_DIRECT : M_NONE, .mirror = own, .copy = copy, .fresh = copy,
                        .dirty = dirty, .wb = wb,
                        .imp = imp, .prefault = prefault, .id = id};
    g_pool_nimp++;
    vk_pool_lazy_made(imp, n);
    plat_mutex_unlock(&g_pool_lock);
    if (imp == IMP_QUEUED) vk_pool_bg_add(lo, id);   // after the table has it, with g_pool_lock let go (taken alone)
}

void vk_pool_gone(const GfxPool *p) {
    // The game may use the pool's memory for something else from here on, and it only knows of the work it was told is
    // done: that work must be off the GPU, reads and writes in place included.
    // doc: docs/dev/reference/vk-backend.md#frame-overlap
    if (g_overlap) vk_sync_wait(vk_sync_released(), ~0ull);
    plat_mutex_lock(&g_pool_lock);
    for (uint32_t i = 0; i < g_pool_nimp; i++) {
        Import *m = &g_pool_imp[i];
        if (m->serial != p->serial || m->dead_after) continue;
        if (m->imp == IMP_BUSY) {   // being imported with the lock let go: finalized once that ended
            vk_pool_wait_import(m);
            i = UINT32_MAX;   // the table may have moved: from the start again
            continue;
        }
        if (m->imp == IMP_QUEUED) vk_pool_lazy_dropped();   // never imported: the helper passes it by
        uint64_t f = vk_sync_fence();
        vk_reads_changed(&g_read_cache);
        vk_pool_small_drop(m->lo, m->hi);
        m->dead_after = f ? f : 1;
    }
    plat_mutex_unlock(&g_pool_lock);
}

void vk_pool_gc(uint64_t completed) {
    plat_mutex_lock(&g_pool_lock);
    for (uint32_t i = 0; i < g_pool_nimp;) {
        Import *m = &g_pool_imp[i];
        if (m->dead_after && m->dead_after <= completed) {
            if (m->ahead) g_unused_bytes -= (uint64_t)(m->hi - m->lo);
            if (m->mstate == M_ON) g_mirror_bytes -= (uint64_t)(m->hi - m->lo), vk_buf_free(&m->mirror);
            free(m->gw), free(m->wrote), free(m->dirty), free(m->wb), free(m->rg);
            if (m->copy) vk_buf_free(&m->mirror);
            else vkDestroyBuffer(g_vk.dev, m->buf, NULL), vkFreeMemory(g_vk.dev, m->mem, NULL);
            vk_reads_changed(&g_read_cache);
            memmove(m, m + 1, (g_pool_nimp - i - 1) * sizeof *m);
            g_pool_nimp--;
        } else {
            i++;
        }
    }
    plat_mutex_unlock(&g_pool_lock);
}

void vk_pool_mapped(const GfxMap *m) { (void)m; }   // the front end's page table is what gfx_gpu_to_host reads

Import *vk_pool_find(const uint8_t *host) {   // g_pool_lock held: the live import holding host
    uint32_t lo = 0, hi = g_pool_nimp;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        if (g_pool_imp[mid].lo <= host) lo = mid + 1;
        else hi = mid;
    }
    for (uint32_t i = lo; i-- > 0;) {
        if (host >= g_pool_imp[i].hi) return NULL;
        if (!g_pool_imp[i].dead_after) return &g_pool_imp[i];
    }
    return NULL;
}

static int granules_written(const Import *m, uint64_t off, uint64_t n) {
    if (!m->gw || !n) return 0;
    for (uint64_t g = off >> GRAN_SHIFT, e = (off + n - 1) >> GRAN_SHIFT; g <= e; g++)
        if (m->gw[g >> 3] >> (g & 7) & 1) return 1;
    return 0;
}

enum { WROTE_MAX = 1024 };   // ranges kept for a pool; a match has a handful, a load's copies some tens

static uint32_t wrote_at(const Import *m, uint64_t off) {   // the first range that ends after off
    uint32_t lo = 0, hi = m->nwrote;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        if (m->wrote[mid].to <= off) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

// Whether the GPU writes any byte of [off, off+n), exactly.
static int bytes_written(const Import *m, uint64_t off, uint64_t n) {
    if (!granules_written(m, off, n)) return 0;
    uint32_t i = wrote_at(m, off);
    return m->wrote_lost || (i < m->nwrote && m->wrote[i].from < off + n);
}

static void add_wrote(Import *m, uint64_t from, uint64_t to) {
    if (m->wrote_lost || from >= to) return;
    uint32_t i = wrote_at(m, from ? from - 1 : 0), k = i;   // joined with a range that only touches it
    if (i < m->nwrote && m->wrote[i].from <= from && m->wrote[i].to >= to) return;
    for (; k < m->nwrote && m->wrote[k].from <= to; k++) {
        if (m->wrote[k].from < from) from = m->wrote[k].from;
        if (m->wrote[k].to > to) to = m->wrote[k].to;
    }
    if (k == i && m->nwrote == m->wrote_cap) {
        uint32_t cap = m->wrote_cap ? m->wrote_cap * 2 : 8;
        VkWrote *w = cap <= WROTE_MAX ? realloc(m->wrote, cap * sizeof *w) : NULL;
        if (!w) {
            m->wrote_lost = 1;
            return;
        }
        m->wrote = w, m->wrote_cap = cap;
    }
    memmove(&m->wrote[i + 1], &m->wrote[k], (m->nwrote - k) * sizeof *m->wrote);
    m->nwrote = m->nwrote - (k - i) + 1;
    m->wrote[i] = (VkWrote){from, to};
}

// use: the granules of [off, off+n) a command of the job being recorded reads through m's mirror (g_pool_lock held).
static void mark_read(Import *m, uint64_t off, uint64_t n) {
    uint64_t ngran = ((uint64_t)(m->hi - m->lo) + (1u << GRAN_SHIFT) - 1) >> GRAN_SHIFT;
    if (!m->rg) {
        size_t words = (size_t)(ngran + 63) / 64;
        int partial = g_lazy_fill && m->fill;
        m->rg = calloc(partial ? 3 * words : 2 * words, sizeof *m->rg);
        if (!m->rg) rt_fatal("vk: out of host memory for a mirror's reads");
        m->asked = m->rg + words, m->asked_job = 0;
        if (partial) {
            m->filled = m->rg + 2 * words;
            m->fill = 0;
        }
    }
    uint64_t g0 = off >> GRAN_SHIFT, g1 = (off + (n ? n : 1) - 1) >> GRAN_SHIFT;
    if (g1 >= ngran) g1 = ngran - 1;
    for (uint64_t g = g0; g <= g1;) {
        if (!(g % 64) && g + 63 <= g1) m->rg[g / 64] = ~0ull, g += 64;
        else m->rg[g / 64] |= 1ull << (g % 64), g++;
    }
}

static int mirror_make(Import *m, uint64_t baseline, int ahead);
static void pages_room(uint64_t n) {   // g_pages holds the page list of n bytes (g_pool_lock held)
    if (n / 4096 + 1 <= g_pages_cap) return;
    g_pages_cap = n / 4096 + 1;
    g_pages = realloc(g_pages, g_pages_cap * sizeof *g_pages);
    if (!g_pages) rt_fatal("vk: out of host memory for the pool mirrors' page lists");
}

// A mirror consumes the host's write bits. Keep a generation for each 64 KiB region it found written,
// shared by all textures over those bytes. Addresses that share a slot can only force an extra hash.
// All accesses hold g_pool_lock. A failed multi-reservation query may already have reset its first part.
// doc: docs/dev/reference/vk-backend.md#textures
enum { RESET_SLOTS = 1 << 16 };
static uint64_t g_write_seq = 1, g_reset_at[RESET_SLOTS], g_reset_failed;

static int64_t mirror_written(uint64_t addr, uint64_t n) {
    int64_t count = plat_mem_written(addr, n, g_pages, 1);
    if (count < 0) g_reset_failed = ++g_write_seq;
    if (count > 0) {
        g_write_seq++;
        for (int64_t i = 0; i < count; i++) g_reset_at[(g_pages[i] >> GRAN_SHIFT) % RESET_SLOTS] = g_write_seq;
    }
    return count;
}

// The 64 KiB granules of guest memory a GPU store ever reached, whichever pool held them (the CPU's write tracking does
// not see those). Like g_reset_at, two addresses that share a slot can only make an answer more careful.
static uint64_t g_gpu_ever[RESET_SLOTS / 64];
static void mark_gpu_ever(const uint8_t *host, uint64_t n) {   // g_pool_lock held
    uint64_t g = (uintptr_t)host >> GRAN_SHIFT, end = ((uintptr_t)host + n - 1) >> GRAN_SHIFT;
    if (end - g >= RESET_SLOTS) memset(g_gpu_ever, 0xff, sizeof g_gpu_ever);
    else for (; g <= end; g++) g_gpu_ever[g % RESET_SLOTS / 64] |= 1ull << (g % 64);
}

// Pages the system hands out are zero. They still are when the CPU's write tracking holds no write, it was never reset
// there (a mirror resets it), and no GPU store reached them. Asking costs microseconds; reading the bytes of memory
// nobody touched makes the system hand out every page first. doc: docs/dev/reference/vk-formats.md#virtual-textures
int vk_pool_never_written(const uint8_t *host, uint64_t n) {
    if (!n || g_pool_mode != POOLS_MIRROR) return 0;
    uint64_t addr = (uintptr_t)host, start = addr & ~4095ull, bytes = ((addr + n + 4095) & ~4095ull) - start;
    plat_mutex_lock(&g_pool_lock);
    int never = !g_reset_failed;
    for (uint64_t g = addr >> GRAN_SHIFT; never && g <= (addr + n - 1) >> GRAN_SHIFT; g++)
        never = !g_reset_at[g % RESET_SLOTS] && !(g_gpu_ever[g % RESET_SLOTS / 64] >> (g % 64) & 1);
    if (never) {
        pages_room(bytes);
        never = plat_mem_written(start, bytes, g_pages, 0) == 0;
    }
    plat_mutex_unlock(&g_pool_lock);
    return never;
}

// Check only complete, directly mapped texture storage. GPU stores bypass CPU write tracking.
int vk_pool_texture_clean(const uint8_t *host, uint64_t n, uint64_t serial, uint64_t *stamp) {
    uint64_t last = *stamp;
    *stamp = 0;
    if (!serial || !n || g_pool_mode != POOLS_MIRROR) return 0;
    plat_mutex_lock(&g_pool_lock);
    const Import *m = vk_pool_find(host);
    int clean = 0;
    if (m && m->serial == serial && n <= (uint64_t)(m->hi - host) && !granules_written(m, host - m->lo, n)) {
        uint64_t addr = (uintptr_t)host;
        *stamp = g_write_seq;
        clean = last > 0 && last >= g_reset_failed;
        uint64_t end = (addr + n - 1) >> GRAN_SHIFT;
        for (uint64_t g = addr >> GRAN_SHIFT; clean && g <= end; g++) clean = g_reset_at[g % RESET_SLOTS] <= last;
        if (clean) {
            uint64_t start = addr & ~4095ull, bytes = ((addr + n + 4095) & ~4095ull) - start;
            pages_room(bytes);
            clean = plat_mem_written(start, bytes, g_pages, 0) == 0;
        }
    }
    plat_mutex_unlock(&g_pool_lock);
    return clean;
}

// read: the binding only reads (a mirror may serve it). g_pool_lock is taken here.
static void early_mirror(Import *m) {
    if (m->mstate != M_NONE || !g_early) return;
    uint64_t bytes = (uint64_t)(m->hi - m->lo);
    pages_room(bytes);
    if (mirror_make(m, bytes, 0)) m->fill = 1, g_early_made++;
}

// --vk-frame-overlap: a small read no mirror serves, copied when it is recorded, so the GPU does not need the game's
// memory for it. The same bytes asked for again by the same part come from the same copy.
// doc: docs/dev/reference/vk-backend.md#frame-overlap
enum { SNAP_MAX = 64 << 10, SNAP_SLOTS = 512 };
static struct { uint64_t job; const uint8_t *host; uint64_t n; VkBuffer buf; VkDeviceSize off; } g_snap[SNAP_SLOTS];
static int snap(VkSpan *out, uint64_t n) {   // g_pool_lock held
    uintptr_t key = (uintptr_t)out->host;
    unsigned i = (unsigned)((key >> 4 ^ key >> 13) % SNAP_SLOTS);
    if (g_snap[i].job != g_job || g_snap[i].host != out->host || g_snap[i].n < n) {
        g_snap[i].job = g_job, g_snap[i].host = out->host, g_snap[i].n = n;
        void *p = vk_arena_get(g_banks, n, 256, &g_snap[i].buf, &g_snap[i].off);
        memcpy(p, out->host, n);
        g_snaps++, g_snap_bytes += n;
    } else g_snap_again++;
    out->buf = g_snap[i].buf, out->off = g_snap[i].off, out->avail = n;
    return 1;
}

static int snapshot(const Import *m, VkSpan *out, uint64_t n) {   // g_pool_lock held
    return g_overlap && g_banks && n && n <= SNAP_MAX && !bytes_written(m, out->off, n) && snap(out, n);
}

// Who made the job wait, for the run's report. doc: docs/dev/reference/vk-backend.md#held-jobs
static void hold(unsigned kind, VkHoldWhy why, const Import *m, uint64_t off, uint64_t n) {
    g_holds |= kind;
    vk_hold_note(why, &(VkHoldAt){m->lo, (uint64_t)(m->hi - m->lo), off, n, m->flags});
}

enum { SPAN_WRITE, SPAN_READ, SPAN_SOURCE };   // SOURCE: a copy command reads it (never through a mirror)
static int span_of(uint64_t gpu, uint64_t size, VkSpan *out, int use) {
    int read = use == SPAN_READ;
    uint64_t avail;
    uint8_t *host = gfx_gpu_to_host(gpu, &avail);
    if (!host) return 0;
    // A virtual pool gives 64 KiB pages: the range is one span only where its pages follow each other in host memory.
    uint64_t run = avail;
    while (size && run < size) {
        uint64_t a2;
        uint8_t *next = gfx_gpu_to_host(gpu + run, &a2);
        if (next != host + run) break;
        run += a2;
    }
    if (read && g_job_use && vk_reads_hit(&g_read_cache, host, run, size, out)) return 1;
    plat_mutex_lock(&g_pool_lock);
    Import *m = vk_pool_find(host);
    while (m && m->imp != IMP_DONE) {   // the first command that addresses this pool as a buffer (replay thread)
        if (read && g_job_use && m->imp == IMP_STAGED && !m->gw) {
            early_mirror(m);
            if (m->mstate == M_ON) break;
        }
        if (m->imp == IMP_BUSY) vk_pool_wait_import(m);   // the helper is importing it: its end awaited, never half of it
        else vk_pool_import_now(m, 0);
        m = vk_pool_find(host);
    }
    int ok = m && (m->buf || (m->imp == IMP_STAGED && m->mstate == M_ON));
    // Until a mirror or a copy serves it, the GPU uses the game's own memory, and the CPU can reach it too.
    int ours = ok && !(m->flags & NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS);
    if (ok) {
        uint64_t to_end = (uint64_t)(m->hi - host);
        *out = (VkSpan){m->buf, (VkDeviceSize)(host - m->lo), host, run < to_end ? run : to_end};
        if (read && g_pool_mode == POOLS_MIRROR) {
            uint64_t n = size && size < out->avail ? size : out->avail;
            // Check before requesting a mirror. GPU stores live in the import, and some pools (72 MiB
            // on the clay court) have no other readers. A later disjoint read can still get a mirror.
            // doc: docs/dev/reference/vk-memory.md#mirrors
            if (m->mstate == M_DIRECT || granules_written(m, out->off, n)) {
                if (!g_job_use || !(snapshot(m, out, n) || vk_pool_small_use(host, n, out))) {
                    int wrote = bytes_written(m, out->off, n);
                    if (ours && !g_job_use) g_holds |= VK_HOLD_READ;   // every job is held in these modes
                    else if (ours)
                        hold(VK_HOLD_READ, wrote ? WHY_GPU_WROTE : n > SNAP_MAX ? WHY_LARGE : WHY_NO_MIRROR, m, out->off, n);
                    if (wrote) vk_pool_small_mixed(host, n);
                }
                plat_mutex_unlock(&g_pool_lock);
                return 1;
            }
            if (g_job_use) {   // the mirror is brought up to date for this job after its recording, before it runs
                early_mirror(m);
                if (m->mstate == M_ON) {
                    if (m->ahead) m->ahead = 0, g_unused_bytes -= (uint64_t)(m->hi - m->lo), g_ahead_used++;
                    out->buf = m->mirror.buf, ours = 0;
                    if (m->read_job != g_job) m->read_job = g_job, g_reads++;
                    mark_read(m, out->off, n);
                    // Keep no pointer into the movable table. A later overlapping import would win vk_pool_find().
                    // doc: docs/dev/reference/vk-memory.md#mirror-refresh
                    if (m + 1 == g_pool_imp + g_pool_nimp || m[1].lo >= m->hi) {
                        uint64_t mask = (1ull << GRAN_SHIFT) - 1;
                        *vk_read_slot(&g_read_cache, host) = (VkReadSpan){
                            __atomic_load_n(&g_read_cache.epoch, __ATOMIC_RELAXED), (uintptr_t)m->lo,
                            (uint64_t)(m->hi - m->lo), out->off & ~mask, (out->off + n + mask) & ~mask, out->buf};
                    }
                } else if (m->mstate == M_NONE) {
                    m->mstate = M_WANTED, g_wanted++;
                }
            } else {
                m->mirror_jobs = 3;   // a frame can submit geometry, post-processing and display work separately
                if (m->mirror_ready) out->buf = m->mirror.buf;
                else if (m->mstate == M_NONE) m->mstate = M_WANTED, g_wanted++;
            }
        }
    }
    if (ok && !read && g_job_use && vk_pool_small_use(host, size, out)) ours = 0;
    // a write's reason is noted by vk_pool_wrote, which follows it
    if (ours && g_job_use && use != SPAN_WRITE)
        hold(VK_HOLD_READ, use == SPAN_SOURCE ? WHY_SOURCE : WHY_NO_MIRROR, m, (uint64_t)(host - m->lo), size);
    else if (ours) g_holds |= use == SPAN_WRITE ? VK_HOLD_WRITE : VK_HOLD_READ;
    plat_mutex_unlock(&g_pool_lock);
    return ok;
}

int vk_pool_span(uint64_t gpu, uint64_t size, VkSpan *out) { return span_of(gpu, size, out, SPAN_WRITE); }
int vk_pool_read(uint64_t gpu, uint64_t size, VkSpan *out) { return span_of(gpu, size, out, SPAN_READ); }
int vk_pool_source(uint64_t gpu, uint64_t size, VkSpan *out) { return span_of(gpu, size, out, SPAN_SOURCE); }

// doc: docs/dev/reference/vk-backend.md#frame-overlap
unsigned vk_pool_holds(void) {
    unsigned h = g_holds;
    g_holds = 0;
    return h;
}

void vk_pool_wrote(uint64_t gpu, uint64_t size) {
    vk_tex_prefetch_gpu_wrote(gpu, size);   // a texture queued there is read again after this write
    if (g_pool_mode == POOLS_COPY) {
        while (size) {
            uint64_t avail;
            uint8_t *host = gfx_gpu_to_host(gpu, &avail);
            if (!host || !avail) return;
            uint64_t n = avail < size ? avail : size;
            vk_pool_copy_wrote(host, n);
            gpu += n, size -= n;
        }
        return;
    }
    if (g_pool_mode != POOLS_MIRROR) return;
    while (size) {   // a virtual pool's pages may lie in several imports
        uint64_t avail;
        uint8_t *host = gfx_gpu_to_host(gpu, &avail);
        if (!host || !avail) return;
        uint64_t n = avail < size ? avail : size;
        plat_mutex_lock(&g_pool_lock);
        mark_gpu_ever(host, n);
        Import *m = vk_pool_find(host);
        if (m) {
            vk_reads_changed(&g_read_cache);
            uint64_t ngran = ((uint64_t)(m->hi - m->lo) + (1u << GRAN_SHIFT) - 1) >> GRAN_SHIFT;
            if (!m->gw) m->gw = calloc((size_t)(ngran + 7) / 8, 1);
            if (!m->gw) rt_fatal("vk: out of host memory tracking GPU writes to a pool");
            uint64_t off = (uint64_t)(host - m->lo), end = off + n < (uint64_t)(m->hi - m->lo) ? off + n : (uint64_t)(m->hi - m->lo);
            add_wrote(m, off, end);
            VkHoldWhy why = g_job_use && g_overlap ? vk_pool_small_wrote(host, end > off ? end - off : 0) : WHY_NONE;
            if (why && !(m->flags & NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS))
                hold(VK_HOLD_WRITE, why, m, off, end > off ? end - off : 0);
            for (uint64_t g = off >> GRAN_SHIFT; end > off && g <= (end - 1) >> GRAN_SHIFT; g++)
                if (!(m->gw[g >> 3] >> (g & 7) & 1)) m->gw[g >> 3] |= (uint8_t)(1u << (g & 7)), g_gpu_granules++;
        }
        plat_mutex_unlock(&g_pool_lock);
        gpu += n, size -= n;
    }
}

// The account's rows of the game's pools: parts of the guest heap and alias region rows, by what the CPU may do with
// them, as the committed and the resident bytes the system reports for their ranges now; and how much of them a
// mirror duplicates in GPU memory. doc: docs/dev/reference/memory-budget.md#host-ram
static void account_probe(void) {
    enum { NO_ACCESS, VISIBLE, MIRRORED, HOLDS, NCLASS };
    static const char *const NAME[NCLASS] = {"NVN pools the CPU cannot access (textures)", "NVN pools the CPU can access",
                                             "(either) pools with a mirror in GPU memory",
                                             "(CPU cannot access) pages that hold data (--mem-scan-pools)"};
    // --mem-scan-pools: a page of a pool the CPU cannot access holds something only if the GPU wrote it as a buffer (a
    // streamed texture's bytes); a page that is still all zero is storage only the GPU's images stand for (a render
    // target, a texture never copied through the pool). The count is what importing such pools page by need could
    // leave out of RAM. Reading the pages changes nothing (the import already holds them in RAM); a pool the game
    // frees while it is being read would fault, so this is for measuring on a scene at rest only.
    static int scan = -1;
    if (scan < 0) scan = (int)cfg_int("mem-scan-pools");
    MemRange heap = mem_region("heap");
    uint64_t c[2][NCLASS] = {{0}}, r[2][NCLASS] = {{0}};
    uint64_t imported = 0;
    typedef struct { uint64_t lo, n; int cls, mirrored, imported; } P;
    plat_mutex_lock(&g_pool_lock);
    uint32_t n = g_pool_nimp;
    P *p = malloc((n ? n : 1) * sizeof *p);
    for (uint32_t i = 0; p && i < n; i++)
        p[i] = (P){(uint64_t)(uintptr_t)g_pool_imp[i].lo, (uint64_t)(g_pool_imp[i].hi - g_pool_imp[i].lo),
                   g_pool_imp[i].flags & NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS ? NO_ACCESS : VISIBLE, g_pool_imp[i].mstate == M_ON,
                   g_pool_imp[i].mem != VK_NULL_HANDLE};
    plat_mutex_unlock(&g_pool_lock);
    for (uint32_t i = 0; p && i < n; i++) {   // outside the lock: asking the system for a pool's pages takes a while
        uint64_t com, res;
        if (!plat_mem_usage(p[i].lo, p[i].n, &com, &res)) continue;
        int where = p[i].lo >= heap.base && p[i].lo - heap.base < heap.size ? 0 : 1;
        c[where][p[i].cls] += com, r[where][p[i].cls] += res;
        if (p[i].mirrored) c[where][MIRRORED] += com, r[where][MIRRORED] += res;
        if (p[i].imported) imported += p[i].n;
        if (scan && p[i].cls == NO_ACCESS && p[i].imported) {
            uint64_t holds = 0;
            for (uint64_t o = 0; o + 4096 <= p[i].n; o += 4096) {
                const uint64_t *q = (const uint64_t *)(uintptr_t)(p[i].lo + o);
                uint64_t any = 0;
                for (int k = 0; k < 512 && !any; k++) any |= q[k];
                holds += any ? 4096 : 0;
            }
            c[where][HOLDS] += holds, r[where][HOLDS] += holds;
        }
    }
    free(p);
    // An import is the game's own memory, not more memory: the driver counts it in a heap all the same.
    int heap_row = __atomic_load_n(&g_import_heap, __ATOMIC_RELAXED);
    if (heap_row >= 0)
        ma_set(ma_row(heap_row, "NVN pools imported (guest memory counted by the driver)", NULL), imported, imported);
    for (int w = 0; w < 2; w++)
        for (int k = 0; k < NCLASS; k++)
            if (c[w][k] || ma_bytes(ma_row(MA_HOST, NAME[k], w ? MEM_ROW_ALIAS : MEM_ROW_HEAP)))
                ma_set(ma_row(MA_HOST, NAME[k], w ? MEM_ROW_ALIAS : MEM_ROW_HEAP), c[w][k], r[w][k]);
}

void vk_pool_account_start(void) { ma_probe(account_probe); }

uint64_t vk_pool_serial(uint64_t gpu) {   // the live pool holding that GPU address (0: none)
    uint8_t *host = gfx_gpu_to_host(gpu, NULL);
    if (!host) return 0;
    plat_mutex_lock(&g_pool_lock);
    const Import *m = vk_pool_find(host);
    uint64_t s = m ? m->serial : 0;
    plat_mutex_unlock(&g_pool_lock);
    return s;
}

int vk_pool_flags(uint64_t gpu) {
    uint8_t *host = gfx_gpu_to_host(gpu, NULL);
    if (!host) return -1;
    plat_mutex_lock(&g_pool_lock);
    const Import *m = vk_pool_find(host);
    int f = m ? (int)m->flags : -1;
    plat_mutex_unlock(&g_pool_lock);
    return f;
}

// ---- mirrors: made and brought up to date at a job's start (replay thread, outside a render pass)
// baseline: the bytes from the pool's start whose write bits are reset (the whole pool, or a first slice made ahead:
// a later slice resets its own). ahead: a speculative make; a refusal then leaves the pool's first reader free to try,
// and say why, as it would have.
static int mirror_make(Import *m, uint64_t baseline, int ahead) {
    uint64_t n = (uint64_t)(m->hi - m->lo);
    const char *why = NULL;
    // From here on the pages the CPU writes are copied at each job; the host must say which (memory it did not
    // reserve with write tracking cannot).
    if (mirror_written((uint64_t)(uintptr_t)m->lo, baseline) < 0) why = "the host does not track its writes";
    else if (g_mirror_bytes + n > g_mirror_budget) why = "the mirrors' budget, half the GPU's memory, is used up";
    else if (!vk_buf_make(&m->mirror, n, VK_POOL_USAGE, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                          ahead ? "pool mirror, made ahead" : "pool mirror"))
        why = "no device memory left";
    if (why && ahead) return 0;
    if (why) {
        m->mstate = M_REFUSED;
        if (!g_refused++)
            rt_log("vk pool: pool %llu (%llu KiB) gets no mirror (%s): its reads stay in host memory (slower; logged "
                   "once, counted at the end)", (unsigned long long)m->serial, (unsigned long long)(n >> 10), why);
        return 0;
    }
    vk_name(VK_OBJECT_TYPE_BUFFER, (uint64_t)m->mirror.buf, "mirror of pool %llu", (unsigned long long)m->serial);
    m->mstate = M_ON;
    g_mirror_bytes += n, g_made_mirrors++;
    return 1;
}

uint64_t vk_pool_mirrors_early(void) { return g_early_made; }

void vk_pool_counts(int *mode, uint64_t *mirrors_made, uint64_t *bytes_copied, uint64_t *bytes_back) {
    *mode = g_last_mode == POOLS_MIRROR ? 1 : g_last_mode == POOLS_COPY ? 2 : 0;
    uint64_t up, back;
    vk_pool_copy_counts(&up, &back);
    *mirrors_made = g_made_mirrors, *bytes_copied = g_last_mode == POOLS_COPY ? up : g_copied;
    *bytes_back = back;
}

static void add_copy(VkDeviceSize off, VkDeviceSize n, uint32_t *k) {
    if (*k && g_cp[*k - 1].srcOffset + g_cp[*k - 1].size == off) {
        g_cp[*k - 1].size += n;
        return;
    }
    if (*k == g_cp_cap) {
        g_cp_cap = g_cp_cap ? g_cp_cap * 2 : 1024;
        g_cp = realloc(g_cp, g_cp_cap * sizeof *g_cp);
        if (!g_cp) rt_fatal("vk: out of host memory for the pool mirrors' copies");
    }
    g_cp[(*k)++] = (VkBufferCopy){off, off, n};
}

void vk_pool_barrier(VkCommandBuffer cb, int after) {
    VkMemoryBarrier2 mb = after ? (VkMemoryBarrier2){VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, NULL,
                                                     VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                                                     VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT}
                                : (VkMemoryBarrier2){VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, NULL,
                                                     VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_WRITE_BIT,
                                                     VK_PIPELINE_STAGE_2_COPY_BIT,
                                                     VK_ACCESS_2_TRANSFER_READ_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT};
    VkDependencyInfo di = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO, NULL, 0, 1, &mb};
    vkCmdPipelineBarrier2(cb, &di);
}

// The job retains the staging data until its fence completes. Pack the requested bytes together,
// preserving mirror offsets. A later direct use permanently switches the source to the import.
// doc: docs/dev/reference/vk-memory.md#staging-mirrors
static void copy_to_mirror(VkCommandBuffer cb, VkArena *arena, const Import *m, VkBufferCopy *ranges, uint32_t count) {
    VkBuffer source = m->buf;
    VkDeviceSize offset, bytes = 0;
    for (uint32_t i = 0; i < count; i++) bytes += ranges[i].size;
    // --vk-frame-overlap: copied now, so the game may write these pages again while the GPU still has the frame before
    // to finish. A first fill of a large pool stays the GPU's copy, and the game waits for that one.
    int stage = !source || (g_overlap && bytes <= OVERLAP_STAGE_MAX);
    if (!stage) hold(VK_HOLD_FILL, WHY_FILL, m, 0, bytes);
    if (stage) {
        uint8_t *dst = vk_arena_get(arena, bytes, 16, &source, &offset);
        for (uint32_t i = 0; i < count; i++) {
            VkBufferCopy *r = &ranges[i];
            memcpy(dst, m->lo + r->srcOffset, r->size);
            r->srcOffset = offset;
            dst += r->size, offset += r->size;
        }
    }
    vkCmdCopyBuffer(cb, source, m->mirror.buf, count, ranges);
}

// Finish a partial mirror first, then the oldest eligible pool. Never start an import at present.
static Import *ahead_pick(void) {
    Import *best = NULL;
    for (uint32_t i = 0; i < g_pool_nimp; i++) {
        Import *m = &g_pool_imp[i];
        if (m->dead_after || m->copy) continue;
        if (m->imp != IMP_STAGED && (m->imp != IMP_DONE || !m->buf)) continue;
        if (m->mstate == M_ON && m->ahead_off) return m;
        if (m->mstate != M_NONE || m->ahead_wait > g_ahead_presents) continue;
        if (!(m->flags & (NVN_MEMORY_POOL_FLAGS_CPU_CACHED | NVN_MEMORY_POOL_FLAGS_CPU_UNCACHED)) ||
            m->flags & (NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS | NVN_MEMORY_POOL_FLAGS_GPU_NO_ACCESS |
                        NVN_MEMORY_POOL_FLAGS_SHADER_CODE)) continue;
        if (!best || m->id < best->id) best = m;
    }
    return best;
}

// Whether the CPU put bytes in the pool: 256 bytes at the start of each 64 KiB granule are not all zero. The host's
// write bits cannot say: the driver's import marks every page of a pool written (a pool never written, right after its
// import: 64 of 64 pages, RTX 5080, NVIDIA 621.47, 2026-12-12). A pool of zeros has nothing to read; a pool whose data
// lies only between two samples is left to its first reader. Reads racing the game's writes are harmless: a
// half-written sample is zero or not, and the mirror's own reset and copy make the contents right.
static int pool_holds_data(const Import *m) {
    for (const uint8_t *p = m->lo; p < m->hi; p += 1u << GRAN_SHIFT)
        for (int k = 0; k < 32; k++)
            if (__atomic_load_n((const uint64_t *)(const void *)p + k, __ATOMIC_RELAXED)) return 1;
    return 0;
}

// A present job's start (replay thread, outside a render pass): up to g_ahead_budget bytes of mirrors made and filled
// in cb. A pool's first slice resets the host's write bits of that slice and then copies it, each later slice likewise,
// so every CPU write after a slice's reset is found by the first job that reads the pool (refresh_read), whatever the
// GPU's copy read. A job that reads a pool before its last slice copies the rest whole (refresh_read). A pool that holds
// nothing yet is looked at again 30 presents later (AHEAD_RETRY), at most AHEAD_SCANS looks a present.
// Nothing is done while the import helper has a pool to import (vk_pool_bg_pending): each write-bit reset waits for the
// driver's import in progress (GetWriteWatch 1.4-1.6 ms a call while the helper imports, 0.00-0.02 ms while it is idle;
// Controls screen, RTX 5080, NVIDIA 621.47, 2026-12-12), with g_pool_lock held, so the completion thread's vk_pool_gc waits
// too. Without the hold the Controls screen had 19 frames over 25 ms (off 14), with it 10; the court's first frame and
// the 250 MiB made ahead stayed (106 and 104 ms, off 146; one instrumented run each, the timed pairs in the doc).
// doc: docs/dev/reference/vk-memory.md#mirror-ahead
void vk_pool_present(VkCommandBuffer cb, VkArena *arena) {
    if (!__atomic_load_n(&g_ahead, __ATOMIC_ACQUIRE)) return;
    int held = vk_pool_bg_pending();   // before g_pool_lock: the helper's lock is taken alone
    plat_mutex_lock(&g_pool_lock);
    g_ahead_presents++;
    if (held) {
        g_ahead_held++;
        plat_mutex_unlock(&g_pool_lock);
        return;
    }
    uint64_t left = g_ahead_budget;
    int scans = AHEAD_SCANS, barrier = 0;
    while (left >= 4096 && scans) {
        Import *m = ahead_pick();
        if (!m) break;
        uint64_t size = (uint64_t)(m->hi - m->lo), off = m->ahead_off, rest = size - off;
        uint64_t n = left < rest ? left & ~4095ull : rest;
        if (m->mstate == M_NONE) {   // its first slice: worth a mirror (the CPU wrote it, room for it)?
            scans--;
            pages_room(size);
            if (g_unused_bytes + size > g_unused_limit || !pool_holds_data(m) || !mirror_make(m, n, 1)) {
                m->ahead_wait = g_ahead_presents + AHEAD_RETRY;
                continue;
            }
            m->ahead = 1, g_unused_bytes += size, g_ahead_made++;
        } else {
            pages_room(n);
            (void)mirror_written((uint64_t)(uintptr_t)m->lo + off, n);
        }
        if (!barrier) vk_pool_barrier(cb, 0), barrier = 1;
        VkBufferCopy r = {off, off, n};
        copy_to_mirror(cb, arena, m, &r, 1);
        m->ahead_off = off + n < size ? off + n : 0;
        left -= n, g_copied += n, g_ahead_copied += n, g_regions++;
    }
    plat_mutex_unlock(&g_pool_lock);
    if (barrier) vk_pool_barrier(cb, 1);
}

void vk_pool_ahead_counts(VkPoolAhead *out) {
    plat_mutex_lock(&g_pool_lock);
    *out = (VkPoolAhead){g_ahead_presents, g_ahead_made, g_ahead_used, g_ahead_copied,
                         g_ahead_tail,     g_unused_bytes, g_ahead_held};
    plat_mutex_unlock(&g_pool_lock);
}

void vk_pool_test_ahead_budget(uint64_t bytes) {
    plat_mutex_lock(&g_pool_lock);
    g_ahead_budget = bytes ? bytes : AHEAD_BYTES;
    plat_mutex_unlock(&g_pool_lock);
}

// The written pages of [lo + a, lo + b) copied into m's mirror (g_pool_lock held); 0 when the host could not tell.
static void refresh_range(Import *m, uint64_t a, uint64_t b, uint32_t *k) {
    if (m->ahead_off && b > m->ahead_off) b = m->ahead_off;   // the rest of an unfinished mirror is copied whole
    if (a >= b) return;
    uint64_t lo = (uint64_t)(uintptr_t)m->lo;
    int64_t got = mirror_written(lo + a, b - a);
    g_scans++, g_scan_bytes += b - a;
    if (got < 0) add_copy(a, b - a, k);   // the host could not tell this time: all of it
    for (int64_t p = 0; p < got; p++) add_copy(g_pages[p] - lo, 4096, k);
}

// --vk-mirror-sync use: an active mirror brought up to date in cb where the job read it: the granules marked by
// mark_read, in runs. Measured idle (i9-11900K, Windows 11, 2026-12-11, a micro-benchmark): a GetWriteWatch call
// costs ~0.5 us plus ~0.8 us a MiB it scans (~1 us more when it finds written pages), so runs 512 KiB apart or closer
// (RG_JOIN) are asked as one; in the game each call costs 8-20 us (other threads' address-space calls). A granule nobody read keeps its written pages (the host's bits are per page) for
// the job that reads it.
static void refresh_read(VkCommandBuffer cb, VkArena *arena, Import *m, int *copied) {
    uint64_t n = (uint64_t)(m->hi - m->lo), ngran = (n + (1u << GRAN_SHIFT) - 1) >> GRAN_SHIFT;
    pages_room(n);
    uint32_t k = 0;
    if (m->fill) {   // --vk-mirror-early: whole (mirror_make reset the host's bits: pages written since are copied
                     // again for the next job that reads them)
        m->fill = 0;
        if (m->rg) memset(m->rg, 0, (size_t)(ngran + 63) / 64 * 8);
        add_copy(0, n, &k);
    }
    // The game waits for the whole job before it writes this memory again: what one part of the job asked for, the
    // next parts need not (vk-memory.md#mirror-refresh).
    if (m->rg && (!g_job_seq || m->asked_job != g_job_seq)) {   // 0: not a job of the queue
        memset(m->asked, 0, (size_t)(ngran + 63) / 64 * 8);
        m->asked_job = g_job_seq;
    }
    uint64_t run0 = ~0ull, run1 = 0;   // the run being joined: granules [run0, run1)
    for (uint64_t w = 0; m->rg && w < (ngran + 63) / 64; w++) {
        uint64_t bits = m->rg[w];
        if (!bits) continue;
        m->rg[w] = 0;
        g_asked_skips += (unsigned)__builtin_popcountll(bits & m->asked[w]);
        bits &= ~m->asked[w];
        m->asked[w] |= bits;
        while (bits) {
            uint64_t bit = bits & -bits;
            uint64_t g = w * 64 + (uint64_t)__builtin_ctzll(bits);
            bits &= bits - 1;
            // doc: docs/dev/reference/vk-memory.md#mirror-refresh
            // End the previous refresh before the new granule so a joined scan cannot copy it twice.
            if (m->filled && !(m->filled[w] & bit)) {
                if (run0 != ~0ull) refresh_range(m, run0 << GRAN_SHIFT, run1 << GRAN_SHIFT, &k);
                run0 = ~0ull;
                uint64_t offset = g << GRAN_SHIFT, size = 1ull << GRAN_SHIFT;
                add_copy(offset, n - offset < size ? n - offset : size, &k);
                m->filled[w] |= bit;
                continue;
            }
            if (run0 != ~0ull && g <= run1 + RG_JOIN) {
                run1 = g + 1;
                continue;
            }
            if (run0 != ~0ull) refresh_range(m, run0 << GRAN_SHIFT, run1 << GRAN_SHIFT < n ? run1 << GRAN_SHIFT : n, &k);
            run0 = g, run1 = g + 1;
        }
    }
    if (run0 != ~0ull) refresh_range(m, run0 << GRAN_SHIFT, run1 << GRAN_SHIFT < n ? run1 << GRAN_SHIFT : n, &k);
    if (m->ahead_off) {   // --vk-mirror-ahead, not finished when this job reads it: the rest now, whole, as early does
        (void)mirror_written((uint64_t)(uintptr_t)m->lo + m->ahead_off, n - m->ahead_off);
        add_copy(m->ahead_off, n - m->ahead_off, &k);
        g_ahead_tail += n - m->ahead_off, m->ahead_off = 0;
    }
    if (!k) return;
    if (!*copied) vk_pool_barrier(cb, 0), *copied = 1;
    copy_to_mirror(cb, arena, m, g_cp, k);
    for (uint32_t c = 0; c < k; c++) g_copied += g_cp[c].size;
    g_regions += k;
}

// One mirror brought up to date in cb: a new one filled whole, an active one with the pages the CPU wrote since its
// last refresh (the write-watch bits of a pool nobody read meanwhile accumulated). 0 when the mirror cannot be made.
// g_pool_lock held; *copied: the barrier before the copies is recorded.
static int refresh(VkCommandBuffer cb, Import *m, int *copied) {
    uint64_t lo = (uint64_t)(uintptr_t)m->lo, n = (uint64_t)(m->hi - m->lo);
    pages_room(n);
    uint32_t k = 0;
    if (m->mstate == M_WANTED) {
        if (!mirror_make(m, n, 0)) return 0;
        add_copy(0, n, &k);
    } else {
        refresh_range(m, 0, n, &k);
    }
    (void)lo;
    if (!k) return 1;
    if (!*copied) vk_pool_barrier(cb, 0), *copied = 1;
    if (g_sync == SYNC_USE) hold(VK_HOLD_FILL, WHY_FILL, m, 0, n);
    else g_holds |= VK_HOLD_FILL;
    vkCmdCopyBuffer(cb, m->buf, m->mirror.buf, k, g_cp);
    for (uint32_t c = 0; c < k; c++) g_copied += g_cp[c].size;
    g_regions += k;
    return 1;
}

// The pages the CPU wrote since the last job, copied into the mirrors; new mirrors filled whole. The barrier before
// orders the earlier jobs' reads of the mirrors and their writes to the imports; the one after, this job's reads.
// doc: docs/dev/reference/vk-memory.md#mirrors
void vk_pool_sync(VkCommandBuffer cb, VkArena *arena) {
    if (g_pool_mode == POOLS_COPY) {
        vk_pool_copy_up(cb, arena);
        return;
    }
    if (g_pool_mode != POOLS_MIRROR || g_job_use) return;   // use: after the recording (vk_pool_sync_used)
    uint64_t t0 = plat_now_ns();
    int copied = 0;
    plat_mutex_lock(&g_pool_lock);
    for (uint32_t i = 0; i < g_pool_nimp; i++) {
        Import *m = &g_pool_imp[i];
        if (m->dead_after || (m->mstate != M_ON && m->mstate != M_WANTED)) continue;
        // Leave the dirty bits intact while idle. The first returning read uses the coherent import. The
        // following submission catches up every write since the previous refresh before it uses the mirror.
        m->mirror_ready = 0;
        if (!m->mirror_jobs) continue;
        m->mirror_jobs--;
        m->mirror_ready = refresh(cb, m, &copied);
    }
    plat_mutex_unlock(&g_pool_lock);
    if (copied) vk_pool_barrier(cb, 1);
    g_sync_jobs++, g_scan_ns += plat_now_ns() - t0;
}

uint64_t vk_pool_read_reuses(void) { return g_read_cache.hits; }

// doc: docs/dev/reference/vk-backend.md#early-submission
int vk_pool_can_submit(void) {
    return g_pool_mode == POOLS_IMPORT || (g_job_use && !g_lazy_fill);
}

int vk_pool_job_begin(VkArena *banks, uint64_t job) {
    g_banks = banks;
    g_job_seq = job;
    g_job++;
    g_job_use = __atomic_load_n(&g_pool_mode, __ATOMIC_ACQUIRE) == POOLS_MIRROR && g_sync == SYNC_USE;
    if (g_job_use && g_overlap) vk_pool_small_begin(job);
    if (g_job_use) vk_reads_changed(&g_read_cache);
    else g_holds |= VK_HOLD_MODE;
    return g_job_use;
}

// doc: docs/dev/reference/vk-memory.md#mirror-refresh
// After the job is recorded: the mirrors its commands read (span_of marked them) brought up to date in pre, the
// command buffer submitted just before the job's, so the copies run before any of its commands; the mirrors asked for
// during the recording are made and filled whole there, for the next jobs (this one read those pools in place; with
// --vk-mirror-early they were made during the recording, this job reads them, and they are filled whole here). The
// written pages are asked for here, after the recording: later than the job's start, so the job still sees every
// write made before it was queued. The barriers are those of the job-start refresh (vk_pool_sync).
void vk_pool_sync_used(VkCommandBuffer pre, VkArena *arena) {
    if (!g_job_use) return;
    g_job_use = 0;
    uint64_t t0 = plat_now_ns();
    int copied = 0;
    plat_mutex_lock(&g_pool_lock);
    for (uint32_t i = 0; i < g_pool_nimp; i++) {
        Import *m = &g_pool_imp[i];
        // A pool the job reads is refreshed even if the game finalized it during the recording: its buffers stay
        // until the GPU completed this job (the finalize's fence is at least this job's).
        if (m->mstate == M_ON && m->read_job == g_job) refresh_read(pre, arena, m, &copied);
        else if (m->mstate == M_WANTED && !m->dead_after) refresh(pre, m, &copied);
    }
    if (g_overlap) vk_pool_small_up(pre, arena);
    plat_mutex_unlock(&g_pool_lock);
    if (copied) vk_pool_barrier(pre, 1);
    g_sync_jobs++, g_scan_ns += plat_now_ns() - t0;
}

VkBuffer vk_pool_zero(VkDeviceSize *size) {
    if (!g_zero.buf) {
        if (!vk_buf_make(&g_zero, 65536, VK_POOL_USAGE, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                         "zero buffer"))
            rt_fatal("vk: no memory for the zero buffer");
        memset(g_zero.a.map, 0, 65536);
    }
    if (size) *size = 65536;
    return g_zero.buf;
}

void vk_pool_destroy(void) {
    uint32_t mirrored = 0, copies = 0;
    uint64_t imported = 0;
    vk_pool_lazy_release();   // a self-test's hold lifted: the helper ends the import it holds
    vk_pool_bg_stop();   // joined: no import runs from here on, and none waits
    vk_pool_lazy_end();
    g_next_id = 0;
    for (uint32_t i = 0; i < g_pool_nimp; i++) {
        if (g_pool_imp[i].mem) imported += (uint64_t)(g_pool_imp[i].hi - g_pool_imp[i].lo);
        if (g_pool_imp[i].mstate == M_ON) vk_buf_free(&g_pool_imp[i].mirror), mirrored++;
        free(g_pool_imp[i].gw), free(g_pool_imp[i].wrote), free(g_pool_imp[i].dirty), free(g_pool_imp[i].wb), free(g_pool_imp[i].rg);
        if (g_pool_imp[i].copy) vk_buf_free(&g_pool_imp[i].mirror), copies++;
        else vkDestroyBuffer(g_vk.dev, g_pool_imp[i].buf, NULL), vkFreeMemory(g_vk.dev, g_pool_imp[i].mem, NULL);
    }
    vk_pool_copy_end(copies);
    vk_pool_small_destroy();
    if (g_asked_skips)
        rt_log("vk pool: %llu granules were already up to date for an earlier part of the same job",
               (unsigned long long)g_asked_skips);
    g_asked_skips = 0, g_job_seq = 0;
    if (g_pool_mode == POOLS_MIRROR)
        rt_log("vk pool: mirrors at the end: %u pools, %.1f MiB (%llu pools refused); %llu jobs brought them up to date "
               "in %.1f ms (%.3f ms a job; %llu scans of written pages), copying %.1f MiB in %llu ranges; %llu "
               "granules of 64 KiB the GPU wrote are read in place; refreshed %s (vk-mirror-sync), %.1f mirrors read "
               "a job, %.1f MiB asked a job; %llu made as their first job was recorded (vk-mirror-early)", mirrored,
               g_mirror_bytes / 1048576.0,
               (unsigned long long)g_refused, (unsigned long long)g_sync_jobs, g_scan_ns / 1e6,
               g_sync_jobs ? g_scan_ns / 1e6 / (double)g_sync_jobs : 0.0, (unsigned long long)g_scans,
               g_copied / 1048576.0, (unsigned long long)g_regions, (unsigned long long)g_gpu_granules,
               g_sync == SYNC_USE ? "for the pools each job reads" : "at each job's start",
               g_sync == SYNC_USE && g_sync_jobs ? (double)g_reads / (double)g_sync_jobs : 0.0,
               g_sync_jobs ? g_scan_bytes / 1048576.0 / (double)g_sync_jobs : 0.0, (unsigned long long)g_early_made);
    if (g_snaps)
        rt_log("vk pool: %llu small reads copied when recorded (vk-frame-overlap), %.1f MiB; %llu more took a copy "
               "already made", (unsigned long long)g_snaps, g_snap_bytes / 1048576.0, (unsigned long long)g_snap_again);
    if (g_ahead)
        rt_log("vk pool: mirrors made ahead (vk-mirror-ahead): %llu at %llu presents (%llu held: the import helper "
               "had work), %.1f MiB copied then; %llu read through the mirror, %.1f MiB of the rest copied whole at a "
               "first read, %.1f MiB never read at the end",
               (unsigned long long)g_ahead_made, (unsigned long long)g_ahead_presents, (unsigned long long)g_ahead_held,
               g_ahead_copied / 1048576.0, (unsigned long long)g_ahead_used, g_ahead_tail / 1048576.0,
               g_unused_bytes / 1048576.0);
    __atomic_store_n(&g_ahead, 0, __ATOMIC_RELEASE);
    g_ahead_budget = AHEAD_BYTES, g_unused_bytes = 0;
    if (g_read_cache.requests)
        rt_log("vk pool: %llu of %llu read lookups reused a mirror range in the same job",
               (unsigned long long)g_read_cache.hits, (unsigned long long)g_read_cache.requests);
    memset(&g_read_cache, 0, sizeof g_read_cache);
    g_job = 0, g_job_use = 0, g_reads = 0, g_scan_bytes = 0;
    free(g_pool_imp);
    free(g_pages), free(g_cp);
    g_pages = NULL, g_cp = NULL, g_pages_cap = g_cp_cap = 0;
    g_mirror_bytes = 0, g_pool_mode = POOLS_UNDECIDED;
    g_pool_imp = NULL, g_pool_nimp = g_cap = 0;
    vk_buf_free(&g_zero);
    rt_log("vk pool: %llu bytes were imported at the end, %llu pools could not be", (unsigned long long)imported,
           (unsigned long long)g_failed);
    g_failed = 0;   // the next start's own (self-tests restart the back end)
}
