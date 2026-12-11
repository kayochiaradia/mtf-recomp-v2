// The pools' imports that are not made when the pool is (--vk-pools-lazy, vk_pool.c and vk_pool_import.c), without
// the game: pools of the test's own memory given to a running back end, with a host whose GPU addresses are the host's
// (as a CPU-visible pool's are in the game). The helper's place in an import is made certain by a hold (the helper
// stops after it claimed a given pool until a thread waits for it), never by a sleep.
// doc: docs/dev/reference/vk-memory.md#lazy-import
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

// A pool of POOL bytes at the import alignment (the import takes whole aligned pages), filled with seed's bytes.
static GfxPool pool_new(uint64_t serial, uint32_t flags, uint8_t seed) {
    uint64_t align = g_vk.caps.import_align > 65536 ? g_vk.caps.import_align : 65536;
    Mem *m = &g_mem[g_nmem++];
    m->raw_n = POOL + align, m->raw = plat_mem_alloc(m->raw_n);
    if (!m->raw) rt_fatal("selftest: no host memory for a pool");
    m->at = (uint8_t *)(((uintptr_t)m->raw + align - 1) & ~(uintptr_t)(align - 1)), m->n = POOL;
    for (size_t i = 0; i < POOL; i++) m->at[i] = (uint8_t)(i * 131 + seed);
    return (GfxPool){serial, (uint64_t)(uintptr_t)m->at, POOL, m->at, flags};
}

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
    GfxPool p1 = pool_new(901, VISIBLE, 1), p2 = pool_new(902, VISIBLE, 2), p3 = pool_new(903, VISIBLE, 3);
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

// ---- 0, 1 and 2 give the GPU the same bytes: a copy from a pool the CPU can access and from one it cannot.
static void t_same_bytes(Cpu *c) {
    (void)c;
    for (int lazy = 0; lazy < 3; lazy++) {
        const GfxBackend *be = start("gfx-vk-pools-same-bytes", lazy);
        if (!be) return;
        GfxPool vis = pool_new(931, VISIBLE, 31), gpu = pool_new(932, GPU_ONLY, 32), out = pool_new(933, VISIBLE, 33);
        vk_pool_made(&vis), vk_pool_made(&gpu), vk_pool_made(&out);
        CHECK(gpu_copies(&vis, 0x5000, &out, 0));
        CHECK(gpu_copies(&gpu, 0x6000, &out, 0x1000));
        VkPoolImports n = counts();
        CHECK_EQ(n.lazy, lazy ? 1 : 0);
        CHECK_EQ(n.queued, lazy == 2 ? 2 : 0);
        stop(be);
    }
}

const SelfTest st_vk_pools[] = {
    {"gfx-vk-pools-queue", NULL, t_queue},
    {"gfx-vk-pools-busy", NULL, t_busy},
    {"gfx-vk-pools-threads", NULL, t_threads},
    {"gfx-vk-pools-restart", NULL, t_restart},
    {"gfx-vk-pools-same-bytes", NULL, t_same_bytes},
    {NULL, NULL, NULL},
};
