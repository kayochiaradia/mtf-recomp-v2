// Textures prepared ahead of their first draw (--vk-tex-prefetch 1). doc: docs/dev/reference/vk-formats.md#prepared-ahead
//
// Why. Entering a court, one frame took 460-630 ms: its first draws made ~500 MiB of images and decoded their ASTC
// blocks on the replay thread (vk_tex_prepare), while the game had built the court on its loader threads seconds
// before (notes, plano-25 group B). The bytes are in memory when the game registers the textures in its texture pool.
//
// How. A registration of a compressed texture (ASTC, which this GPU may not sample, or a format it samples: BC) whose
// storage is new is queued here. Helper threads ("vk-tex-prefetch", below normal priority, host threads: no game
// core) prepare its contents in host memory (vk_tex_contents: the bytes vk_tex_prepare would upload): ASTC decoded,
// the others unswizzled, which costs the replay thread about five times a plain copy (gfx-vk-prefetch-same logs both).
// At the start of each submission the replay thread makes the images of prepared textures and records their uploads
// (vk_tex_adopt), within a budget per present: 2 ms (8 ms while more than 64 wait and presents come within 17.5 ms,
// 1 ms after a late one) and 24 MiB staged, the first texture of a present always, nothing while the GPU's memory use
// is above 70 % of its budget. A first use that comes before takes the prepared contents (vk_tex_prefetch_take) or
// reads memory as without the option.
//
// What stays the same. Memory is read for a texture only once the GPU completed every job queued before its
// registration (a copy into it queued before is done), and a GPU write recorded into it later (vk_pool_wrote) sends it
// back to the queue, or marks its image to be read again (vk_tex_mark_undrawn). In a pool the CPU can write, the
// contents carry the chunk hashes of the memory they came from: the first use compares (vk_tex_stale), as every use
// of such a texture does. Uncompressed formats are not queued: a render target or an image the game also writes may
// be one, and making its image ahead would change which description makes it. Virtual pools are not queued (their
// pages move under the texture). Empty depth images are independent of pool contents. A small reserve
// of these can be bound before the first render pass without assigning them a guest address.
//
// Lock: g_lock (entries, queues, counts, the pool table). Taken alone, or with the front end's pool lock
// (gfx_gpu_to_host) or the memory account's inside it, both leaves; vk_tex.c, vk_tex_gc.c, vk_pool.c and vk_mem.c are
// called with it let go. A finalize waits for a reader of its memory (g_done); a helper waits on g_work.
#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "base/mem_account.h"
#include "nvn/nvn.h"
#include "vk_tex_prefetch.h"

enum {
    MAX_HELPERS = 7, SCAN = 64, LONG_QUEUE = 64, DROP_AFTER = 1800, VRAM_PERMILLE = 700,
    PER_PRESENT = 24 << 20,                       // staged bytes a present
};
static const uint64_t BASE_NS = 2000000, LONG_NS = 8000000, LATE_NS = 17500000, GPU_POLL_NS = 2000000;

// WAIT: for a helper; BUSY: a helper prepares it; READY: for the replay thread; HELD: the replay thread reads it (an
// image made ahead, or taken by a first use); MADE: its image was made ahead; DONE: used, failed or given up.
enum { E_WAIT, E_BUSY, E_READY, E_HELD, E_MADE, E_DONE };

typedef struct Entry {
    NvnTexView v;
    uint64_t end;                 // v.gpu + v.L.size
    int state, astc, cpu_visible, cancel, readers;
    uint64_t not_before;          // a job the GPU must have completed before the memory is read
    uint64_t gen;                 // GPU writes into it since its registration
    uint64_t cost;                // staged bytes of its upload (vk_tex_contents_size)
    uint8_t *bytes;               // READY: its contents (cost bytes, counted as held)
    uint64_t *hash;               // a CPU-visible pool: the chunk hashes of the memory they came from
    uint32_t nchunks;
    uint64_t ready_at;            // the present count when it became ready
    struct Entry *prev, *next;    // the queue it is in
} Entry;
typedef struct { Entry *head, *tail; uint32_t n; } Queue;
typedef struct { uint64_t gpu, size; uint32_t flags; } Pool;

static PlatMutex g_lock;
static PlatCond g_work;           // a helper may find something; a hold lifted; the end
static PlatCond g_done;           // a reader let go of an entry; a helper stopped at the hold
static int g_on, g_stop;
static Entry **g_idx;             // every entry, by v.gpu
static uint32_t g_n, g_idx_cap;
static uint64_t g_max_size;       // the largest storage queued (range lookups)
static Queue g_wait, g_ready;
static Pool *g_pools;             // live pools by gpu
static uint32_t g_npools, g_pools_cap;
static PlatThread *g_threads[MAX_HELPERS];
static unsigned g_nthreads, g_busy;
static uint64_t g_rec_seq;        // the job being recorded (replay thread)
static uint64_t g_presents, g_last_present_ns, g_allow_ns, g_allow_bytes, g_spent_ns, g_spent_bytes;
static int g_vram_pause;          // replay thread: the last present found the GPU's memory above the share
static uint64_t g_cap;
static VkTexPrefetchCounts g_c;
static VkTexPrefetchTest g_test;
static uint64_t g_hold;
static int g_held, g_waiters, g_at_cap;

// doc: docs/dev/reference/vk-formats.md#depth-images
// Court entry uses over a hundred small depth targets together. Only a shape crosses threads.
// Ownership of the uninitialised image passes from the helper to the reserve, then to the replay
// thread. Never hold g_lock across a Vulkan call or an allocation in vk_mem.c.
enum { DEPTH_COUNT = 192, DEPTH_BYTES = 16 << 20, DEPTH_AGE = 120 };
typedef struct {
    int format;
    uint32_t width, height;
    uint64_t at;
    VkImageUsageFlags usage;
    VkImage image;
    VkAlloc memory;
} Depth;
static struct {
    Depth waiting[DEPTH_COUNT], ready[DEPTH_COUNT];
    unsigned nwait, nready, busy;
} g_depth;
static int vram_full(uint32_t permille);

static MaRow held_row(void) {
    static MaRow r;
    if (!r) r = ma_row(MA_HOST, "Vulkan back end: textures prepared ahead, not uploaded yet", MA_OTHER);
    return r;
}

// ---- queues and the index (g_lock held)
static void q_push(Queue *q, Entry *e) {
    e->next = NULL, e->prev = q->tail;
    if (q->tail) q->tail->next = e;
    else q->head = e;
    q->tail = e, q->n++;
}

static void q_remove(Queue *q, Entry *e) {
    if (e->prev) e->prev->next = e->next;
    else q->head = e->next;
    if (e->next) e->next->prev = e->prev;
    else q->tail = e->prev;
    e->prev = e->next = NULL, q->n--;
}

static uint32_t idx_lower(uint64_t gpu) {   // the first entry at or after gpu
    uint32_t lo = 0, hi = g_n;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        if (g_idx[mid]->v.gpu < gpu) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

static int same_key(const Entry *e, uint64_t gpu, const NvnTexDesc *d, const NvnLayout *L) {
    const NvnTexDesc *a = &e->v.d;
    return e->v.gpu == gpu && a->format == d->format && a->target == d->target && a->width == d->width &&
           a->height == d->height && a->depth == d->depth && a->levels == d->levels && a->samples == d->samples &&
           e->v.L.tile_h == L->tile_h && e->v.L.tile_d == L->tile_d;
}

static Entry *find(uint64_t gpu, const NvnTexDesc *d, const NvnLayout *L) {   // not one leaving with its pool
    for (uint32_t i = idx_lower(gpu); i < g_n && g_idx[i]->v.gpu == gpu; i++)
        if (g_idx[i]->cancel != 2 && same_key(g_idx[i], gpu, d, L)) return g_idx[i];
    return NULL;
}

static int idx_add(Entry *e) {
    if (g_n == g_idx_cap) {
        uint32_t cap = g_idx_cap ? g_idx_cap * 2 : 1024;
        Entry **p = realloc(g_idx, cap * sizeof *p);
        if (!p) return 0;
        g_idx = p, g_idx_cap = cap;
    }
    uint32_t i = idx_lower(e->v.gpu);
    memmove(&g_idx[i + 1], &g_idx[i], (g_n - i) * sizeof *g_idx);
    g_idx[i] = e, g_n++;
    if (e->v.L.size > g_max_size) g_max_size = e->v.L.size;
    return 1;
}

// The entries whose storage overlaps [gpu, gpu + size): fn on each (it must not change the index).
static void each_overlap(uint64_t gpu, uint64_t size, void (*fn)(Entry *e, void *ctx), void *ctx) {
    uint64_t end = gpu + size;
    for (uint32_t i = idx_lower(end); i-- > 0;) {
        Entry *e = g_idx[i];
        if (e->v.gpu + g_max_size <= gpu) break;
        if (e->end > gpu) fn(e, ctx);
    }
}

static void free_bytes(Entry *e) {   // its contents given back (held no more)
    if (e->bytes) {
        g_c.held -= e->cost;
        ma_add(held_row(), -(int64_t)e->cost);
    }
    free(e->bytes), free(e->hash);
    e->bytes = NULL, e->hash = NULL, e->nchunks = 0;
}

// ---- the pools (guest threads)
static const Pool *pool_at(uint64_t gpu) {   // g_lock held
    uint32_t lo = 0, hi = g_npools;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        if (g_pools[mid].gpu <= gpu) lo = mid + 1;
        else hi = mid;
    }
    return lo && gpu - g_pools[lo - 1].gpu < g_pools[lo - 1].size ? &g_pools[lo - 1] : NULL;
}

static void pool_made(const GfxPool *p) {   // g_lock held
    if (g_npools == g_pools_cap) {
        uint32_t cap = g_pools_cap ? g_pools_cap * 2 : 256;
        Pool *q = realloc(g_pools, cap * sizeof *q);
        if (!q) rt_fatal("vk tex prefetch: out of host memory");
        g_pools = q, g_pools_cap = cap;
    }
    uint32_t i = 0;
    while (i < g_npools && g_pools[i].gpu < p->gpu) i++;
    memmove(&g_pools[i + 1], &g_pools[i], (g_npools - i) * sizeof *g_pools);
    g_pools[i] = (Pool){p->gpu, p->size, p->flags}, g_npools++;
}

static void mark_gone(Entry *e, void *ctx) {
    (void)ctx;
    e->cancel = 2;   // 2: leaves with its pool
}

// A pool finalized: its entries leave; one being read (a helper preparing it, the replay thread making its image) is
// waited for first, so the game frees no memory that is being read. be->pool is called with no front-end lock held.
static void pool_gone(const GfxPool *p) {   // g_lock held
    for (uint32_t i = 0; i < g_npools; i++)
        if (g_pools[i].gpu == p->gpu && g_pools[i].size == p->size) {
            memmove(&g_pools[i], &g_pools[i + 1], (g_npools - i - 1) * sizeof *g_pools), g_npools--;
            break;
        }
    each_overlap(p->gpu, p->size, mark_gone, NULL);   // from here no thread takes them (pick, next_ready, find)
    uint64_t t0 = plat_now_ns();
    int waited = 0;
    for (;;) {
        int reading = 0;
        for (uint32_t i = 0; i < g_n && !reading; i++) reading = g_idx[i]->cancel == 2 && g_idx[i]->readers;
        if (!reading) break;
        waited = 1, g_waiters++;
        plat_cond_broadcast(&g_work);   // a helper held by a self-test goes on
        plat_cond_wait(&g_done, &g_lock);
        g_waiters--;
    }
    if (waited) g_c.pool_waits++, g_c.pool_wait_ns += plat_now_ns() - t0;
    uint32_t k = 0;
    for (uint32_t i = 0; i < g_n; i++) {
        Entry *e = g_idx[i];
        if (e->cancel != 2) {
            g_idx[k++] = e;
            continue;
        }
        if (e->state == E_WAIT) q_remove(&g_wait, e);
        if (e->state == E_READY) q_remove(&g_ready, e);
        if (e->state == E_WAIT || e->state == E_READY || e->state == E_BUSY) g_c.dropped_pool++;
        free_bytes(e);
        free(e);
    }
    g_n = k;
    plat_cond_broadcast(&g_work);   // held bytes may have gone below the cap
}

void vk_tex_prefetch_pool(const GfxPool *p, int alive) {
    if (!__atomic_load_n(&g_on, __ATOMIC_ACQUIRE) || !p->gpu) return;   // a physical pool: no GPU address of its own
    plat_mutex_lock(&g_lock);
    if (alive) pool_made(p);
    else pool_gone(p);
    plat_mutex_unlock(&g_lock);
}

// ---- helpers
static unsigned helper_count(void) {
    long long lanes = cfg_int("vk-astc-threads");   // lanes count the replay thread
    unsigned n = lanes > 0 ? (unsigned)lanes : plat_cpu_count() / 2;
    n = n > 1 ? n - 1 : 1;
    return n > MAX_HELPERS ? MAX_HELPERS : n;
}

static uint64_t held_cap(void) { return g_test.cap ? g_test.cap : g_cap; }

// The next texture for a helper (g_lock held): the oldest one whose jobs before it the GPU completed, if its contents
// fit under the cap (or nothing is held: one larger than the cap goes alone). *gpu_wait: one waits for the GPU.
static Entry *pick(int *gpu_wait) {
    uint64_t completed = vk_sync_completed();
    uint32_t seen = 0;
    *gpu_wait = 0;
    for (Entry *e = g_wait.head; e && seen < SCAN; e = e->next, seen++) {
        if (e->cancel) continue;   // leaving with its pool
        if (e->not_before > completed) {
            *gpu_wait = 1;
            continue;
        }
        if (g_c.held && g_c.held + e->cost > held_cap()) {
            g_c.cap_waits += !g_at_cap, g_at_cap = 1;
            return NULL;
        }
        g_at_cap = 0;
        q_remove(&g_wait, e);
        return e;
    }
    return NULL;
}

typedef struct { Entry *e; uint64_t gen; } Stop;
static int stop_asked(void *arg) {
    const Stop *s = arg;
    return __atomic_load_n(&s->e->cancel, __ATOMIC_RELAXED) || __atomic_load_n(&s->e->gen, __ATOMIC_RELAXED) != s->gen ||
           __atomic_load_n(&g_stop, __ATOMIC_RELAXED);
}

static void hold_here(const Entry *e) {   // self-tests (g_lock held): stop here until a thread waits for e or the hold ends
    if (!g_hold || g_hold != e->v.gpu) return;
    g_held = 1;
    plat_cond_broadcast(&g_done);
    while (g_hold == e->v.gpu && !g_waiters && !g_stop) plat_cond_wait(&g_work, &g_lock);
    g_held = 0;
}

// One texture prepared (g_lock held on entry and on return; let go while memory is read). The hashes before and after
// must agree (the game did not write it meanwhile), and no GPU write may have come (gen): else it waits again.
static void prepare_one(Entry *e) {
    e->state = E_BUSY, e->readers++, g_busy++;
    Stop s = {e, e->gen};
    uint64_t avail = 0;
    const uint8_t *mem = gfx_gpu_to_host(e->v.gpu, &avail);
    uint8_t *out = mem ? malloc(e->cost ? e->cost : 1) : NULL;
    if (out) g_c.held += e->cost, ma_add(held_row(), (int64_t)e->cost);
    plat_mutex_unlock(&g_lock);
    uint64_t t0 = plat_now_ns(), n = avail < e->v.L.size ? avail : e->v.L.size;
    uint32_t chunks = (uint32_t)((n + VK_TEX_HASH_CHUNK - 1) / VK_TEX_HASH_CHUNK);
    uint64_t *hash = out && e->cpu_visible ? malloc((chunks ? chunks : 1) * 8ull) : NULL;
    int ok = out && (!e->cpu_visible || hash), changed = 0;
    if (ok && hash) vk_tex_hash_chunks(mem, n, hash);
    if (ok) ok = vk_tex_contents(&e->v, mem, avail, out, stop_asked, &s);
    plat_mutex_lock(&g_lock);
    hold_here(e);
    plat_mutex_unlock(&g_lock);
    if (ok && hash && !__atomic_load_n(&e->cancel, __ATOMIC_RELAXED)) {   // the game wrote it meanwhile
        uint64_t *again = malloc((chunks ? chunks : 1) * 8ull);
        if (again) vk_tex_hash_chunks(mem, n, again);
        changed = !again || memcmp(again, hash, chunks * 8ull);
        free(again);
    }
    uint64_t dt = plat_now_ns() - t0;
    plat_mutex_lock(&g_lock);
    g_c.helper_ns += dt;
    if (ok && !changed && e->state == E_BUSY && !e->cancel && e->gen == s.gen) {
        e->bytes = out, e->hash = hash, e->nchunks = hash ? chunks : 0, e->ready_at = g_presents;
        e->state = E_READY, q_push(&g_ready, e);
        g_c.prepared++, g_c.prepared_bytes += e->cost;
        if (g_c.held > g_c.held_max) g_c.held_max = g_c.held;
    } else {
        if (out) g_c.held -= e->cost, ma_add(held_row(), -(int64_t)e->cost);
        free(out), free(hash);
        if (changed) g_c.changed++;
        if (e->state == E_BUSY && !e->cancel)   // a GPU write or the game's own: from memory again; no memory: given up
            e->state = mem && (changed || e->gen != s.gen) ? E_WAIT : E_DONE;
        if (e->state == E_WAIT) q_push(&g_wait, e);
    }
    e->readers--, g_busy--;
    plat_cond_broadcast(&g_done);
}

static void release_depth(Depth *d) {
    if (d->image) vkDestroyImage(g_vk.dev, d->image, NULL);
    vk_mem_free(&d->memory);
}

// doc: docs/dev/reference/vk-formats.md#depth-images
static int bind_depth(Depth *d, uint64_t room) {
    const VkFmt *fmt = vk_format(d->format);
    int storage;
    d->usage = vk_format_usage(fmt->vk, fmt, &storage);
    if (!(d->usage & VK_IMAGE_USAGE_SAMPLED_BIT) || !(d->usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT))
        return 0;
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.imageType = VK_IMAGE_TYPE_2D, ci.format = fmt->vk, ci.extent = (VkExtent3D){d->width, d->height, 1};
    ci.mipLevels = ci.arrayLayers = 1, ci.samples = VK_SAMPLE_COUNT_1_BIT, ci.usage = d->usage;
    VkImage image;
    if (vkCreateImage(g_vk.dev, &ci, NULL, &image) != VK_SUCCESS) return 0;
    d->image = image;
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(g_vk.dev, image, &req);
    return req.size <= room && vk_mem_try_image(&req, d->usage, &d->memory) &&
           vkBindImageMemory(g_vk.dev, image, d->memory.mem, d->memory.off) == VK_SUCCESS;
}

// One helper at a time. The others keep preparing compressed content. g_lock held on entry and return.
static void prepare_depth(void) {
    Depth d = g_depth.waiting[--g_depth.nwait];
    uint64_t cap = held_cap() / 16;
    if (cap > DEPTH_BYTES) cap = DEPTH_BYTES;
    uint64_t room = g_c.depth_held < cap ? cap - g_c.depth_held : 0;
    uint32_t permille = g_test.vram_permille;
    g_depth.busy = 1;
    plat_mutex_unlock(&g_lock);
    int full = room && vram_full(permille);
    int ok = room && !full && bind_depth(&d, room);
    if (!ok) release_depth(&d);
    plat_mutex_lock(&g_lock);
    if (ok) {
        g_depth.ready[g_depth.nready++] = d;
        g_c.depth_made++, g_c.depth_held += d.memory.size;
        if (g_c.depth_held > g_c.depth_peak) g_c.depth_peak = g_c.depth_held;
    } else g_c.depth_failed++, g_c.depth_no_room += !room, g_c.depth_no_vram += full;
    g_depth.busy = 0;
    plat_cond_broadcast(&g_done);
}

static void helper_main(void *arg) {
    (void)arg;
    plat_thread_background();
    vk_sync_thread_mark("vk-tex-prefetch");   // a fatal error here: the end of the run must not join this thread
    plat_mutex_lock(&g_lock);
    while (!g_stop) {
        if (g_depth.nwait && !g_depth.busy && !g_test.hold_depth) {
            prepare_depth();
            continue;
        }
        int gpu_wait;
        Entry *e = pick(&gpu_wait);
        if (e) prepare_one(e);
        else if (gpu_wait) plat_cond_wait_ns(&g_work, &g_lock, GPU_POLL_NS);   // the replay thread's jobs wake it too
        else plat_cond_wait(&g_work, &g_lock);
    }
    plat_mutex_unlock(&g_lock);
}

static void start_helpers(void) {   // g_lock held; the first texture queued
    unsigned want = helper_count();
    for (unsigned i = g_nthreads; i < want; i++) {
        PlatThread *t = plat_thread_start(helper_main, NULL, 0, "vk-tex-prefetch");
        if (!t) {
            rt_log("vk tex prefetch: %u of %u helper threads started", g_nthreads, want);
            break;
        }
        g_threads[g_nthreads++] = t;
    }
    g_c.helpers = g_nthreads;
}

// doc: docs/dev/reference/vk-formats.md#depth-images
void vk_tex_prefetch_depth(const NvnTexView *v, int stored) {
    const NvnTexDesc *d = &v->d;
    if (!__atomic_load_n(&g_on, __ATOMIC_ACQUIRE) ||
        (d->format != NVN_FORMAT_DEPTH32F && d->format != NVN_FORMAT_DEPTH16) ||
        d->target != NVN_TEXTURE_TARGET_2D || d->samples > 1 || d->levels != 1 || v->L.layers != 1 ||
        !v->L.size || !d->width || !d->height || d->width > 256 || d->height > 256) return;
    plat_mutex_lock(&g_lock);
    if (!g_stop && g_depth.nwait + g_depth.nready + g_depth.busy < DEPTH_COUNT) {
        if (!g_nthreads) start_helpers();
        if (g_nthreads) {
            g_depth.waiting[g_depth.nwait++] = (Depth){d->format, d->width, d->height, g_presents};
            g_c.depth_queued++, g_c.depth_stored += stored != 0;
            plat_cond_signal(&g_work);
        }
    }
    plat_mutex_unlock(&g_lock);
}

static int same_depth(const Depth *d, const VkImageCreateInfo *ci) {
    return d->width == ci->extent.width && d->height == ci->extent.height && vk_format(d->format)->vk == ci->format;
}

// On a miss, cancel one matching hint if it has not started. Never wait for an in-flight bind.
// doc: docs/dev/reference/vk-formats.md#depth-images
int vk_tex_take_depth(const VkImageCreateInfo *ci, VkImage *image, VkAlloc *memory) {
    if (!__atomic_load_n(&g_on, __ATOMIC_ACQUIRE) || ci->pNext || ci->flags || ci->imageType != VK_IMAGE_TYPE_2D ||
        ci->mipLevels != 1 || ci->arrayLayers != 1 || ci->samples != VK_SAMPLE_COUNT_1_BIT || ci->extent.depth != 1 ||
        ci->tiling != VK_IMAGE_TILING_OPTIMAL || ci->sharingMode != VK_SHARING_MODE_EXCLUSIVE ||
        ci->initialLayout != VK_IMAGE_LAYOUT_UNDEFINED || ci->extent.width > 256 || ci->extent.height > 256 ||
        (ci->format != VK_FORMAT_D32_SFLOAT && ci->format != VK_FORMAT_D16_UNORM)) return 0;
    plat_mutex_lock(&g_lock);
    for (unsigned i = g_depth.nready; i-- > 0;) {
        Depth *d = &g_depth.ready[i];
        if (!same_depth(d, ci) || d->usage != ci->usage) continue;
        *image = d->image, *memory = d->memory;
        g_c.depth_taken++, g_c.depth_held -= d->memory.size;
        *d = g_depth.ready[--g_depth.nready];
        plat_mutex_unlock(&g_lock);
        return 1;
    }
    for (unsigned i = g_depth.nwait; i-- > 0;)
        if (same_depth(&g_depth.waiting[i], ci)) {
            g_depth.waiting[i] = g_depth.waiting[--g_depth.nwait];
            plat_cond_broadcast(&g_done);
            break;
        }
    g_c.depth_missed++;
    plat_mutex_unlock(&g_lock);
    return 0;
}

// ---- registrations (guest threads)
enum { OK_ASTC, OK_OTHER, NO_UNCOMPRESSED, NO_FLAGS, NO_KIND, NO_MEMORY };

static int eligible(const NvnTexView *v, int *cpu_visible) {
    // This game sets IMAGE on every compressed texture it registers (5,184 of 5,200 on the court route, 2026-12-11):
    // a compressed format is no render target and no storage image, so that flag says nothing here. A copy into one
    // is seen by vk_pool_wrote.
    const uint32_t written = NVN_TEXTURE_FLAGS_DISPLAY | NVN_TEXTURE_FLAGS_VIDEO_DECODE | NVN_TEXTURE_FLAGS_SPARSE;
    const VkFmt *f = vk_format(v->d.format);
    if (v->d.target == NVN_TEXTURE_TARGET_BUFFER || v->d.samples > 1 || !f->vk || !f->bpb || !v->L.size ||
        (f->flags & (VKF_DEPTH | VKF_STENCIL)))
        return NO_KIND;
    if (!(f->flags & VKF_COMPRESSED)) return NO_UNCOMPRESSED;
    if ((uint32_t)v->d.flags & written) return NO_FLAGS;
    if (!gfx_gpu_to_host(v->gpu, NULL)) return NO_MEMORY;
    int pf = vk_pool_flags(v->gpu);   // as make_tex reads it
    *cpu_visible = pf >= 0 && !(pf & NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS);
    return vk_tex_astc_decoded(v->d.format) ? OK_ASTC : OK_OTHER;
}

void vk_tex_prefetch_registered(uint32_t id, const NvnTexView *v) {
    (void)id;
    if (!__atomic_load_n(&g_on, __ATOMIC_ACQUIRE) || !v) return;
    uint64_t not_before = vk_sync_fence();   // every job queued so far: a copy into it among them is done first
    plat_mutex_lock(&g_lock);
    g_c.registered++;
    int known = find(v->gpu, &v->d, &v->L) != NULL;   // registered again (most registrations)
    plat_mutex_unlock(&g_lock);
    if (known) return;
    int cpu_visible = 0, why = eligible(v, &cpu_visible);
    uint64_t cost = why <= OK_OTHER ? vk_tex_contents_size(v) : 0;
    plat_mutex_lock(&g_lock);
    const Pool *p = why <= OK_OTHER ? pool_at(v->gpu) : NULL;
    if (why <= OK_OTHER && (!p || (p->flags & NVN_MEMORY_POOL_FLAGS_VIRTUAL)))
        why = p ? NO_KIND : NO_MEMORY;   // a virtual pool's pages move under the texture
    Entry *e = why <= OK_OTHER && !g_stop && !find(v->gpu, &v->d, &v->L) ? calloc(1, sizeof *e) : NULL;
    if (e) e->v = *v;
    if (!e || !idx_add(e)) {
        g_c.skip_uncompressed += why == NO_UNCOMPRESSED, g_c.skip_flags += why == NO_FLAGS;
        g_c.skip_kind += why == NO_KIND, g_c.skip_memory += why == NO_MEMORY;
        free(e);
        plat_mutex_unlock(&g_lock);
        return;
    }
    e->end = v->gpu + v->L.size, e->astc = why == OK_ASTC, e->cpu_visible = cpu_visible;
    e->not_before = not_before, e->cost = cost;
    g_c.queued++, g_c.astc += e->astc, g_c.other += !e->astc;
    e->state = E_WAIT, q_push(&g_wait, e);
    if (!g_nthreads) start_helpers();
    plat_cond_broadcast(&g_work);
    plat_mutex_unlock(&g_lock);
}

// ---- writes into queued textures: the GPU's (replay thread, while recording), the host's (a guest thread)
typedef struct { uint64_t seq; int mark; } Wrote;
static void wrote_one(Entry *e, void *arg) {
    Wrote *w = arg;
    if (e->state == E_MADE) {
        w->mark = 1;
        return;
    }
    if (e->state == E_DONE || e->state == E_HELD || e->cancel) return;
    g_c.writes++;
    __atomic_add_fetch(&e->gen, 1, __ATOMIC_RELAXED);   // a helper preparing it stops and queues it again
    if (w->seq > e->not_before) e->not_before = w->seq;
    if (e->state == E_READY) {   // its contents are from before the write: prepared again after it
        q_remove(&g_ready, e), free_bytes(e);
        e->state = E_WAIT, q_push(&g_wait, e);
        plat_cond_broadcast(&g_work);
    }
}

static int wrote(uint64_t gpu, uint64_t size, uint64_t seq) {   // 1: an image made ahead is there
    Wrote w = {seq, 0};
    plat_mutex_lock(&g_lock);
    if (g_n) each_overlap(gpu, size, wrote_one, &w);
    plat_mutex_unlock(&g_lock);
    return w.mark;
}

void vk_tex_prefetch_gpu_wrote(uint64_t gpu, uint64_t size) {
    if (!__atomic_load_n(&g_on, __ATOMIC_ACQUIRE) || !size) return;
    if (wrote(gpu, size, g_rec_seq)) vk_tex_mark_undrawn(gpu, size, g_rec_seq);
}

void vk_tex_prefetch_host_wrote(uint64_t gpu, uint64_t size) {   // images made ahead: vk_tex_host_write marks them
    if (__atomic_load_n(&g_on, __ATOMIC_ACQUIRE) && size) wrote(gpu, size, 0);
}

// ---- images made ahead (replay thread)
static Entry *next_ready(uint64_t completed) {   // g_lock held; not one leaving with its pool (a finalize waits)
    uint32_t seen = 0;
    for (Entry *e = g_ready.head; e && seen < SCAN; e = e->next, seen++)
        if (!e->cancel && e->not_before <= completed) return e;
    return NULL;
}

// One prepared texture's image made and filled in cb: 1 when the budget let it.
static int adopt_one(VkCommandBuffer cb, VkArena *arena, uint64_t completed, uint64_t t0, uint64_t *job_bytes) {
    plat_mutex_lock(&g_lock);
    Entry *e = next_ready(completed);
    uint64_t spent = g_spent_ns + (plat_now_ns() - t0);
    if (!e || (g_spent_bytes && (spent >= g_allow_ns || g_spent_bytes + e->cost > g_allow_bytes))) {
        if (e) g_c.budget_stops++;
        plat_mutex_unlock(&g_lock);
        return 0;
    }
    q_remove(&g_ready, e);
    e->state = E_HELD, e->readers++;
    plat_mutex_unlock(&g_lock);
    uint64_t bytes = 0;
    int r = vk_tex_gc_storage_live(e->v.gpu, 0, NULL) ? vk_tex_adopt(cb, arena, &e->v, e->bytes, e->hash, e->nchunks, &bytes)
                                                       : -2;
    plat_mutex_lock(&g_lock);
    if (r == -2 && !e->cancel) {   // its pool is not live in stream order yet: later
        e->state = E_READY, q_push(&g_ready, e);
    } else {
        free_bytes(e);
        e->state = r == 1 ? E_MADE : E_DONE;   // 0: a use made it first (an alias); -1: it cannot be made
        if (r == 1) g_c.adopted++, g_c.adopted_bytes += bytes, *job_bytes += bytes, g_spent_bytes += e->cost;
    }
    e->readers--;
    plat_cond_broadcast(&g_done), plat_cond_broadcast(&g_work);
    plat_mutex_unlock(&g_lock);
    return r != -2;
}

void vk_tex_prefetch_job(VkCommandBuffer cb, VkArena *arena, uint64_t seq) {
    g_rec_seq = seq;
    if (!__atomic_load_n(&g_on, __ATOMIC_ACQUIRE)) return;
    plat_mutex_lock(&g_lock);
    if (g_wait.n) plat_cond_broadcast(&g_work);   // a helper may wait for the GPU to reach a registration
    int idle = !g_ready.n || g_vram_pause || g_test.stop_adopting;
    plat_mutex_unlock(&g_lock);
    if (idle) return;
    uint64_t t0 = plat_now_ns(), completed = vk_sync_completed(), job_bytes = 0;
    while (adopt_one(cb, arena, completed, t0, &job_bytes)) {}   // the first of a present always (progress)
    plat_mutex_lock(&g_lock);
    g_spent_ns += plat_now_ns() - t0;
    if (job_bytes > g_c.largest_job) g_c.largest_job = job_bytes;
    plat_mutex_unlock(&g_lock);
}

// The GPU's device-local memory in use above the share of its budget (VK_EXT_memory_budget; never without it).
static int vram_full(uint32_t permille) {
    uint64_t usage[VK_MAX_MEMORY_HEAPS], budget[VK_MAX_MEMORY_HEAPS], u = 0, b = 0;
    uint32_t n = vk_mem_budget(usage, budget);
    for (uint32_t h = 0; h < n; h++)
        if (g_vk.memp.memoryHeaps[h].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) u += usage[h], b += budget[h];
    if (!permille) permille = VRAM_PERMILLE;
    return b && u * 1000 > b * permille;
}

void vk_tex_prefetch_present(void) {
    if (!__atomic_load_n(&g_on, __ATOMIC_ACQUIRE)) return;
    uint64_t now = plat_now_ns(), dt = g_last_present_ns ? now - g_last_present_ns : 0;
    g_last_present_ns = now;
    plat_mutex_lock(&g_lock);
    g_presents++;
    uint64_t ns = g_ready.n > LONG_QUEUE && dt && dt <= LATE_NS ? LONG_NS : dt > LATE_NS ? BASE_NS / 2 : BASE_NS;
    g_allow_ns = g_test.ns ? g_test.ns : ns, g_allow_bytes = g_test.bytes ? g_test.bytes : PER_PRESENT;
    g_spent_ns = g_spent_bytes = 0;
    uint32_t after = g_test.drop_after ? g_test.drop_after : DROP_AFTER;
    for (Entry *e = g_ready.head, *next; e; e = next) {   // prepared and never made: given back
        next = e->next;
        if (g_presents - e->ready_at < after) continue;
        g_c.dropped_old++, g_c.dropped_old_bytes += e->cost;
        q_remove(&g_ready, e), free_bytes(e), e->state = E_DONE;
        plat_cond_broadcast(&g_work);
    }
    // Release a few unused images per present, outside the queue lock.
    Depth old[4];
    unsigned nold = 0;
    uint32_t age = g_test.drop_after ? g_test.drop_after : DEPTH_AGE;
    for (unsigned i = g_depth.nready; i-- > 0 && nold < 4;) {
        Depth *d = &g_depth.ready[i];
        if (g_presents - d->at < age) continue;
        old[nold++] = *d;
        g_c.depth_expired++, g_c.depth_held -= d->memory.size;
        *d = g_depth.ready[--g_depth.nready];
    }
    int check = g_ready.n != 0;
    uint32_t permille = g_test.vram_permille;
    plat_mutex_unlock(&g_lock);
    for (unsigned i = 0; i < nold; i++) release_depth(&old[i]);
    g_vram_pause = check && vram_full(permille);
    if (g_vram_pause) __atomic_add_fetch(&g_c.vram_paused, 1, __ATOMIC_RELAXED);
}

// ---- first uses (replay thread, vk_tex_prepare of a new image)
const uint8_t *vk_tex_prefetch_take(uint64_t gpu, const NvnTexDesc *d, const NvnLayout *L, const uint64_t **hash,
                                    uint32_t *nchunks, void **handle) {
    *hash = NULL, *nchunks = 0, *handle = NULL;
    if (!__atomic_load_n(&g_on, __ATOMIC_ACQUIRE)) return NULL;
    plat_mutex_lock(&g_lock);
    Entry *e = find(gpu, d, L);
    const uint8_t *r = NULL;
    if (e && e->state == E_READY) {
        q_remove(&g_ready, e);
        e->state = E_HELD, e->readers++;
        r = e->bytes, *hash = e->hash, *nchunks = e->nchunks, *handle = e;
    } else if (e && (e->state == E_WAIT || e->state == E_BUSY)) {   // used before it was ready
        if (e->state == E_WAIT) q_remove(&g_wait, e);
        if (e->state == E_BUSY) e->cancel = 1;
        e->state = E_DONE, g_c.first_use_before++;
    }
    plat_mutex_unlock(&g_lock);
    return r;
}

void vk_tex_prefetch_release(void *handle, int used) {
    Entry *e = handle;
    plat_mutex_lock(&g_lock);
    free_bytes(e);
    e->state = E_DONE, e->readers--;
    if (used) g_c.taken++;
    else g_c.changed++;
    plat_cond_broadcast(&g_done), plat_cond_broadcast(&g_work);
    plat_mutex_unlock(&g_lock);
}

// ---- the start and the end
static uint64_t cap_for_device(void) {   // dedicated: 1/8 of its memory budget up to 1 GiB; else 1/16 up to 512 MiB
    uint64_t usage[VK_MAX_MEMORY_HEAPS], budget[VK_MAX_MEMORY_HEAPS], b = 0;
    uint32_t n = vk_mem_budget(usage, budget);
    for (uint32_t h = 0; h < g_vk.memp.memoryHeapCount; h++)
        if (g_vk.memp.memoryHeaps[h].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)
            b += h < n && budget[h] ? budget[h] : g_vk.memp.memoryHeaps[h].size;
    uint64_t cap = g_vk.caps.discrete ? b / 8 : b / 16, most = g_vk.caps.discrete ? 1ull << 30 : 512ull << 20;
    return cap < most ? cap : most;
}

void vk_tex_prefetch_start(void) {
    int on = cfg_bool("vk-tex-prefetch");
    if (on) (void)vk_format(0);   // initialise the format table before any helper can query it
    uint64_t cap = on ? cap_for_device() : 0;
    plat_mutex_lock(&g_lock);
    memset(&g_c, 0, sizeof g_c), memset(&g_test, 0, sizeof g_test);
    g_stop = 0, g_rec_seq = 0, g_presents = g_last_present_ns = 0, g_vram_pause = 0;
    g_allow_ns = BASE_NS, g_allow_bytes = PER_PRESENT, g_spent_ns = g_spent_bytes = 0;
    g_cap = g_c.cap = cap;
    __atomic_store_n(&g_on, on, __ATOMIC_RELEASE);
    plat_mutex_unlock(&g_lock);
    if (on)
        rt_log("vk tex prefetch: on: compressed textures prepared from their registration, at most %.0f MiB prepared and "
               "waiting, %u helper threads from the first one", cap / 1048576.0, helper_count());
}

static void log_counts(const VkTexPrefetchCounts *c, uint64_t drawn, uint64_t changed, uint64_t never) {
    rt_log("vk tex prefetch: %llu registrations; %llu storages queued (%llu ASTC, %llu other compressed); not queued: "
           "%llu uncompressed, %llu compressed with a display, video or sparse flag, %llu of another kind or pool, %llu in no pool",
           (unsigned long long)c->registered, (unsigned long long)c->queued, (unsigned long long)c->astc,
           (unsigned long long)c->other, (unsigned long long)c->skip_uncompressed, (unsigned long long)c->skip_flags,
           (unsigned long long)c->skip_kind, (unsigned long long)c->skip_memory);
    rt_log("vk tex prefetch: %llu prepared by %llu helpers (%.1f MiB as the images take them, %.1f ms of their time); "
           "%llu images made ahead (%.1f MiB as upload_mib counts, %.1f MiB the most in one job), %llu of them used, %llu "
           "never used; %llu contents taken at a first use; %llu used before they were prepared",
           (unsigned long long)c->prepared, (unsigned long long)c->helpers, c->prepared_bytes / 1048576.0,
           c->helper_ns / 1e6, (unsigned long long)c->adopted, c->adopted_bytes / 1048576.0,
           c->largest_job / 1048576.0, (unsigned long long)drawn, (unsigned long long)never,
           (unsigned long long)c->taken, (unsigned long long)c->first_use_before);
    rt_log("vk tex prefetch: prepared again because memory changed: %llu (%llu at a first use of an image made ahead), "
           "%llu writes into queued ones (GPU or host); given up: %llu with their pool, %llu not made within %u presents (%.1f "
           "MiB); held at most %.1f MiB of %.1f; %llu helper waits at the cap, %llu presents paused for GPU memory, "
           "%llu finalizes waited for a reader (%.2f ms)",
           (unsigned long long)(c->changed + changed), (unsigned long long)changed, (unsigned long long)c->writes,
           (unsigned long long)c->dropped_pool, (unsigned long long)c->dropped_old, DROP_AFTER,
           c->dropped_old_bytes / 1048576.0, c->held_max / 1048576.0, c->cap / 1048576.0,
           (unsigned long long)c->cap_waits, (unsigned long long)c->vram_paused, (unsigned long long)c->pool_waits,
           c->pool_wait_ns / 1e6);
}

void vk_tex_prefetch_stop(void) {
    plat_mutex_lock(&g_lock);
    int was_on = g_on;
    g_stop = 1;
    plat_cond_broadcast(&g_work), plat_cond_broadcast(&g_done);
    plat_mutex_unlock(&g_lock);
    for (unsigned i = 0; i < g_nthreads; i++) plat_thread_join(g_threads[i]);
    for (unsigned i = 0; i < g_depth.nready; i++) release_depth(&g_depth.ready[i]);
    uint64_t drawn = 0, changed = 0, never = 0;
    if (was_on) vk_tex_prefetched_counts(&drawn, &changed, &never);
    plat_mutex_lock(&g_lock);
    g_nthreads = 0, g_busy = 0;
    g_depth.nwait = g_depth.nready = g_depth.busy = 0;
    g_c.depth_held = 0;
    for (uint32_t i = 0; i < g_n; i++) free_bytes(g_idx[i]), free(g_idx[i]);
    free(g_idx), free(g_pools);
    g_idx = NULL, g_n = g_idx_cap = 0, g_pools = NULL, g_npools = g_pools_cap = 0, g_max_size = 0;
    g_wait = (Queue){0}, g_ready = (Queue){0};
    g_hold = 0, g_held = 0;
    __atomic_store_n(&g_on, 0, __ATOMIC_RELEASE);
    VkTexPrefetchCounts c = g_c;
    plat_mutex_unlock(&g_lock);
    if (was_on) log_counts(&c, drawn, changed, never);
    if (c.depth_queued)
        rt_log("vk tex prefetch: depth targets: %llu hints, %llu bound, %llu taken, %llu made on demand, "
               "%llu expired, %llu unavailable (%llu over the reserve's cap, %llu past the GPU's memory budget), "
               "%.2f MiB peak reserve; %llu hints for a storage that already had an image",
               (unsigned long long)c.depth_queued, (unsigned long long)c.depth_made, (unsigned long long)c.depth_taken,
               (unsigned long long)c.depth_missed, (unsigned long long)c.depth_expired,
               (unsigned long long)c.depth_failed, (unsigned long long)c.depth_no_room,
               (unsigned long long)c.depth_no_vram, c.depth_peak / 1048576.0, (unsigned long long)c.depth_stored);
}

void vk_tex_prefetch_counts(VkTexPrefetchCounts *out) {
    plat_mutex_lock(&g_lock);
    *out = g_c;
    plat_mutex_unlock(&g_lock);
}

// ---- self-tests
void vk_tex_prefetch_test_set(const VkTexPrefetchTest *t) {
    plat_mutex_lock(&g_lock);
    g_test = *t;
    if (t->ns) g_allow_ns = t->ns;
    if (t->bytes) g_allow_bytes = t->bytes;
    plat_cond_broadcast(&g_work);
    plat_mutex_unlock(&g_lock);
}

void vk_tex_prefetch_test_hold(uint64_t gpu) {
    plat_mutex_lock(&g_lock);
    g_hold = gpu;
    plat_cond_broadcast(&g_work);
    plat_mutex_unlock(&g_lock);
}

int vk_tex_prefetch_test_held(uint64_t timeout_ns) {
    uint64_t end = plat_now_ns() + timeout_ns;
    plat_mutex_lock(&g_lock);
    while (!g_held && plat_now_ns() < end) plat_cond_wait_ns(&g_done, &g_lock, end - plat_now_ns());
    int held = g_held;
    plat_mutex_unlock(&g_lock);
    return held;
}

int vk_tex_prefetch_idle(uint64_t timeout_ns) {
    uint64_t end = plat_now_ns() + timeout_ns;
    plat_mutex_lock(&g_lock);
    while ((g_wait.n || g_busy || g_depth.nwait || g_depth.busy) && plat_now_ns() < end)
        plat_cond_wait_ns(&g_done, &g_lock, GPU_POLL_NS);
    int idle = !g_wait.n && !g_busy && !g_depth.nwait && !g_depth.busy;
    plat_mutex_unlock(&g_lock);
    return idle;
}
