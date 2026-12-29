// Imports not made when the pool was (--vk-pools-lazy): 0 imports a pool when the game makes it, on the game's thread;
// 1 (default) defers the pools the CPU cannot access to the first command that addresses them as a buffer, and imports
// the others as 0 does, before the game can write into them: on Windows an import can lose a byte written meanwhile
// (doc: docs/dev/reference/vk-memory.md#bytes-lost-in-an-import); 2 also
// gives the pools the CPU can access to the helper thread (vk_pool_import.c) in creation order, or imports them at
// their first use if that comes first; 3 stages eligible pools from the CPU through the job arena until a direct use.
// The driver holds every page of an import in RAM, and most pools the CPU cannot access are storage of render targets
// and textures, which exist as images and are never addressed as buffers. In 1 to 3 the lock is let go around page
// preparation and the driver's import; the pool is IMP_BUSY meanwhile, and a first use or a finalize of it waits
// (g_import_cond) for the end. A pool is imported once, and never used before its import ended. The counts and the
// end lines are here too. doc: docs/dev/reference/vk-memory.md#lazy-import
#include <string.h>

#include "base/cfg.h"
#include "vk_pool_import.h"
#include "vk_pool_int.h"

static int g_lazy = -1;           // read at the back end's first pool (g_pool_lock)
static VkPoolImports g_ic;        // the counts (g_pool_lock)
static uint64_t g_first_ns, g_first_max, g_bg_ns, g_bg_max, g_wait_ns;   // time in the driver's import; waiting
static uint64_t g_first_queued_bytes;   // the bytes of the first uses of pools that waited for the helper
static PlatCond g_import_cond;    // with g_pool_lock: an import with the lock let go ended; a thread waits for one
static unsigned g_waiting;        // threads in vk_pool_wait_import (the self-tests' hold lets the helper go on then)
static uint64_t g_hold;           // self-tests: the helper stops after claiming this pool (0: none)
static int g_held;                // the helper is stopped at g_hold

void vk_pool_lazy_start(void) {   // g_pool_lock held
    memset(&g_ic, 0, sizeof g_ic);   // the import counts: the last start's stay readable until here (self-tests)
    g_first_ns = g_first_max = g_bg_ns = g_bg_max = g_wait_ns = g_first_queued_bytes = 0;
}

int vk_pool_lazy_mode(void) {   // g_pool_lock held
    if (g_lazy < 0) g_lazy = (int)cfg_int("vk-pools-lazy");
    return g_lazy;
}

void vk_pool_lazy_made(int imp, uint64_t n) {   // g_pool_lock held
    if (imp == IMP_LAZY) g_ic.lazy++, g_ic.lazy_bytes += n;
    if (imp == IMP_STAGED) g_ic.staged++, g_ic.staged_bytes += n;
    if (imp == IMP_QUEUED) g_ic.queued++, g_ic.queued_bytes += n;
}

void vk_pool_lazy_dropped(void) { g_ic.dropped++; }   // g_pool_lock held

static Import *find_id(const uint8_t *lo, uint64_t id) {   // g_pool_lock held: the entry made as id, wherever it moved
    uint32_t a = 0, b = g_pool_nimp;
    while (a < b) {
        uint32_t mid = (a + b) / 2;
        if (g_pool_imp[mid].lo < lo) a = mid + 1;
        else b = mid;
    }
    for (; a < g_pool_nimp && g_pool_imp[a].lo == lo; a++)
        if (g_pool_imp[a].id == id) return &g_pool_imp[a];
    return NULL;
}

void vk_pool_wait_import(Import *m) {
    const uint8_t *lo = m->lo;
    uint64_t id = m->id, t0 = plat_now_ns();
    g_waiting++;
    plat_cond_broadcast(&g_import_cond);   // the self-tests' hold lets the helper go on
    const Import *e;
    while ((e = find_id(lo, id)) && e->imp == IMP_BUSY) plat_cond_wait(&g_import_cond, &g_pool_lock);
    g_waiting--;
    uint64_t dt = plat_now_ns() - t0;
    g_ic.waits++, g_wait_ns += dt;
    if (dt > g_ic.wait_max_ns) g_ic.wait_max_ns = dt;
}

// Self-tests: the helper, having claimed the held pool, stops until a thread waits for it or the hold is lifted.
static void hold_here(void) {   // g_pool_lock held
    g_held = 1;
    plat_cond_broadcast(&g_import_cond);
    while (g_hold && !g_waiting) plat_cond_wait(&g_import_cond, &g_pool_lock);
    g_held = 0;
}

// A live deferred pool is imported by the helper or at first direct use. g_pool_lock held on entry and return.
// It is let go around the driver's import (m is IMP_BUSY meanwhile). m is stale afterwards.
void vk_pool_import_now(Import *m, int helper) {
    uint8_t *lo = m->lo;
    uint64_t n = (uint64_t)(m->hi - m->lo), id = m->id, serial = m->serial;
    uint32_t flags = m->flags;
    int was = m->imp, unlocked = g_lazy >= 1;
    int prefault = helper && m->prefault;
    m->imp = IMP_BUSY;
    if (helper && g_hold && serial == g_hold) hold_here();
    if (unlocked) plat_mutex_unlock(&g_pool_lock);
    VkBuffer buf = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    uint64_t t0 = plat_now_ns(), prep = 0;
    if (prefault) {
        // Fault in committed pages outside the driver. Its 50.7 ms import at the title held up presentation.
        // Read only, leaving both the game's data and its write tracking intact. IMP_BUSY keeps the pool alive.
        for (uint64_t off = 0; off < n; off += 4096)
            (void)__atomic_load_n((const volatile uint8_t *)lo + off, __ATOMIC_RELAXED);
        uint64_t now = plat_now_ns();
        prep = now - t0;
        t0 = now;
    }
    int ok = vk_pool_import_range(lo, n, &buf, &mem);
    uint64_t dt = plat_now_ns() - t0;
    if (ok) vk_name(VK_OBJECT_TYPE_BUFFER, (uint64_t)buf, "pool %llu flags %#x", (unsigned long long)serial, flags);
    else rt_say("vk: pool %llu (%llu bytes, flags %#x) could not be imported: draws reading it read zeros",
                (unsigned long long)serial, (unsigned long long)n, flags);
    if (unlocked) plat_mutex_lock(&g_pool_lock);
    Import *e = unlocked ? find_id(lo, id) : m;   // there: an IMP_BUSY entry is never finalized, so never freed
    // vk_pool_import_range may have created and destroyed a buffer before the driver refused the allocation.
    if (ok) e->buf = buf, e->mem = mem;
    else vk_pool_count_failed();
    e->imp = IMP_DONE;
    if (helper) {
        if (prefault) g_ic.prepared++, g_ic.prep_ns += prep;
        g_ic.helper++, g_ic.helper_bytes += n, g_bg_ns += dt;
        if (dt > g_bg_max) g_bg_max = dt;
    } else {
        g_ic.first++, g_ic.first_bytes += n, g_first_ns += dt;
        if (was == IMP_QUEUED) g_ic.first_queued++, g_first_queued_bytes += n;
        if (was == IMP_STAGED) g_ic.promoted++, g_ic.promoted_bytes += n;
        if (dt > g_first_max) g_first_max = dt;
    }
    if (unlocked) plat_cond_broadcast(&g_import_cond);
}

void vk_pool_bg_import(const uint8_t *lo, uint64_t id) {
    plat_mutex_lock(&g_pool_lock);
    Import *m = find_id(lo, id);
    // Not there (finalized and freed), finalized, or imported at its first use (done or in progress): nothing to do.
    if (m && m->imp == IMP_QUEUED && !m->dead_after) vk_pool_import_now(m, 1);
    plat_mutex_unlock(&g_pool_lock);
}

void vk_pool_imports(VkPoolImports *out) {   // after the end: the last start's (its waiting as at its end)
    plat_mutex_lock(&g_pool_lock);
    *out = g_ic;
    if (g_pool_mode != POOLS_UNDECIDED) out->waiting = 0;
    for (uint32_t i = 0; i < g_pool_nimp && g_pool_mode != POOLS_UNDECIDED; i++)
        out->waiting += g_pool_imp[i].imp == IMP_QUEUED && !g_pool_imp[i].dead_after;
    plat_mutex_unlock(&g_pool_lock);
}

void vk_pool_test_hold(uint64_t serial) {
    plat_mutex_lock(&g_pool_lock);
    g_hold = serial;
    plat_cond_broadcast(&g_import_cond);
    plat_mutex_unlock(&g_pool_lock);
}

int vk_pool_test_held(uint64_t timeout_ns) {
    uint64_t end = plat_now_ns() + timeout_ns;
    plat_mutex_lock(&g_pool_lock);
    while (!g_held) {
        uint64_t now = plat_now_ns();
        if (now >= end || !plat_cond_wait_ns(&g_import_cond, &g_pool_lock, end - now)) break;
    }
    int held = g_held;
    plat_mutex_unlock(&g_pool_lock);
    return held;
}

void vk_pool_lazy_release(void) { vk_pool_test_hold(0); }   // the helper ends the import it holds

// The end of the run's lines of the imports not made when the pool was.
void vk_pool_lazy_end(void) {
    VkPoolImports c;
    vk_pool_imports(&c);
    g_ic.waiting = c.waiting;
    uint64_t lazy_first = c.first - c.first_queued - c.promoted;
    uint64_t lazy_first_bytes = c.first_bytes - g_first_queued_bytes - c.promoted_bytes;
    if (c.staged)
        rt_log("vk pool: staged mirrors: %llu CPU-visible pools (%.1f MiB), %llu needed a direct import (%.1f MiB)",
               (unsigned long long)c.staged, c.staged_bytes / 1048576.0, (unsigned long long)c.promoted,
               c.promoted_bytes / 1048576.0);
    if (c.lazy)
        rt_log("vk pool: %llu pools the CPU cannot access (%.1f MiB) were not imported when made; %llu of them (%.1f "
               "MiB) were imported when a command first addressed them as buffers",
               (unsigned long long)c.lazy, c.lazy_bytes / 1048576.0, (unsigned long long)lazy_first,
               lazy_first_bytes / 1048576.0);
    if (c.first)
        rt_log("vk pool: the imports at a first use took %.1f ms of the threads that first used the pools (in the "
               "game, the replay thread), %.2f ms the longest", g_first_ns / 1e6, g_first_max / 1e6);
    if (c.prepared)
        rt_log("vk pool: helper read one byte per page of %llu pools before import in %.2f ms",
               (unsigned long long)c.prepared, c.prep_ns / 1e6);
    if (c.queued)
        rt_log("vk pool: background import (vk-pools-lazy %d): %llu pools (%.1f MiB) were given to "
               "the helper when made; it imported %llu (%.1f MiB) in %.1f ms of the driver's time (%.2f ms the "
               "longest); %llu (%.1f MiB) were imported at their first use before it reached them; %llu were "
               "finalized before either; %llu still waited at the end. %llu waits for an import in progress, %.2f ms "
               "in all, %.2f ms the longest", g_lazy, (unsigned long long)c.queued, c.queued_bytes / 1048576.0,
               (unsigned long long)c.helper, c.helper_bytes / 1048576.0, g_bg_ns / 1e6, g_bg_max / 1e6,
               (unsigned long long)c.first_queued, g_first_queued_bytes / 1048576.0, (unsigned long long)c.dropped,
               (unsigned long long)c.waiting, (unsigned long long)c.waits, g_wait_ns / 1e6, c.wait_max_ns / 1e6);
    g_lazy = -1;
}
