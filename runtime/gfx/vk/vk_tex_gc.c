// Texture images given back with their memory pool: when the game finalizes a pool, the images whose storage lies in
// it leave the back end's tables between two jobs, in stream order, and are destroyed once the GPU has finished the
// last job queued before the finalize. doc: docs/dev/reference/vk-memory.md#textures-given-back
//
// Why the pool and not the texture. On the console a texture is a description of memory: nvnTextureFinalize frees
// nothing, the bytes stay in the pool, and a descriptor written from the texture still reads them (nvn_intern.c: the
// runtime's descriptors name memory and a format, not an object). Our image IS those bytes once the GPU drew into it
// (vk_tex.c: memory is not read again), so letting it go at the texture's finalize would lose what the console keeps.
// When the pool goes the memory goes: no legal use of the address remains, and a new pool may take it.
//
// The order. nvnMemoryPoolFinalize reaches the back end on a guest thread while jobs queued before it may not be
// recorded yet (they still name the pool's textures) and jobs recorded may still run on the GPU. So the guest thread
// only posts the release (vk_sync_post): the replay thread runs it after it submitted every job queued before the
// finalize and before it records any queued after (vk_tex_detach: tables), and the completion thread destroys the
// images once that last job completed (vk_tex_gc: memory). A job after the finalize that names the address again
// (a new pool there: the GPU window's ranges are reused, nvn_pool.c) makes a new image from the new pool's memory.
//
// --tex-release 0: none of this (images stay to the end of the run and the front end does not reuse window ranges),
// the behaviour before 2026-12-10.
//
// Lock: g_lock (this file: the live pools and the batches waiting for the GPU). vk_tex.c holds its own lock while it
// asks vk_tex_gc_storage_live, so this one comes after it; it is never held while calling into vk_tex.c or vk_mem.c.
#include <stdlib.h>

#include "base/cfg.h"
#include "vk_int.h"
#include "vk_view_pass.h"

typedef struct { uint64_t serial, gpu, size; } Live;   // a pool the game has not finalized (as the replay thread sees)
typedef struct Batch {
    VkTex *texs;                // vk_tex_detach's list
    uint64_t after;             // the last job queued before the finalize: destroyed once it completed
    uint64_t bytes;
    uint32_t n;
    struct Batch *next;
} Batch;

static PlatMutex g_lock;
static int g_on;
static Live *g_live;
static uint32_t g_nlive, g_live_cap;
static Batch *g_head, *g_tail;      // in the order of their jobs
static uint64_t g_finished;         // completion may reach a fence before the replay thread posts its release
static uint64_t g_pools, g_images, g_bytes, g_pending, g_pending_max, g_refused;

void vk_tex_gc_start(void) {
    plat_mutex_lock(&g_lock);
    g_on = cfg_bool("tex-release");
    g_nlive = 0, g_finished = 0;
    g_pools = g_images = g_bytes = g_pending = g_pending_max = g_refused = 0;
    plat_mutex_unlock(&g_lock);
}

static void made_run(void *arg) {
    plat_mutex_lock(&g_lock);
    if (g_nlive == g_live_cap) {
        uint32_t cap = g_live_cap ? g_live_cap * 2 : 256;
        Live *l = realloc(g_live, cap * sizeof *l);
        if (!l) rt_fatal("vk tex: out of host memory");
        g_live = l, g_live_cap = cap;
    }
    g_live[g_nlive++] = *(Live *)arg;
    plat_mutex_unlock(&g_lock);
    free(arg);
}

static void free_batch(Batch *b) {
    vk_tex_free(b->texs);
    plat_mutex_lock(&g_lock);
    g_images += b->n, g_bytes += b->bytes;
    plat_mutex_unlock(&g_lock);
    free(b);
}

// Replay thread, in stream order: the pool leaves the live list, its images the tables; they wait for the GPU.
static void gone_run(void *arg) {
    Live g = *(Live *)arg;
    free(arg);
    plat_mutex_lock(&g_lock);
    for (uint32_t i = 0; i < g_nlive; i++)
        if (g_live[i].serial == g.serial) {
            g_live[i] = g_live[--g_nlive];
            break;
        }
    int overlaps = 0;
    for (uint32_t i = 0; i < g_nlive && !overlaps; i++)
        overlaps = g.gpu < g_live[i].gpu + g_live[i].size && g_live[i].gpu < g.gpu + g.size;
    g_pools++;
    plat_mutex_unlock(&g_lock);
    uint32_t n = 0;
    uint64_t bytes = 0;
    VkTex *list = vk_tex_detach(g.gpu, g.size, overlaps, &n, &bytes);
    if (!list) return;
    if (vk_view_observing()) vk_view_refuse(VIEW_RETIRED);
    Batch *b = malloc(sizeof *b);
    if (!b) rt_fatal("vk tex: out of host memory");
    *b = (Batch){list, vk_sync_submitted(), bytes, n, NULL};
    plat_mutex_lock(&g_lock);
    if (b->after <= g_finished) {
        plat_mutex_unlock(&g_lock);
        free_batch(b);
        return;
    }
    if (g_tail) g_tail->next = b;
    else g_head = b;
    g_tail = b;
    g_pending += bytes;
    if (g_pending > g_pending_max) g_pending_max = g_pending;
    plat_mutex_unlock(&g_lock);
}

void vk_tex_gc_pool(const GfxPool *p, int alive) {
    if (!g_on || !p->gpu) return;   // physical memory is addressed through a virtual pool
    Live *g = malloc(sizeof *g);
    if (!g) rt_fatal("vk tex: out of host memory");
    *g = (Live){p->serial, p->gpu, p->size};
    vk_sync_post(alive ? made_run : gone_run, g);
}

int vk_tex_gc_storage_live(uint64_t gpu, uint32_t id, const char *what) {
    if (!g_on) return 1;
    plat_mutex_lock(&g_lock);
    int live = 0;
    for (uint32_t i = 0; i < g_nlive && !live; i++) live = gpu >= g_live[i].gpu && gpu - g_live[i].gpu < g_live[i].size;
    uint64_t refused = live || !what ? 0 : ++g_refused;
    plat_mutex_unlock(&g_lock);
    if (refused == 1)
        rt_log("vk tex: %s: texture view %u names GPU %#llx, in no live memory pool (the game finalized it): it reads "
               "zeros (first of these; counted at the end)", what, id, (unsigned long long)gpu);
    return live;
}

void vk_tex_gc(uint64_t completed) {
    Batch *done = NULL, **end = &done;
    plat_mutex_lock(&g_lock);
    g_finished = completed;
    while (g_head && g_head->after <= completed) {
        Batch *b = g_head;
        g_head = b->next;
        if (!g_head) g_tail = NULL;
        b->next = NULL, *end = b, end = &b->next;
        g_pending -= b->bytes;
    }
    plat_mutex_unlock(&g_lock);
    while (done) {   // outside the lock: vk_tex_free takes vk_mem.c's
        Batch *b = done;
        done = b->next;
        free_batch(b);
    }
}

void vk_tex_gc_counts(uint64_t *images, uint64_t *bytes, uint64_t *pending_bytes) {
    plat_mutex_lock(&g_lock);
    *images = g_images, *bytes = g_bytes, *pending_bytes = g_pending;
    plat_mutex_unlock(&g_lock);
}

void vk_tex_gc_stats_log(void) {
    if (!g_on) {
        rt_log("vk tex: images are kept to the end of the run (--tex-release 0)");
        return;
    }
    rt_log("vk tex: given back with their pools: %llu images (%.1f MiB) from %llu pools finalized; at most %.1f MiB "
           "waited for the GPU; %llu uses of a texture whose pool was gone read zeros",
           (unsigned long long)g_images, g_bytes / 1048576.0, (unsigned long long)g_pools, g_pending_max / 1048576.0,
           (unsigned long long)g_refused);
}

void vk_tex_gc_destroy(void) {   // the GPU is idle (vk_sync_stop waited for it)
    vk_tex_gc(~0ull);
    plat_mutex_lock(&g_lock);
    free(g_live), g_live = NULL, g_nlive = g_live_cap = 0;
    plat_mutex_unlock(&g_lock);
}
