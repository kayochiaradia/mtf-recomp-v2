// The pools' imports that are not made when the pool is (--vk-pools-lazy, vk_pool_lazy.c and vk_pool_import.c),
// without the game: pools of the test's own memory given to a running back end, with a host whose GPU addresses are the host's
// (as a CPU-visible pool's are in the game). The helper's place in an import is made certain by a hold (the helper
// stops after it claimed a given pool until a thread waits for it), never by a sleep.
// The mirrors made ahead (--vk-mirror-ahead) are tested here too, on the replay thread by hand: a present's fill is
// vk_pool_present in a command buffer of the test's, a job's reads and refresh are vk_pool_job_begin, vk_pool_read and
// vk_pool_sync_used in another, each awaited, so no wait is a sleep or a race. The read cache of one recording
// (vk_pool_reads.h) is pure and tested without a GPU (gfx-vk-pools-read-cache).
// doc: docs/dev/reference/vk-memory.md#lazy-import, docs/dev/reference/vk-memory.md#mirror-ahead
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "nvn/gfx_backend.h"
#include "nvn/nvn.h"
#include "platform/platform.h"
#include "selftest.h"
#include "vk/vk_backend.h"
#include "vk/vk_int.h"
#include "vk/vk_pool_import.h"
#include "vk/vk_pool_reads.h"

enum { NMEM = 64, POOL = 256 << 10 };
static const uint64_t SECOND = 1000000000ull;

// ---- the host: the tests' memory, its GPU addresses its host addresses
typedef struct { uint8_t *at, *raw; size_t n, raw_n; } Mem;
static Mem g_mem[NMEM];
static int g_nmem;

static uint8_t *host_of(uint64_t gpu, uint64_t *avail) {
    for (int i = 0; i < g_nmem; i++)
        if (gpu >= (uint64_t)(uintptr_t)g_mem[i].at && gpu < (uint64_t)(uintptr_t)g_mem[i].at + g_mem[i].n) {
            if (avail) *avail = (uint64_t)(uintptr_t)g_mem[i].at + g_mem[i].n - gpu;
            return (uint8_t *)(uintptr_t)gpu;
        }
    if (avail) *avail = 0;
    return NULL;
}
static const NvnTexView *no_view(uint32_t id) { return (void)id, NULL; }
static const uint8_t *no_sampler(uint32_t id) { return (void)id, NULL; }
static const GfxShader *no_shader(uint64_t id) { return (void)id, NULL; }
static const GfxHost HOST = {host_of, no_view, no_sampler, no_shader, plat_now_ns};

// A pool of POOL bytes at the import alignment (the import takes whole aligned pages), filled with seed's bytes (or,
// with fill 0, never written by the CPU).
static GfxPool pool_make(uint64_t serial, uint32_t flags, uint8_t seed, int fill) {
    uint64_t align = g_vk.caps.import_align > 65536 ? g_vk.caps.import_align : 65536;
    Mem *m = &g_mem[g_nmem++];
    m->raw_n = POOL + align, m->raw = plat_mem_alloc(m->raw_n);
    if (!m->raw) rt_fatal("selftest: no host memory for a pool");
    m->at = (uint8_t *)(((uintptr_t)m->raw + align - 1) & ~(uintptr_t)(align - 1)), m->n = POOL;
    for (size_t i = 0; fill && i < POOL; i++) m->at[i] = (uint8_t)(i * 131 + seed);
    return (GfxPool){serial, (uint64_t)(uintptr_t)m->at, POOL, m->at, flags};
}
static GfxPool pool_new(uint64_t serial, uint32_t flags, uint8_t seed) { return pool_make(serial, flags, seed, 1); }

static void pools_free(void) {
    for (int i = 0; i < g_nmem; i++) plat_mem_free(g_mem[i].raw, g_mem[i].raw_n);
    g_nmem = 0;
}

static const uint32_t VISIBLE = NVN_MEMORY_POOL_FLAGS_CPU_UNCACHED | NVN_MEMORY_POOL_FLAGS_GPU_CACHED;
static const uint32_t GPU_ONLY = NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS | NVN_MEMORY_POOL_FLAGS_GPU_CACHED;

// A back end over the test host with --vk-pools-lazy lazy; NULL (said why) when there is no device, or the pools are
// copies (no host import, or --vk-pools copy: nothing is imported, so nothing waits).
static char g_was[16];
static const GfxBackend *start(const char *name, int lazy) {
    char why[512], dir[1000], value[8];
    int devices = vk_backend_list_devices(why, sizeof why);
    if (devices <= 0) {
        rt_say("selftest: %s skipped: no usable Vulkan device on this PC (%s)", name, devices < 0 ? why : "none");
        return NULL;
    }
    CHECK(st_folder(name, dir, sizeof dir));
    CHECK(plat_mkdir_p(dir));
    snprintf(g_was, sizeof g_was, "%lld", cfg_int("vk-pools-lazy"));
    snprintf(value, sizeof value, "%d", lazy);
    cfg_set("vk-pools-lazy", value, "self-test");
    VkConfig cfg = {cfg_bool("vk-validation"), (int)cfg_int("vk-device"), 0, 0, dir, dir, 0, dir, "", dir, name, ".",
                    NULL, 0};
    cfg.pools = cfg_str("vk-pools");
    gfx_host_set(&HOST);
    const GfxBackend *be = vk_backend_make(&cfg, why, sizeof why);
    CHECK(be != NULL);
    if (be && (!g_vk.caps.host_import || (cfg.pools && !strcmp(cfg.pools, "copy")))) {
        rt_say("selftest: %s skipped: the pools are copies here (no host import, or --vk-pools copy)", name);
        be->finish();
        be = NULL;
    }
    if (!be) gfx_host_set(NULL), cfg_set("vk-pools-lazy", g_was, "self-test");
    return be;
}

static void stop(const GfxBackend *be) {
    be->finish();
    gfx_host_set(NULL);
    cfg_set("vk-pools-lazy", g_was, "self-test");
    pools_free();
}

static VkPoolImports counts(void) {
    VkPoolImports c;
    vk_pool_imports(&c);
    return c;
}

// The GPU copies n bytes from one pool's address to another's, and the copy is awaited (the replay thread).
typedef struct { VkSpan from, to; uint64_t n; } CopyCtx;
static void copy_on_replay(void *arg) {
    const CopyCtx *c = arg;
    VkCommandBuffer cb = vk_sync_one_shot_begin();
    VkBufferCopy r = {c->from.off, c->to.off, c->n};
    vkCmdCopyBuffer(cb, c->from.buf, c->to.buf, 1, &r);
    VkMemoryBarrier2 mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, NULL, VK_PIPELINE_STAGE_2_COPY_BIT,
                           VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT};
    VkDependencyInfo di = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO, NULL, 0, 1, &mb};
    vkCmdPipelineBarrier2(cb, &di);
    vk_sync_one_shot_end(cb);
}

// The GPU reads 4 KiB of from at off and writes them into to at dst: 1 when to holds from's bytes there afterwards.
static int gpu_copies(const GfxPool *from, uint64_t off, const GfxPool *to, uint64_t dst) {
    CopyCtx c = {{0}, {0}, 4096};
    if (!vk_pool_span(from->gpu + off, 4096, &c.from) || !c.from.buf) return 0;
    if (!vk_pool_span(to->gpu + dst, 4096, &c.to) || !c.to.buf) return 0;
    memset(to->mem + dst, 0, 4096);
    vk_sync_on_replay(copy_on_replay, &c);
    return !memcmp(to->mem + dst, from->mem + off, 4096);
}

// ---- the queue: a pool used before the helper reaches it is imported then, by its user; one finalized before is
// never imported; one finalized while the helper imports it is finalized once the import ended; a pool the CPU cannot
// access is never given to the helper. The helper is held on the first pool meanwhile.
static void t_queue(Cpu *c) {
    (void)c;
    const GfxBackend *be = start("gfx-vk-pools-queue", 2);
    if (!be) return;
    uint32_t flags = NVN_MEMORY_POOL_FLAGS_CPU_CACHED | NVN_MEMORY_POOL_FLAGS_GPU_UNCACHED;
    GfxPool p1 = pool_new(901, VISIBLE, 1), p2 = pool_new(902, flags, 2), p3 = pool_new(903, VISIBLE, 3);
    GfxPool p4 = pool_new(904, GPU_ONLY, 4), out = pool_new(905, VISIBLE, 5);
    vk_pool_test_hold(901);
    vk_pool_made(&p1);
    CHECK(vk_pool_test_held(10 * SECOND));   // the helper took p1 and stops there
    vk_pool_made(&p2), vk_pool_made(&p3), vk_pool_made(&p4);
    VkSpan s = {0};
    CHECK(vk_pool_span(p2.gpu + 0x100, 256, &s) && s.buf && s.off == 0x100 && s.host == p2.mem + 0x100);
    VkPoolImports n = counts();
    CHECK_EQ(n.first, 1);          // p2, by this thread, while the helper holds p1
    CHECK_EQ(n.first_queued, 1);
    CHECK_EQ(n.helper, 0);
    vk_pool_gone(&p3);             // waiting behind p1: never imported
    CHECK(!vk_pool_span(p3.gpu, 256, &s));
    vk_pool_gone(&p1);             // the helper's: the finalize waits for that import's end
    vk_pool_test_hold(0);
    CHECK(vk_pool_bg_idle(10 * SECOND));
    n = counts();
    CHECK_EQ(n.queued, 3);         // p1, p2, p3; p4 is the GPU's only
    CHECK_EQ(n.helper, 1);         // p1
    CHECK_EQ(n.dropped, 1);        // p3
    CHECK_EQ(n.waits, 1);          // the finalize of p1
    CHECK_EQ(n.lazy, 1);           // p4
    CHECK_EQ(n.waiting, 0);
    CHECK(!vk_pool_span(p1.gpu, 256, &s));
    vk_pool_made(&out);            // the helper's, or the copy's first use
    CHECK(vk_pool_bg_idle(10 * SECOND));
    CHECK(gpu_copies(&p4, 0x2000, &out, 0));     // p4 imported at its first use, as with 1
    CHECK(gpu_copies(&p2, 0x3000, &out, 0x1000));
    n = counts();
    CHECK_EQ(n.first - n.first_queued, 1);       // p4
    CHECK_EQ(n.queued, n.helper + n.first_queued + n.dropped);
    CHECK_EQ(n.prepared, 0);   // p2 won the race with the helper. Never walk the pages on first use.
    GfxPool src = pool_new(906, flags, 6), dst = pool_make(907, flags, 7, 0);
    vk_pool_made(&src), vk_pool_made(&dst);
    CHECK(vk_pool_bg_idle(10 * SECOND));
    CHECK_EQ(counts().queued, n.queued + 2);
    CHECK_EQ(counts().prepared, 2);
    CHECK_EQ(counts().helper, n.helper + 2);
    for (size_t i = 0; i < POOL; i += 4096) CHECK_EQ(src.mem[i], 6);
    CHECK(gpu_copies(&src, 0x2000, &dst, 0x1000));
    CHECK(gpu_copies(&dst, 0x1000, &out, 0));
    CHECK_EQ(counts().first, n.first);
    GfxPool buffers = pool_new(908, GPU_ONLY | NVN_MEMORY_POOL_FLAGS_COMPRESSIBLE, 8);   // the game's GPU buffers
    n = counts();
    vk_pool_made(&buffers);
    CHECK(vk_pool_bg_idle(10 * SECOND));
    CHECK_EQ(counts().helper, n.helper + 1);
    CHECK(gpu_copies(&buffers, 0x2000, &out, 0));
    CHECK_EQ(counts().first, n.first);           // imported before a command needed it
    vk_pool_gc(UINT64_MAX);        // the finalized ones freed (their buffers null or the helper's)
    stop(be);
}

// ---- a pool used while the helper imports it: its user waits for that import and uses it whole; imported once.
static void t_busy(Cpu *c) {
    (void)c;
    const GfxBackend *be = start("gfx-vk-pools-busy", 2);
    if (!be) return;
    GfxPool p1 = pool_new(911, VISIBLE, 11), out = pool_new(912, GPU_ONLY, 12);
    vk_pool_test_hold(911);
    vk_pool_made(&p1);
    CHECK(vk_pool_test_held(10 * SECOND));
    VkSpan s = {0};
    CHECK(vk_pool_span(p1.gpu + 0x1000, 4096, &s) && s.buf);   // waits: the hold lets the helper go on
    VkPoolImports n = counts();
    CHECK_EQ(n.helper, 1);
    CHECK_EQ(n.first, 0);          // not imported a second time
    CHECK_EQ(n.waits, 1);
    vk_pool_test_hold(0);
    vk_pool_made(&out);
    CHECK(gpu_copies(&p1, 0x1000, &out, 0x4000));
    CHECK(vk_pool_bg_idle(10 * SECOND));
    n = counts();
    CHECK_EQ(n.helper, 1);
    CHECK_EQ(n.first, 1);          // out, a pool the CPU cannot access, at the copy
    stop(be);
}

// ---- many pools made from several threads at once, each thread using every other pool as soon as it made it and
// finalizing every third, while the helper imports: each live pool is imported once and whole, the counts add up.
enum { THREADS = 8, EACH = 6 };
static GfxPool g_tp[THREADS][EACH];
static int g_tbad[THREADS];
static void maker(void *arg) {
    int t = (int)(intptr_t)arg;
    for (int k = 0; k < EACH; k++) {
        vk_pool_made(&g_tp[t][k]);
        VkSpan s;
        if (k % 2 && !(vk_pool_span(g_tp[t][k].gpu + 64, 64, &s) && s.buf && s.host == g_tp[t][k].mem + 64))
            g_tbad[t]++;
        if (k % 3 == 2) vk_pool_gone(&g_tp[t][k]);
    }
}

static void t_threads(Cpu *c) {
    (void)c;
    const GfxBackend *be = start("gfx-vk-pools-threads", 2);
    if (!be) return;
    int gpu_only = 0;
    for (int t = 0; t < THREADS; t++)
        for (int k = 0; k < EACH; k++) {
            int no_cpu = (t + k) % 4 == 3;
            gpu_only += no_cpu;
            g_tp[t][k] = pool_new(1000 + (uint64_t)(t * EACH + k), no_cpu ? GPU_ONLY : VISIBLE, (uint8_t)(t * EACH + k));
        }
    GfxPool out = pool_new(999, VISIBLE, 99);
    vk_pool_made(&out);
    PlatThread *th[THREADS];
    for (int t = 0; t < THREADS; t++) {
        g_tbad[t] = 0;
        th[t] = plat_thread_start(maker, (void *)(intptr_t)t, 256 << 10, "selftest-pools");
        CHECK(th[t] != NULL);
    }
    for (int t = 0; t < THREADS; t++)
        if (th[t]) plat_thread_join(th[t]);
    CHECK(vk_pool_bg_idle(30 * SECOND));
    for (int t = 0; t < THREADS; t++) CHECK_EQ(g_tbad[t], 0);
    VkPoolImports n = counts();
    CHECK_EQ(n.lazy, (uint64_t)gpu_only);
    CHECK_EQ(n.queued, THREADS * EACH - gpu_only + 1);
    CHECK_EQ(n.queued, n.helper + n.first_queued + n.dropped);
    CHECK_EQ(n.waiting, 0);
    int copied = 0, tried = 0;
    for (int t = 0; t < THREADS; t++)
        for (int k = 0; k < EACH; k++) {
            if (k % 3 == 2) continue;   // finalized
            tried++;
            copied += gpu_copies(&g_tp[t][k], 0x8000, &out, 0x10000);
        }
    CHECK_EQ(copied, tried);
    rt_log("selftest: gfx-vk-pools-threads: %llu pools to the helper, %llu imported by it, %llu at a first use before "
           "it, %llu finalized first, %llu waits (%.2f ms the longest)", (unsigned long long)n.queued,
           (unsigned long long)n.helper, (unsigned long long)n.first_queued, (unsigned long long)n.dropped,
           (unsigned long long)n.waits, n.wait_max_ns / 1e6);
    stop(be);
}

// ---- the back end ended and made again, with the helper busy, held or idle at the end: no helper thread is left,
// and each start counts its own pools.
static int helpers_alive(void) {
    static PlatThreadInfo list[1024];
    int n = plat_threads_list(list, 1024), alive = 0;
    for (int i = 0; i < n; i++) alive += list[i].alive && !strcmp(list[i].name, "vk-pool-import");
    return n < 0 ? -1 : alive;
}

static void t_restart(Cpu *c) {
    (void)c;
    int base = helpers_alive();   // -1 where the system cannot list the threads
    for (int round = 0; round < 3; round++) {
        const GfxBackend *be = start("gfx-vk-pools-restart", 2);
        if (!be) return;
        if (round == 1) vk_pool_test_hold(921);   // the end comes while the helper is held there
        for (int k = 0; k < 4; k++) {
            GfxPool p = pool_new(920 + (uint64_t)k, VISIBLE, (uint8_t)k);
            vk_pool_made(&p);
        }
        if (round == 1) CHECK(vk_pool_test_held(10 * SECOND));
        if (round == 2) CHECK(vk_pool_bg_idle(10 * SECOND));
        VkPoolImports n = counts();
        CHECK_EQ(n.queued, 4);    // this start's only
        if (base >= 0) CHECK_EQ(helpers_alive(), 1);
        stop(be);
        if (base >= 0) CHECK_EQ(helpers_alive(), 0);
        n = counts();             // the start that ended: what it did, read after its end
        CHECK_EQ(n.queued, 4);
        CHECK_EQ(n.queued, n.helper + n.first_queued + n.dropped + n.waiting);
    }
    vk_pool_test_hold(0);
}

// ---- All four policies give the GPU the same bytes, including when an operation needs a direct import.
static void t_same_bytes(Cpu *c) {
    (void)c;
    for (int lazy = 0; lazy <= 3; lazy++) {
        const GfxBackend *be = start("gfx-vk-pools-same-bytes", lazy);
        if (!be) return;
        GfxPool vis = pool_new(931, VISIBLE, 31), gpu = pool_new(932, GPU_ONLY, 32), out = pool_new(933, VISIBLE, 33);
        vk_pool_made(&vis), vk_pool_made(&gpu), vk_pool_made(&out);
        CHECK(gpu_copies(&vis, 0x5000, &out, 0));
        CHECK(gpu_copies(&gpu, 0x6000, &out, 0x1000));
        VkPoolImports n = counts();
        CHECK_EQ(n.lazy, lazy ? 1 : 0);
        CHECK_EQ(n.queued + n.staged, lazy >= 2 ? 2 : 0);
        stop(be);
    }
}


// ---- --vk-mirror-ahead (vk-memory.md#mirror-ahead)
static char g_was_pools[64], g_was_sync[16], g_was_early[8], g_was_ahead[8];

static const GfxBackend *start_policy(const char *name, const char *pools, int lazy, int early, int ahead) {
    snprintf(g_was_pools, sizeof g_was_pools, "%s", cfg_str("vk-pools"));
    snprintf(g_was_sync, sizeof g_was_sync, "%s", cfg_str("vk-mirror-sync"));
    snprintf(g_was_early, sizeof g_was_early, "%d", cfg_bool("vk-mirror-early"));
    snprintf(g_was_ahead, sizeof g_was_ahead, "%d", cfg_bool("vk-mirror-ahead"));
    cfg_set("vk-pools", pools, "self-test"), cfg_set("vk-mirror-sync", "use", "self-test");
    cfg_set("vk-mirror-early", early ? "1" : "0", "self-test");
    cfg_set("vk-mirror-ahead", ahead ? "1" : "0", "self-test");
    return start(name, lazy);
}

static const GfxBackend *start_ahead(const char *name, int lazy, int early, int ahead) {
    return start_policy(name, "mirror", lazy, early, ahead);
}

static void stop_ahead(const GfxBackend *be) {
    stop(be);
    cfg_set("vk-pools", g_was_pools, "self-test"), cfg_set("vk-mirror-sync", g_was_sync, "self-test");
    cfg_set("vk-mirror-early", g_was_early, "self-test"), cfg_set("vk-mirror-ahead", g_was_ahead, "self-test");
}

// 1 when the pools are mirrored (known once the first pool is made); else the test stops here, said why.
static int mirrored(const GfxBackend *be, const char *name) {
    int mode;
    uint64_t a, b, c;
    vk_pool_counts(&mode, &a, &b, &c);
    if (mode == 1) return 1;
    rt_say("selftest: %s skipped: no mirrors here (the host does not track writes, or the pools are not mirrored)", name);
    stop_ahead(be);
    return 0;
}

static uint64_t copied_now(void) {
    int mode;
    uint64_t made, copied, back;
    vk_pool_counts(&mode, &made, &copied, &back);
    return copied;
}
static VkPoolAhead ahead_now(void) {
    VkPoolAhead a;
    vk_pool_ahead_counts(&a);
    return a;
}

static void present_on_replay(void *arg) {   // a present job's start
    (void)arg;
    VkCommandBuffer cb = vk_sync_one_shot_begin();
    VkArena arena = {0};
    vk_pool_present(cb, &arena);
    vk_sync_one_shot_end(cb);
    vk_arena_free(&arena);
}
static void present(void) { vk_sync_on_replay(present_on_replay, NULL); }

// A job as the replay thread runs one: its read of n bytes of `from` recorded (through the mirror if there is one), its
// mirrors brought up to date, the GPU copying what it read into `to` (a pool the CPU cannot access).
typedef struct { const GfxPool *from, *to; uint64_t off, dst, n, job; } JobCtx;   // job 0: one of its own each time
static void job_on_replay(void *arg) {
    const JobCtx *j = arg;
    VkCommandBuffer cb = vk_sync_one_shot_begin();
    vk_pool_job_begin(NULL, j->job);
    VkSpan from = {0}, to = {0};
    CHECK(vk_pool_read(j->from->gpu + j->off, j->n, &from) && vk_pool_span(j->to->gpu + j->dst, j->n, &to));
    VkArena arena = {0};
    vk_pool_sync_used(cb, &arena);
    VkBufferCopy r = {from.off, to.off, j->n};
    vkCmdCopyBuffer(cb, from.buf, to.buf, 1, &r);
    VkMemoryBarrier2 mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, NULL, VK_PIPELINE_STAGE_2_COPY_BIT,
                           VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT};
    VkDependencyInfo di = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO, NULL, 0, 1, &mb};
    vkCmdPipelineBarrier2(cb, &di);
    vk_sync_one_shot_end(cb);
    vk_arena_free(&arena);
}
// 1 when `to` holds the bytes `from` holds now (the CPU's latest writes included).
static int job_reads(const GfxPool *from, uint64_t off, const GfxPool *to, uint64_t dst, uint64_t n) {
    JobCtx j = {from, to, off, dst, n, 0};
    memset(to->mem + dst, 0, n);
    vk_sync_on_replay(job_on_replay, &j);
    return !memcmp(to->mem + dst, from->mem + off, n);
}

// The parts of one job ask once for the pages written in a granule; what is written after that waits for the next job.
static void check_parts(const GfxPool *p, const GfxPool *out) {
    JobCtx j = {p, out, 0x28000, 0x5000, 4096, 1ull << 40};
    memset(p->mem + 0x28000, 0x11, 4096);
    uint64_t before = copied_now();
    vk_sync_on_replay(job_on_replay, &j);
    CHECK_EQ(copied_now() - before, 4096);
    CHECK_EQ(out->mem[0x5000], 0x11);
    memset(p->mem + 0x28000, 0x22, 4096), memset(p->mem + 0x18000, 0x33, 4096);
    vk_sync_on_replay(job_on_replay, &j);                  // a second part: the granule is not asked again
    CHECK_EQ(copied_now() - before, 4096);
    CHECK_EQ(out->mem[0x5000], 0x11);
    j.off = 0x18000;
    vk_sync_on_replay(job_on_replay, &j);                  // a granule new to the job is
    CHECK_EQ(copied_now() - before, 8192);
    CHECK_EQ(out->mem[0x5000], 0x33);
    j.off = 0x28000, j.job++;
    vk_sync_on_replay(job_on_replay, &j);                  // the next job finds the write: its page's bit was kept
    CHECK_EQ(copied_now() - before, 12288);
    CHECK_EQ(out->mem[0x5000], 0x22);
}

// A mirror can skip a second lookup only within the granules already registered for this job.
// doc: docs/dev/reference/vk-memory.md#mirror-refresh
static void read_reuse_on_replay(void *arg) {
    const GfxPool *p = arg;
    VkSpan first, again, direct;
    for (int pass = 0; pass < 2; pass++) {
        VkCommandBuffer cb = vk_sync_one_shot_begin();
        CHECK(vk_pool_job_begin(NULL, 0));
        uint64_t before = vk_pool_read_reuses();
        CHECK(vk_pool_span(p->gpu, 16, &direct));
        CHECK(vk_pool_read(p->gpu + 32, 16, &first));
        CHECK(first.buf != direct.buf);
        CHECK_EQ(vk_pool_read_reuses(), before);   // first read must mark the job
        CHECK(vk_pool_read(p->gpu + 8, 8, &again));
        CHECK_EQ(vk_pool_read_reuses(), before + 1);
        CHECK(again.buf == first.buf && again.host == p->mem + 8);
        CHECK_EQ(again.off, direct.off + 8);
        CHECK_EQ(again.avail, POOL - 8);
        CHECK(vk_pool_read(p->gpu + 65532, 16, &again));   // starts here, reaches another granule
        CHECK_EQ(vk_pool_read_reuses(), before + 1);
        CHECK(vk_pool_read(p->gpu + 65532, 0, &again));    // size 0 asks for all remaining bytes
        CHECK_EQ(vk_pool_read_reuses(), before + 1);
        CHECK(vk_pool_can_submit());
        if (pass) {
            vk_pool_wrote(p->gpu + 24, 4);
            CHECK(vk_pool_can_submit());   // a write in place does not keep the job whole
            CHECK(vk_pool_read(p->gpu + 8, 8, &again));
            CHECK(again.buf == direct.buf);   // same granule, no longer safe in the mirror
            CHECK_EQ(vk_pool_read_reuses(), before + 1);
            CHECK(vk_pool_read(p->gpu + 65536, 8, &again));
            CHECK(again.buf == first.buf);
        }
        VkArena arena = {0};
        vk_pool_sync_used(cb, &arena);
        vk_sync_one_shot_end(cb);
        vk_arena_free(&arena);
    }
}

// The mirror is made and filled at a present, and the first job that reads the pool copies none of it. A pool of zeros
// gets none until the CPU writes it. Rewriting pages after the fill: a job draws them as written.
static void t_ahead_first(Cpu *c) {
    (void)c;
    const char *name = "gfx-vk-pools-ahead-first";
    const GfxBackend *be = start_ahead(name, 1, 0, 1);
    if (!be) return;
    GfxPool p1 = pool_new(951, VISIBLE, 1), blank = pool_make(952, VISIBLE, 0, 0), out = pool_new(953, GPU_ONLY, 3);   // blank: zeros
    vk_pool_made(&p1), vk_pool_made(&blank), vk_pool_made(&out);
    if (!mirrored(be, name)) return;
    present();
    VkPoolAhead a = ahead_now();
    CHECK_EQ(a.presents, 1);
    CHECK_EQ(a.made, 1);               // p1 only: blank was never written, out is the GPU's
    CHECK_EQ(a.copied, POOL);
    CHECK_EQ(a.unread, POOL);
    uint64_t before = copied_now();
    CHECK(job_reads(&p1, 0x1000, &out, 0, 4096));
    CHECK_EQ(copied_now() - before, 0);   // the first job copied nothing of the pool
    a = ahead_now();
    CHECK_EQ(a.used, 1);
    CHECK_EQ(a.unread, 0);
    CHECK_EQ(a.tail, 0);
    CHECK_EQ(vk_pool_mirrors_early(), 0);
    // Two textures covering the same page. One checks before the mirror reset, the other only afterwards.
    uint64_t first = 0, second = 0;
    CHECK(!vk_pool_texture_clean(p1.mem, 65536, p1.serial, &first));
    CHECK(vk_pool_texture_clean(p1.mem, 65536, p1.serial, &first));
    CHECK(!vk_pool_texture_clean(p1.mem + 1, 65536, p1.serial, &second));
    // The CPU rewrites two pages after the fill and before the draws that read them: both are drawn as written, each
    // job copies just its page, and a page nobody wrote is not copied.
    memset(p1.mem + 0x8000, 0xA5, 4096), memset(p1.mem + 0x24000, 0x5A, 4096);
    CHECK(!vk_pool_texture_clean(p1.mem, 65536, p1.serial, &first));
    before = copied_now();
    CHECK(job_reads(&p1, 0x8000, &out, 0x1000, 4096));
    CHECK_EQ(copied_now() - before, 4096);
    CHECK(!vk_pool_texture_clean(p1.mem + 1, 65536, p1.serial, &second));
    CHECK(vk_pool_texture_clean(p1.mem + 1, 65536, p1.serial, &second));
    CHECK(!vk_pool_texture_clean(p1.mem, 65536, p1.serial + 1, &first));
    CHECK(job_reads(&p1, 0x24000, &out, 0x2000, 4096));
    CHECK_EQ(copied_now() - before, 8192);
    CHECK(job_reads(&p1, 0x10000, &out, 0x3000, 4096));
    CHECK_EQ(copied_now() - before, 8192);
    // GPU stores do not set CPU write bits. Only the covered granule loses the shortcut.
    CHECK(vk_pool_texture_clean(p1.mem + 1, 65536, p1.serial, &second));
    vk_pool_wrote(p1.gpu + 65536, 4);
    CHECK(!vk_pool_texture_clean(p1.mem + 1, 65536, p1.serial, &second));
    CHECK(!vk_pool_texture_clean(p1.mem, 65536, p1.serial, &first));
    CHECK(vk_pool_texture_clean(p1.mem, 65536, p1.serial, &first));
    // blank: looked at again some presents later, and mirrored once written
    for (int i = 0; i < 40; i++) present();
    CHECK_EQ(ahead_now().made, 1);
    memset(blank.mem + 0x10000, 0x77, 4096);
    for (int i = 0; i < 40; i++) present();
    CHECK_EQ(ahead_now().made, 2);
    before = copied_now();
    CHECK(job_reads(&blank, 0x10000, &out, 0x4000, 4096));
    CHECK_EQ(copied_now() - before, 0);
    vk_sync_on_replay(read_reuse_on_replay, &blank);
    check_parts(&blank, &out);
    stop_ahead(be);
}

// A present copies at most its budget: a pool bigger than that takes several presents; a job that reads it before its
// last slice copies the rest whole, and sees a rewrite made in the slices done and in the rest.
static void check_ahead_budget(int lazy) {
    const char *name = "gfx-vk-pools-ahead-budget";
    const GfxBackend *be = start_ahead(name, lazy, lazy == 3, 1);
    if (!be) return;
    GfxPool p1 = pool_new(955, VISIBLE, 1), p2 = pool_new(956, VISIBLE, 2), out = pool_new(957, GPU_ONLY, 3);
    vk_pool_made(&p1), vk_pool_made(&p2), vk_pool_made(&out);
    if (!mirrored(be, name)) return;
    enum { SLICE = 64 << 10 };
    vk_pool_test_ahead_budget(SLICE);
    for (int i = 1; i <= 5; i++) {   // p1 in four presents, p2's first slice in the fifth
        uint64_t before = copied_now();
        present();
        CHECK_EQ(copied_now() - before, SLICE);
        CHECK_EQ(ahead_now().made, i < 5 ? 1 : 2);
    }
    CHECK_EQ(ahead_now().copied, 5 * SLICE);
    memset(p2.mem + 0x1000, 0xC3, 4096);    // in the slice copied
    memset(p2.mem + 0x3C000, 0xD4, 4096);   // in the rest
    uint64_t before = copied_now();
    CHECK(job_reads(&p2, 0x3C000, &out, 0, 4096));
    CHECK_EQ(copied_now() - before, POOL - SLICE);   // the rest, whole, this once
    CHECK_EQ(ahead_now().tail, POOL - SLICE);
    before = copied_now();
    CHECK(job_reads(&p2, 0x1000, &out, 0x1000, 4096));
    CHECK_EQ(copied_now() - before, 4096);           // the slice's rewrite: its page
    before = copied_now();
    present(), present();
    CHECK_EQ(copied_now() - before, 0);              // p2 is whole: nothing more to do, p1 neither
    CHECK(job_reads(&p1, 0x20000, &out, 0x2000, 4096));
    CHECK_EQ(counts().staged, lazy == 3 ? 2 : 0);
    CHECK_EQ(counts().promoted, 0);
    CHECK_EQ(counts().queued, 0);
    stop_ahead(be);
}

static void t_ahead_budget(Cpu *c) {
    (void)c;
    check_ahead_budget(1);
    check_ahead_budget(3);
}

// A pool finalized before its turn gets nothing; one finalized after its fill (or in the middle of it) is freed with
// the buffers' collection, its unread bytes given back, and the next presents and jobs go on.
static void t_ahead_freed(Cpu *c) {
    (void)c;
    const char *name = "gfx-vk-pools-ahead-freed";
    const GfxBackend *be = start_ahead(name, 1, 0, 1);
    if (!be) return;
    GfxPool p1 = pool_new(960, VISIBLE, 1), p2 = pool_new(961, VISIBLE, 2), p3 = pool_new(962, VISIBLE, 3);
    GfxPool p4 = pool_new(963, VISIBLE, 4), out = pool_new(964, GPU_ONLY, 5);
    vk_pool_made(&p1), vk_pool_made(&p2), vk_pool_made(&p3), vk_pool_made(&out);
    if (!mirrored(be, name)) return;
    vk_pool_gone(&p1);                        // before its turn
    present();
    CHECK_EQ(ahead_now().made, 2);            // p2 and p3
    CHECK_EQ(ahead_now().unread, 2 * POOL);
    vk_pool_gone(&p2);                        // after its fill, unread
    present();
    vk_pool_gc(UINT64_MAX);
    CHECK_EQ(ahead_now().unread, POOL);       // p3's
    CHECK(job_reads(&p3, 0x3000, &out, 0, 4096));
    CHECK_EQ(ahead_now().unread, 0);
    vk_pool_test_ahead_budget(64 << 10);      // in the middle of its fill
    vk_pool_made(&p4);
    uint64_t before = copied_now();
    present();
    CHECK_EQ(copied_now() - before, 64 << 10);
    CHECK_EQ(ahead_now().unread, POOL);
    vk_pool_gone(&p4);
    before = copied_now();
    present(), present();
    CHECK_EQ(copied_now() - before, 0);       // no slice for a finalized pool
    vk_pool_gc(UINT64_MAX);
    CHECK_EQ(ahead_now().unread, 0);
    CHECK(job_reads(&p3, 0x4000, &out, 0x1000, 4096));
    stop_ahead(be);
}

// Early and ahead together: a pool made ahead is found by the early path (no mirror of its own made, nothing copied
// by the job); a pool made after the last present is made by the early path and copied whole in the job.
static void t_ahead_early(Cpu *c) {
    (void)c;
    const char *name = "gfx-vk-pools-ahead-early";
    const GfxBackend *be = start_ahead(name, 1, 1, 1);
    if (!be) return;
    GfxPool p1 = pool_new(965, VISIBLE, 1), p2 = pool_new(966, VISIBLE, 2), out = pool_new(967, GPU_ONLY, 3);
    vk_pool_made(&p1), vk_pool_made(&out);
    if (!mirrored(be, name)) return;
    present();
    vk_pool_made(&p2);
    uint64_t before = copied_now();
    CHECK(job_reads(&p1, 0x1000, &out, 0, 4096));
    CHECK_EQ(copied_now() - before, 0);
    CHECK_EQ(vk_pool_mirrors_early(), 0);
    CHECK(job_reads(&p2, 0x2000, &out, 0x1000, 4096));
    CHECK_EQ(copied_now() - before, POOL);
    CHECK_EQ(vk_pool_mirrors_early(), 1);
    CHECK_EQ(ahead_now().made, 1);
    stop_ahead(be);
}

// With the helper (--vk-pools-lazy 2): a pool it has not imported is passed by, never imported at a present and never
// waited for (the present is held: the helper has work); once imported it is made at the next one.
static void t_ahead_lazy(Cpu *c) {
    (void)c;
    const char *name = "gfx-vk-pools-ahead-lazy";
    const GfxBackend *be = start_ahead(name, 2, 0, 1);
    if (!be) return;
    GfxPool p1 = pool_new(970, VISIBLE, 1), p2 = pool_new(971, VISIBLE, 2), out = pool_new(972, GPU_ONLY, 3);
    vk_pool_test_hold(970);
    vk_pool_made(&p1);
    CHECK(vk_pool_test_held(10 * SECOND));    // p1 is being imported, p2 will wait behind it
    vk_pool_made(&p2), vk_pool_made(&out);
    if (!mirrored(be, name)) {
        vk_pool_test_hold(0);
        return;
    }
    present();
    CHECK_EQ(ahead_now().made, 0);
    CHECK_EQ(ahead_now().held, 1);
    CHECK_EQ(counts().first, 0);              // nothing imported by the present
    vk_pool_test_hold(0);
    CHECK(vk_pool_bg_idle(10 * SECOND));
    present();
    CHECK_EQ(ahead_now().made, 2);
    uint64_t before = copied_now();
    CHECK(job_reads(&p2, 0x1000, &out, 0, 4096));
    CHECK_EQ(copied_now() - before, 0);
    stop_ahead(be);
}

// While the helper has a pool to import a present does nothing (each write-bit reset would wait for the driver's
// import): no first slice, no next slice of a pool begun. A job that reads the pool begun meanwhile copies the rest
// whole and sees the CPU's writes in it; once the helper is idle the presents go on.
static void t_ahead_held(Cpu *c) {
    (void)c;
    const char *name = "gfx-vk-pools-ahead-held";
    const GfxBackend *be = start_ahead(name, 2, 0, 1);
    if (!be) return;
    GfxPool p1 = pool_new(980, VISIBLE, 1), p2 = pool_new(981, VISIBLE, 2), out = pool_new(982, GPU_ONLY, 3);
    vk_pool_made(&p1), vk_pool_made(&out);
    if (!mirrored(be, name)) return;
    CHECK(vk_pool_bg_idle(10 * SECOND));      // p1 imported by the helper
    enum { SLICE = 64 << 10 };
    vk_pool_test_ahead_budget(SLICE);
    uint64_t before = copied_now();
    present();                                // p1's first slice
    CHECK_EQ(copied_now() - before, SLICE);
    vk_pool_test_hold(981);
    vk_pool_made(&p2);
    CHECK(vk_pool_test_held(10 * SECOND));    // the helper is importing p2
    before = copied_now();
    present(), present();
    CHECK_EQ(copied_now() - before, 0);       // neither p1's next slice nor anything else
    VkPoolAhead a = ahead_now();
    CHECK_EQ(a.presents, 3);
    CHECK_EQ(a.held, 2);
    CHECK_EQ(a.made, 1);
    memset(p1.mem + 0x30000, 0xE6, 4096);     // in the rest, not copied yet
    before = copied_now();
    CHECK(job_reads(&p1, 0x30000, &out, 0, 4096));
    CHECK_EQ(copied_now() - before, POOL - SLICE);   // the rest, whole, by the job
    vk_pool_test_hold(0);
    CHECK(vk_pool_bg_idle(10 * SECOND));
    before = copied_now();
    present();
    CHECK_EQ(copied_now() - before, SLICE);   // p2's first slice: the presents go on
    a = ahead_now();
    CHECK_EQ(a.made, 2);
    CHECK_EQ(a.held, 2);
    stop_ahead(be);
}

// Off (the default): a present does nothing, and the first job that reads a pool makes and copies it as before.
static void t_ahead_off(Cpu *c) {
    (void)c;
    const char *name = "gfx-vk-pools-ahead-off";
    const GfxBackend *be = start_ahead(name, 1, 0, 0);
    if (!be) return;
    GfxPool p1 = pool_new(975, VISIBLE, 1), out = pool_new(976, GPU_ONLY, 3);
    vk_pool_made(&p1), vk_pool_made(&out);
    if (!mirrored(be, name)) return;
    present(), present();
    VkPoolAhead a = ahead_now();
    CHECK_EQ(a.presents + a.made + a.copied + a.unread, 0);
    uint64_t before = copied_now();
    CHECK(job_reads(&p1, 0x1000, &out, 0, 4096));
    CHECK_EQ(copied_now() - before, POOL);    // the first read makes the mirror and copies it whole, as before
    CHECK_EQ(vk_pool_mirrors_early(), 0);
    stop_ahead(be);
}

// doc: docs/dev/reference/vk-memory.md#mirror-refresh
static void t_lazy_fill(Cpu *c) {
    (void)c;
    const char *name = "gfx-vk-pools-lazy-fill";
    const GfxBackend *be = start_ahead(name, 1, 1, 0);
    if (!be) return;
    cfg_set("vk-mirror-sync", "lazy", "self-test");
    GfxPool src = pool_new(981, VISIBLE, 1), dst = pool_new(982, GPU_ONLY, 2);
    vk_pool_made(&src), vk_pool_made(&dst);
    if (!mirrored(be, name)) return;
    uint64_t before = copied_now();
    CHECK(job_reads(&src, 0, &dst, 0, 4096));
    CHECK_EQ(copied_now() - before, 65536);
    // The next job reads a changed page and crosses into a granule never read before.
    memset(src.mem + 61440, 0xcd, 8192);
    before = copied_now();
    CHECK(job_reads(&src, 61440, &dst, 0, 8192));
    CHECK_EQ(copied_now() - before, 4096 + 65536);
    CHECK(job_reads(&src, 65536, &dst, 0, 65536));
    before = copied_now();
    CHECK(job_reads(&src, 65536, &dst, 0, 65536));
    CHECK_EQ(copied_now(), before);
    CHECK(job_reads(&src, POOL - 4096, &dst, 0, 4096));
    CHECK_EQ(copied_now() - before, 65536);
    stop_ahead(be);
}

// doc: docs/dev/reference/vk-memory.md#mirrors
static void t_direct(Cpu *c) {
    (void)c;
    const char *name = "gfx-vk-pools-direct";
    for (int pass = 0; pass < 8; pass++) {
        int force = pass & 1, ahead = (pass >> 1) & 1, staged = pass >> 2;
        const GfxBackend *be = start_policy(name, force ? "mirror" : "auto", staged ? 3 : 0, 1, ahead);
        if (!be) return;
        GfxPool src = pool_new(981, NVN_MEMORY_POOL_FLAGS_CPU_CACHED | NVN_MEMORY_POOL_FLAGS_GPU_UNCACHED, 1);
        GfxPool cached = pool_new(982, VISIBLE, 2), dst = pool_new(983, GPU_ONLY, 3);
        vk_pool_made(&src), vk_pool_made(&dst);
        if (!mirrored(be, name)) continue;
        CHECK(vk_pool_bg_idle(10 * SECOND));
        CHECK_EQ(counts().queued, staged && !force);
        CHECK_EQ(counts().staged, staged && force);
        uint64_t before = copied_now();
        if (ahead) {
            present();
            CHECK_EQ(ahead_now().made, force);
        }
        CHECK(job_reads(&src, 4096, &dst, 0, 16));
        CHECK_EQ(copied_now() - before, force ? POOL : 0);
        src.mem[4096] ^= 0x55;
        CHECK(job_reads(&src, 4096, &dst, 0, 16));
        if (!force) CHECK_EQ(copied_now(), before);
        before = copied_now();
        vk_pool_made(&cached);
        if (ahead) {
            present();
            CHECK_EQ(ahead_now().made, force + 1);
        }
        CHECK(job_reads(&cached, 4096, &dst, 0, 16));
        CHECK_EQ(copied_now() - before, POOL);
        CHECK_EQ(counts().promoted, 0);
        stop_ahead(be);
    }
}

// A range touching a GPU store must use the import, even on the very first read. A disjoint range can
// still request a mirror later. doc: docs/dev/reference/vk-memory.md#mirrors
static void t_written_first(Cpu *c) {
    (void)c;
    const char *name = "gfx-vk-pools-written-first";
    for (int early = 0; early <= 1; early++) {
        const GfxBackend *be = start_ahead(name, 0, early, 0);
        if (!be) return;
        GfxPool src = pool_new(984, GPU_ONLY, 4), dst = pool_new(985, GPU_ONLY, 5);
        vk_pool_made(&src), vk_pool_made(&dst);
        if (!mirrored(be, name)) return;
        uint64_t before = copied_now();
        vk_pool_wrote(src.gpu + 65536, 4);
        CHECK(job_reads(&src, 65532, &dst, 0, 8));
        CHECK(job_reads(&src, 65540, &dst, 0, 16));
        CHECK_EQ(vk_pool_mirrors_early(), 0);
        CHECK_EQ(copied_now(), before);
        CHECK(job_reads(&src, 0, &dst, 0, 16));
        CHECK_EQ(vk_pool_mirrors_early(), early);
        CHECK_EQ(copied_now() - before, POOL);
        src.mem[65536] ^= 0x55;
        CHECK(job_reads(&src, 65536, &dst, 0, 16));
        CHECK_EQ(copied_now() - before, POOL);
        stop_ahead(be);
    }
}

// A mirror can be filled and updated without importing either read-only pool. A later direct access
// registers only that pool. doc: docs/dev/reference/vk-memory.md#staging-mirrors
static void t_staged(Cpu *c) {
    (void)c;
    const char *name = "gfx-vk-pools-staged";
    const GfxBackend *be = start_policy(name, "mirror", 3, 1, 0);
    if (!be) return;
    GfxPool p = pool_new(995, VISIBLE, 1), other = pool_new(996, VISIBLE, 2), dst = pool_new(997, GPU_ONLY, 3);
    vk_pool_made(&p), vk_pool_made(&other), vk_pool_made(&dst);
    if (!mirrored(be, name)) return;
    CHECK_EQ(counts().staged, 2);
    CHECK(job_reads(&p, 0, &dst, 0, POOL));
    p.mem[4097] ^= 0x55;
    p.mem[190037] ^= 0xaa;
    CHECK(job_reads(&p, 0, &dst, 0, POOL));
    CHECK(job_reads(&other, 65532, &dst, 16, 16));
    CHECK_EQ(counts().promoted, 0);
    VkSpan span = {0};
    CHECK(vk_pool_span(p.gpu, 256, &span) && span.buf && span.host == p.mem);
    CHECK_EQ(counts().promoted, 1);
    vk_pool_wrote(p.gpu, 256);
    p.mem[0] ^= 0xff;
    CHECK(job_reads(&p, 0, &dst, 0, 256));
    p.mem[190038] ^= 0x55;
    CHECK(job_reads(&p, 190036, &dst, 0, 8));
    CHECK_EQ(counts().promoted, 1);
    stop_ahead(be);
}

// ---- gfx-vk-pools-read-cache: a repeated read of a mirror range in one recording (vk_pool_reads.h), no GPU
static void t_read_cache(Cpu *c) {
    (void)c;
    static VkReadCache cache;
    memset(&cache, 0, sizeof cache);
    static uint8_t pool[1 << 20];
    const VkBuffer mirror = (VkBuffer)(uintptr_t)0x1234;
    uint8_t *host = pool + 0x30000;
    // the pool's mirror range [0x20000, 0x40000) marked by a read in this recording
    *vk_read_slot(&cache, host) = (VkReadSpan){cache.epoch, (uintptr_t)pool, sizeof pool, 0x20000, 0x40000, mirror};
    VkSpan out = {0};
    CHECK(vk_reads_hit(&cache, host, 0x100, 0x80, &out));
    CHECK(out.buf == mirror && out.off == 0x30000 && out.host == host && out.avail == 0x100);   // the run asked
    // a size that ends at the marked range's end: a hit, the run the pool's bytes up to the run asked
    CHECK(vk_reads_hit(&cache, host, 1 << 20, 0x10000, &out) && out.avail == sizeof pool - 0x30000);
    // a size past the marked range, or 0 (the whole run): not a hit (the caller marks those bytes)
    CHECK(!vk_reads_hit(&cache, host, 1 << 20, 0x10001, &out));
    CHECK(!vk_reads_hit(&cache, host, 1 << 20, 0, &out));
    // an address before the marked range, at its end, and one outside the pool (the offset wraps): not a hit
    uint8_t *before = pool + 0x1f000, *after = pool + 0x40000;
    static uint8_t elsewhere[16];
    *vk_read_slot(&cache, before) = (VkReadSpan){cache.epoch, (uintptr_t)pool, sizeof pool, 0x20000, 0x40000, mirror};
    CHECK(!vk_reads_hit(&cache, before, 0x100, 0x80, &out));
    *vk_read_slot(&cache, after) = (VkReadSpan){cache.epoch, (uintptr_t)pool, sizeof pool, 0x20000, 0x40000, mirror};
    CHECK(!vk_reads_hit(&cache, after, 0x100, 0x80, &out));
    *vk_read_slot(&cache, elsewhere) = (VkReadSpan){cache.epoch, (uintptr_t)pool, sizeof pool, 0, sizeof pool, mirror};
    CHECK(!vk_reads_hit(&cache, elsewhere, 1, 1, &out));
    // a pool change (or a new recording) moves the epoch: an entry made before it misses
    *vk_read_slot(&cache, host) = (VkReadSpan){cache.epoch, (uintptr_t)pool, sizeof pool, 0x20000, 0x40000, mirror};
    vk_reads_changed(&cache);
    CHECK(!vk_reads_hit(&cache, host, 0x100, 0x80, &out));
    CHECK_EQ(cache.hits, 2u);
    CHECK_EQ(cache.requests, 8u);
    CHECK(out.buf == mirror && out.off == 0x30000);   // a miss leaves out as it was
}

// ---- a new image's bytes all zero (it is cleared, not uploaded): any one byte set, in the vector part or the tail,
// makes it an upload (vk-formats.md#virtual-textures)
static void t_zero_source(Cpu *c) {
    (void)c;
    enum { N = 0x1000 + 77 };
    uint8_t *mem = plat_mem_alloc(POOL);
    CHECK(mem != NULL);
    if (!mem) return;
    g_mem[g_nmem++] = (Mem){mem, mem, POOL, POOL};
    gfx_host_set(&HOST);
    uint64_t gpu = (uint64_t)(uintptr_t)mem + 3;   // not aligned
    CHECK(vk_tex_source(gpu, N, 1).zero);
    CHECK(!vk_tex_source(gpu, N, 0).zero);
    static const int AT[] = {0, 1, 255, 256, 0x800, 0xfff, 0x1000, N - 1};
    for (size_t i = 0; i < sizeof AT / sizeof *AT; i++) {
        mem[3 + AT[i]] = 0x80;
        CHECK(!vk_tex_source(gpu, N, 1).zero);
        mem[3 + AT[i]] = 0;
    }
    mem[2] = mem[3 + N] = 1;                       // its neighbours are not its own
    CHECK(vk_tex_source(gpu, N, 1).zero);
    gfx_host_set(NULL);
    pools_free();
}

// ---- memory nobody wrote is known to be zero without reading it; the CPU's write, a GPU store and a mirror's reset of
// the tracking each end that, also for a later pool in the same memory (vk-formats.md#virtual-textures)
static void t_never_written(Cpu *c) {
    (void)c;
    const char *name = "gfx-vk-never-written";
    const GfxBackend *be = start_ahead(name, 2, 1, 0);
    if (!be) return;
    GfxPool a = pool_make(991, GPU_ONLY, 0, 0), b = pool_make(992, VISIBLE, 0, 0), dst = pool_new(993, GPU_ONLY, 5);
    vk_pool_made(&a), vk_pool_made(&b), vk_pool_made(&dst);
    if (!mirrored(be, name)) return;
    // (an import marks its pages written, so with vk-pools-lazy 0 the answer is always "not known")
    CHECK(vk_pool_never_written(a.mem, POOL));
    CHECK(vk_tex_source(a.gpu, POOL, 1).zero);
    a.mem[4096 + 7] = 1;
    CHECK(!vk_pool_never_written(a.mem, POOL));
    CHECK(!vk_pool_never_written(a.mem + 8191, 1));
    CHECK(vk_pool_never_written(a.mem + 8192, POOL - 8192));
    CHECK(!vk_tex_source(a.gpu, POOL, 1).zero);
    vk_pool_wrote(a.gpu + 2 * 65536, 4);
    CHECK(!vk_pool_never_written(a.mem + 2 * 65536 + 4096, 4096));
    CHECK(vk_pool_never_written(a.mem + 3 * 65536, 65536));
    b.mem[65536] = 1;
    CHECK(job_reads(&b, 65536, &dst, 0, 16));   // the mirror takes the write and resets the tracking
    CHECK(!vk_pool_never_written(b.mem + 65536, 65536));
    vk_pool_gone(&a), vk_pool_gc(UINT64_MAX);
    a.serial = 994, vk_pool_made(&a);
    CHECK(!vk_pool_never_written(a.mem + 2 * 65536, 65536));
    stop_ahead(be);
}

const SelfTest st_vk_pools[] = {
    {"gfx-vk-never-written", NULL, t_never_written},
    {"gfx-vk-zero-source", NULL, t_zero_source},
    {"gfx-vk-pools-read-cache", NULL, t_read_cache},
    {"gfx-vk-pools-staged", NULL, t_staged},
    {"gfx-vk-pools-written-first", NULL, t_written_first},
    {"gfx-vk-pools-direct", NULL, t_direct},
    {"gfx-vk-pools-lazy-fill", NULL, t_lazy_fill},
    {"gfx-vk-pools-queue", NULL, t_queue},
    {"gfx-vk-pools-busy", NULL, t_busy},
    {"gfx-vk-pools-threads", NULL, t_threads},
    {"gfx-vk-pools-restart", NULL, t_restart},
    {"gfx-vk-pools-same-bytes", NULL, t_same_bytes},
    {"gfx-vk-pools-ahead-first", NULL, t_ahead_first},
    {"gfx-vk-pools-ahead-budget", NULL, t_ahead_budget},
    {"gfx-vk-pools-ahead-freed", NULL, t_ahead_freed},
    {"gfx-vk-pools-ahead-early", NULL, t_ahead_early},
    {"gfx-vk-pools-ahead-lazy", NULL, t_ahead_lazy},
    {"gfx-vk-pools-ahead-held", NULL, t_ahead_held},
    {"gfx-vk-pools-ahead-off", NULL, t_ahead_off},
    {NULL, NULL, NULL},
};
