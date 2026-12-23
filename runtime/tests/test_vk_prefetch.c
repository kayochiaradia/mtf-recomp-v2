// Textures prepared ahead of their first draw (--vk-tex-prefetch 1, vk_tex_prefetch.c), without the game: textures of
// the test's own memory registered with a running back end whose GPU addresses are the host's (as a CPU-visible pool's
// are in the game). Every picture is compared byte for byte with the same bytes at another address that is only
// described, never registered: the first-use path, as without the option. A helper's place is made certain by a hold
// (it stops before it publishes a given texture until a thread waits for that texture), never by a sleep; the replay
// thread's part runs in the test's own empty submissions and presents.
// doc: docs/dev/reference/vk-formats.md#prepared-ahead
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "nvn/gfx_backend.h"
#include "nvn/nvn.h"
#include "nvn/nvn_ids.h"
#include "nvn/nvn_obj.h"
#include "platform/platform.h"
#include "selftest.h"
#include "vk/vk_backend.h"
#include "vk/vk_int.h"
#include "vk/vk_target_ahead.h"
#include "vk/vk_tex_prefetch.h"

enum { NMEM = 16, POOL = 8 << 20, SLOT = 512 << 10, NVIEW = 64 };   // 16 slots a pool
static const uint64_t SECOND = 1000000000ull;

// ---- the host: the tests' memory, its GPU addresses its host addresses; the views the test described
typedef struct { uint8_t *at, *raw; size_t n, raw_n; } Mem;
static Mem g_mem[NMEM];
static int g_nmem;
static NvnTexView g_views[NVIEW];

// Virtual slots have physical pages in reverse order. One has a hole in its middle, one at its start.
static uint64_t paged;
static uint64_t virtual_bytes(uint64_t gpu) {
    if (!paged || gpu < paged || gpu - paged >= POOL) return 0;
    return SLOT - (gpu - paged) % SLOT;
}

static uint8_t *host_of(uint64_t gpu, uint64_t *avail) {
    if (virtual_bytes(gpu)) {
        uint64_t slot = (gpu - paged) / SLOT, offset = (gpu - paged) % SLOT;
        uint64_t page = offset / NVN_SPARSE_PAGE, within = offset % NVN_SPARSE_PAGE;
        if ((slot == 1 && page == 2) || (slot == 2 && !page)) {
            if (avail) *avail = 0;
            return NULL;
        }
        if (avail) *avail = NVN_SPARSE_PAGE - within;
        return (uint8_t *)(uintptr_t)(paged + (slot + 1) * SLOT - (page + 1) * NVN_SPARSE_PAGE + within);
    }
    for (int i = 0; i < g_nmem; i++)
        if (gpu >= (uint64_t)(uintptr_t)g_mem[i].at && gpu < (uint64_t)(uintptr_t)g_mem[i].at + g_mem[i].n) {
            if (avail) *avail = (uint64_t)(uintptr_t)g_mem[i].at + g_mem[i].n - gpu;
            return (uint8_t *)(uintptr_t)gpu;
        }
    if (avail) *avail = 0;
    return NULL;
}
static const NvnTexView *view_of(uint32_t id) { return id < NVIEW && g_views[id].gpu ? &g_views[id] : NULL; }
static const uint8_t *no_sampler(uint32_t id) { return (void)id, NULL; }
static const GfxShader *no_shader(uint64_t id) { return (void)id, NULL; }
static const GfxHost HOST = {host_of, view_of, no_sampler, no_shader, plat_now_ns, virtual_bytes};

static const uint32_t VISIBLE = NVN_MEMORY_POOL_FLAGS_CPU_UNCACHED | NVN_MEMORY_POOL_FLAGS_GPU_CACHED;
static const uint32_t GPU_ONLY = NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS | NVN_MEMORY_POOL_FLAGS_GPU_CACHED;

static uint64_t g_rng;
static uint8_t next_byte(void) {
    g_rng ^= g_rng << 13, g_rng ^= g_rng >> 7, g_rng ^= g_rng << 17;
    return (uint8_t)(g_rng >> 24);
}

// A pool of POOL bytes at the import alignment, filled with pseudo-random bytes from seed.
static GfxPool pool_new(uint64_t serial, uint32_t flags, uint64_t seed) {
    uint64_t align = g_vk.caps.import_align > 65536 ? g_vk.caps.import_align : 65536;
    Mem *m = &g_mem[g_nmem++];
    m->raw_n = POOL + align, m->raw = plat_mem_alloc(m->raw_n);
    if (!m->raw) rt_fatal("selftest: no host memory for a pool");
    m->at = (uint8_t *)(((uintptr_t)m->raw + align - 1) & ~(uintptr_t)(align - 1)), m->n = POOL;
    g_rng = seed * 0x9E3779B97F4A7C15ull + 1;
    for (size_t i = 0; i < POOL; i++) m->at[i] = next_byte();
    return (GfxPool){serial, (uint64_t)(uintptr_t)m->at, POOL, m->at, flags};
}

static void pools_free(void) {
    for (int i = 0; i < g_nmem; i++) plat_mem_free(g_mem[i].raw, g_mem[i].raw_n);
    g_nmem = 0;
}

// A texture view of format, w x h, layers (a 2D array from 2), levels, at slot of pool p.
static NvnTexView tex_at(const GfxPool *p, int slot, int format, uint32_t w, uint32_t h, uint32_t layers, uint32_t levels) {
    NvnTexView v = {0};
    v.d.target = layers > 1 ? NVN_TEXTURE_TARGET_2D_ARRAY : NVN_TEXTURE_TARGET_2D;
    v.d.format = format, v.d.width = w, v.d.height = h, v.d.depth = layers, v.d.levels = levels;
    for (int i = 0; i < 4; i++) v.d.swizzle[i] = v.swizzle[i] = NVN_TEXTURE_SWIZZLE_R + i;
    nvn_layout(&v.d, &v.L);
    v.gpu = p->gpu + (uint64_t)slot * SLOT;
    v.target = v.d.target, v.format = format, v.num_levels = levels, v.num_layers = layers;
    if (v.L.size > SLOT || (uint64_t)(slot + 1) * SLOT > POOL)
        rt_fatal("selftest: a texture of %llu bytes does not fit slot %d", (unsigned long long)v.L.size, slot);
    return v;
}

static void describe(const GfxBackend *be, uint32_t id, const NvnTexView *v) { g_views[id] = *v, be->texview(id, v); }
static void registered(const GfxBackend *be, uint32_t id, const NvnTexView *v) {
    describe(be, id, v), be->texture_registered(id, v);
}

// A back end over the test host with vk-tex-prefetch on or off and helpers helper threads (vk-astc-threads, its lanes
// counting the replay thread); NULL (said why) when there is no device.
static char g_was_on[8], g_was_lanes[8];
static const GfxBackend *start(const char *name, int on, int helpers) {
    char why[512], dir[1000], value[8];
    int devices = vk_backend_list_devices(why, sizeof why);
    if (devices <= 0) {
        rt_say("selftest: %s skipped: no usable Vulkan device on this PC (%s)", name, devices < 0 ? why : "none");
        return NULL;
    }
    CHECK(st_folder(name, dir, sizeof dir));
    CHECK(plat_mkdir_p(dir));
    snprintf(g_was_on, sizeof g_was_on, "%d", cfg_bool("vk-tex-prefetch"));
    snprintf(g_was_lanes, sizeof g_was_lanes, "%lld", cfg_int("vk-astc-threads"));
    cfg_set("vk-tex-prefetch", on ? "1" : "0", "self-test");
    snprintf(value, sizeof value, "%d", helpers + 1);
    cfg_set("vk-astc-threads", value, "self-test");
    memset(g_views, 0, sizeof g_views);
    VkConfig cfg = {cfg_bool("vk-validation"), (int)cfg_int("vk-device"), 0, 0, dir, dir, 0, dir, "", dir, name, ".",
                    NULL, 0};
    cfg.pools = cfg_str("vk-pools");
    gfx_host_set(&HOST);
    const GfxBackend *be = vk_backend_make(&cfg, why, sizeof why);
    CHECK(be != NULL);
    if (!be) {
        rt_say("selftest: %s: the Vulkan back end could not be made: %s", name, why);
        gfx_host_set(NULL), cfg_set("vk-tex-prefetch", g_was_on, "self-test");
        cfg_set("vk-astc-threads", g_was_lanes, "self-test");
    }
    return be;
}

static void stop(const GfxBackend *be) {
    be->finish();
    gfx_host_set(NULL);
    cfg_set("vk-tex-prefetch", g_was_on, "self-test");
    cfg_set("vk-astc-threads", g_was_lanes, "self-test");
    pools_free();
}

static VkTexPrefetchCounts counts(void) {
    VkTexPrefetchCounts c;
    vk_tex_prefetch_counts(&c);
    return c;
}

// An empty submission, waited for: its recording's start is where images are made ahead (vk_exec_record).
static void job(const GfxBackend *be) {
    static const uint8_t none[8];
    GfxSubmit s = {1, {none, 0, 0}};
    be->submit(&s);
    CHECK(be->wait(be->fence(), 10 * SECOND));
}

static void present_run(void *arg) { (void)arg, vk_tex_prefetch_present(), vk_target_ahead_present(); }
static void present(void) { vk_sync_on_replay(present_run, NULL); }   // the budget's next present, nothing shown

// Bytes of a level as its image holds them (decoded ASTC: RGBA8 texels; else the blocks).
static uint64_t level_bytes(const NvnTexView *v, uint32_t level) {
    const VkFmt *f = vk_format(v->d.format);
    uint32_t w = v->d.width >> level ? v->d.width >> level : 1, h = v->d.height >> level ? v->d.height >> level : 1;
    if (vk_tex_astc_decoded(v->d.format)) return (uint64_t)w * h * 4;
    return (uint64_t)((w + f->bw - 1) / f->bw) * ((h + f->bh - 1) / f->bh) * f->bpb;
}

// The image of view id read back whole (every layer's levels in order), after its first use's preparation, as a draw
// would make it: vk_tex_view, then vk_tex_stale and vk_tex_prepare.
typedef struct { uint32_t id; const NvnTexView *v; uint8_t *out; uint64_t n; int ok; } ReadCtx;
static void read_run(void *arg) {
    ReadCtx *r = arg;
    const VkTexView *tv = vk_tex_view(r->id, NULL, "selftest");
    VkBuf b;
    if (!tv || !vk_buf_make(&b, r->n, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, "selftest"))
        return;
    VkCommandBuffer cb = vk_sync_one_shot_begin();
    VkArena ar = {0};
    if (vk_tex_stale(tv->tex)) vk_tex_prepare(cb, tv->tex, &ar);
    uint64_t off = 0;
    for (uint32_t layer = 0; layer < r->v->L.layers; layer++)
        for (uint32_t level = 0; level < r->v->d.levels; level++) {
            uint32_t w = r->v->d.width >> level ? r->v->d.width >> level : 1;
            uint32_t h = r->v->d.height >> level ? r->v->d.height >> level : 1;
            VkBufferImageCopy c = {off, 0, 0, {tv->aspect, level, layer, 1}, {0, 0, 0}, {w, h, 1}};
            vkCmdCopyImageToBuffer(cb, tv->image, VK_IMAGE_LAYOUT_GENERAL, b.buf, 1, &c);
            off += level_bytes(r->v, level);
        }
    VkMemoryBarrier2 mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, NULL, VK_PIPELINE_STAGE_2_COPY_BIT,
                           VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT};
    VkDependencyInfo di = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO, NULL, 0, 1, &mb};
    vkCmdPipelineBarrier2(cb, &di);
    vk_sync_one_shot_end(cb);
    vk_arena_free(&ar);
    r->ok = off == r->n;
    memcpy(r->out, b.a.map, r->n);
    vk_buf_free(&b);
}

static uint8_t *read_image(uint32_t id, uint64_t *n) {
    const NvnTexView *v = &g_views[id];
    ReadCtx r = {id, v, NULL, vk_tex_contents_size(v), 0};
    r.out = malloc(r.n ? r.n : 1);
    if (r.out) vk_sync_on_replay(read_run, &r);
    if (!r.ok) free(r.out), r.out = NULL;
    *n = r.n;
    return r.out;
}

// 1 when views a and b (the same bytes at two addresses) read back as the same picture.
static int same_picture(uint32_t a, uint32_t b) {
    uint64_t na, nb;
    uint8_t *x = read_image(a, &na), *y = read_image(b, &nb);
    int same = x && y && na == nb && na && !memcmp(x, y, na);
    free(x), free(y);
    return same;
}

static void copy_bytes(const NvnTexView *to, const NvnTexView *from) {
    memcpy((void *)(uintptr_t)to->gpu, (const void *)(uintptr_t)from->gpu, from->L.size);
}

static int helpers_alive(void) {
    static PlatThreadInfo list[1024];
    int n = plat_threads_list(list, 1024), alive = 0;
    for (int i = 0; i < n; i++) alive += list[i].alive && !strcmp(list[i].name, "vk-tex-prefetch");
    return n < 0 ? -1 : alive;
}

// The helpers' progress (prepared at least that many, and waited at the cap at least that often), at most 10 s.
static int wait_counts(uint64_t prepared, uint64_t cap_waits) {
    uint64_t end = plat_now_ns() + 10 * SECOND;
    for (;;) {
        VkTexPrefetchCounts n = counts();
        if (n.prepared >= prepared && n.cap_waits >= cap_waits) return 1;
        if (plat_now_ns() > end) return 0;
        plat_sleep_ns(1000000);
    }
}

// How long the CPU part of preparing a texture takes here (logged, for the docs' question whether textures the GPU
// samples as they are deserve a helper's unswizzle): ASTC decoded, BC unswizzled, and a plain copy of the same bytes.
static void measure(void) {
    NvnTexView bc = {0}, astc = {0};
    bc.d.target = astc.d.target = NVN_TEXTURE_TARGET_2D;
    bc.d.width = bc.d.height = astc.d.width = astc.d.height = 2048;
    bc.d.depth = astc.d.depth = 1, bc.d.levels = astc.d.levels = 12;
    bc.d.format = NVN_FORMAT_RGBA_DXT1, astc.d.format = NVN_FORMAT_RGBA_ASTC_6x5;
    nvn_layout(&bc.d, &bc.L), nvn_layout(&astc.d, &astc.L);
    uint64_t src_n = astc.L.size > bc.L.size ? astc.L.size : bc.L.size;
    uint64_t out_n = vk_tex_contents_size(&astc) > vk_tex_contents_size(&bc) ? vk_tex_contents_size(&astc)
                                                                             : vk_tex_contents_size(&bc);
    uint8_t *src = malloc(src_n), *out = malloc(out_n);
    CHECK(src && out);
    if (src && out) {
        g_rng = 77;
        for (uint64_t i = 0; i < src_n; i++) src[i] = next_byte();
        uint64_t t0 = plat_now_ns();
        CHECK(vk_tex_contents(&bc, src, bc.L.size, out, NULL, NULL));
        uint64_t t1 = plat_now_ns();
        memcpy(out, src, bc.L.size);
        uint64_t t2 = plat_now_ns();
        CHECK(vk_tex_contents(&astc, src, astc.L.size, out, NULL, NULL));
        uint64_t t3 = plat_now_ns();
        double mib = bc.L.size / 1048576.0;
        rt_log("selftest: gfx-vk-prefetch-same: a 2048x2048 BC1 texture with 12 levels (%.2f MiB): unswizzled in %.2f "
               "ms (%.0f MiB/s), copied as it is in %.2f ms; a 2048x2048 ASTC 6x5 one (%.2f MiB of blocks): decoded in "
               "%.2f ms on one thread%s", mib, (t1 - t0) / 1e6, mib / ((t1 - t0) / 1e9 + 1e-12), (t2 - t1) / 1e6,
               astc.L.size / 1048576.0, (t3 - t2) / 1e6, vk_tex_astc_decoded(astc.d.format) ? "" : " (this GPU samples it)");
    }
    free(src), free(out);
}

// ---- the same pictures: ASTC and BC, levels and layers, pools the CPU can and cannot access; made ahead at a
// submission's start, taken at a first use that comes before that start, or read from memory at a first use that comes
// while a helper still prepares it. Each against the first-use path.
static void t_same(Cpu *c) {
    (void)c;
    const GfxBackend *be = start("gfx-vk-prefetch-same", 1, 2);
    if (!be) return;
    measure();
    GfxPool vis = pool_new(951, VISIBLE, 1), gpu = pool_new(952, GPU_ONLY, 2);
    GfxPool rvis = pool_new(953, VISIBLE, 3), rgpu = pool_new(954, GPU_ONLY, 4);
    be->pool(&vis, 1), be->pool(&gpu, 1), be->pool(&rvis, 1), be->pool(&rgpu, 1);
    static const struct { int format; uint32_t w, h, layers, levels; } K[] = {
        {NVN_FORMAT_RGBA_ASTC_6x5, 333, 217, 3, 4}, {NVN_FORMAT_RGBA_ASTC_4x4, 64, 64, 1, 7},
        {NVN_FORMAT_RGBA_DXT1, 256, 128, 2, 5},     {NVN_FORMAT_BPTC_UNORM, 100, 60, 1, 1},
    };
    enum { NK = sizeof K / sizeof K[0] };
    // ids: 1.. the textures made ahead, 11.. those taken at a first use, 31.. their references
    for (int k = 0; k < NK; k++)
        for (int p = 0; p < 2; p++) {
            const GfxPool *pool = p ? &gpu : &vis, *ref = p ? &rgpu : &rvis;
            NvnTexView a = tex_at(pool, k, K[k].format, K[k].w, K[k].h, K[k].layers, K[k].levels);
            NvnTexView r = tex_at(ref, k, K[k].format, K[k].w, K[k].h, K[k].layers, K[k].levels);
            copy_bytes(&r, &a);
            registered(be, (uint32_t)(1 + k * 2 + p), &a);
            describe(be, (uint32_t)(31 + k * 2 + p), &r);
        }
    CHECK(vk_tex_prefetch_idle(30 * SECOND));
    VkTexPrefetchCounts n = counts();
    CHECK_EQ(n.queued, NK * 2);
    CHECK_EQ(n.prepared, NK * 2);
    VkTexPrefetchTest big = {SECOND, 1ull << 30, 0, 0, 0, 0};
    vk_tex_prefetch_test_set(&big);
    present(), job(be);
    n = counts();
    CHECK_EQ(n.adopted, NK * 2);
    CHECK(n.largest_job > 0 && n.held == 0);
    for (int i = 0; i < NK * 2; i++) CHECK(same_picture((uint32_t)(1 + i), (uint32_t)(31 + i)));
    uint64_t drawn, changed, never;
    vk_tex_prefetched_counts(&drawn, &changed, &never);
    CHECK_EQ(drawn, NK * 2);
    CHECK_EQ(changed, 0);
    CHECK_EQ(never, 0);
    // taken at a first use: registered again at other slots, read back before any submission; the first of them held
    // in its helper meanwhile (used before it was prepared: read from memory)
    VkTexPrefetchTest none = {0, 0, 0, 0, 0, 1};   // no image made ahead
    vk_tex_prefetch_test_set(&none);
    vk_tex_prefetch_test_hold(tex_at(&vis, NK, K[0].format, K[0].w, K[0].h, K[0].layers, K[0].levels).gpu);
    for (int k = 0; k < NK; k++)
        for (int p = 0; p < 2; p++) {
            const GfxPool *pool = p ? &gpu : &vis, *ref = p ? &rgpu : &rvis;
            NvnTexView a = tex_at(pool, NK + k, K[k].format, K[k].w, K[k].h, K[k].layers, K[k].levels);
            NvnTexView r = tex_at(ref, NK + k, K[k].format, K[k].w, K[k].h, K[k].layers, K[k].levels);
            copy_bytes(&r, &a);
            registered(be, (uint32_t)(11 + k * 2 + p), &a);
            describe(be, (uint32_t)(41 + k * 2 + p), &r);
        }
    CHECK(vk_tex_prefetch_test_held(10 * SECOND));
    CHECK(wait_counts(NK * 4 - 1, 0));     // all but the held one
    job(be);
    for (int i = 0; i < NK * 2; i++) CHECK(same_picture((uint32_t)(11 + i), (uint32_t)(41 + i)));
    vk_tex_prefetch_test_hold(0);
    CHECK(vk_tex_prefetch_idle(30 * SECOND));
    n = counts();
    CHECK_EQ(n.adopted, NK * 2);           // none more
    CHECK_EQ(n.taken, NK * 2 - 1);
    CHECK_EQ(n.first_use_before, 1);       // the held one
    CHECK_EQ(n.prepared, NK * 4 - 1);
    CHECK_EQ(n.changed, 0);
    CHECK_EQ(n.held, 0);
    stop(be);
}

// ---- bytes changed between the registration and the first use: read again, the same picture as the first-use path
// with the new bytes. The CPU's write into a pool it can access (caught by the hashes: once prepared, once made ahead),
// and the GPU's (vk_pool_wrote's call while recording: once queued, once made ahead).
static void wrote_run(void *arg) {
    const NvnTexView *v = arg;
    vk_tex_prefetch_gpu_wrote(v->gpu, v->L.size);
}

static void scribble(const NvnTexView *v, uint64_t seed) {
    g_rng = seed;
    uint8_t *p = (uint8_t *)(uintptr_t)v->gpu;
    for (uint64_t i = 0; i < v->L.size; i += 97) p[i] = next_byte();
}

// A change in any lane, the last word or the short tail must invalidate just its own chunk.
static void t_hash_chunks(Cpu *c) {
    (void)c;
    enum { N = VK_TEX_HASH_CHUNK + 79 };
    static uint8_t storage[N + 2];
    uint8_t *data = storage + 1;
    uint64_t before[2], after[2];
    CHECK_EQ(vk_tex_hash_chunks(data, N, before), 2);
    for (unsigned i = VK_TEX_HASH_CHUNK - 64; i < N; i++) {
        data[i] ^= 1;
        vk_tex_hash_chunks(data, N, after);
        unsigned changed = i / VK_TEX_HASH_CHUNK;
        CHECK(after[changed] != before[changed]);
        CHECK_EQ(after[1 - changed], before[1 - changed]);
        data[i] ^= 1;
    }
    data[N] ^= 1;
    vk_tex_hash_chunks(data, N, after);
    data[N] ^= 1;
    CHECK(!memcmp(before, after, sizeof before));
}

static void t_changed(Cpu *c) {
    (void)c;
    const GfxBackend *be = start("gfx-vk-prefetch-changed", 1, 1);
    if (!be) return;
    GfxPool vis = pool_new(961, VISIBLE, 11), gpu = pool_new(962, GPU_ONLY, 12), ref = pool_new(963, VISIBLE, 13);
    be->pool(&vis, 1), be->pool(&gpu, 1), be->pool(&ref, 1);
    int astc = NVN_FORMAT_RGBA_ASTC_6x5;
    NvnTexView a = tex_at(&vis, 0, astc, 200, 150, 2, 3), b = tex_at(&vis, 1, astc, 200, 150, 2, 3);
    NvnTexView g1 = tex_at(&gpu, 0, astc, 120, 90, 1, 2), g2 = tex_at(&gpu, 1, NVN_FORMAT_RGBA_DXT1, 128, 64, 1, 3);
    NvnTexView ra = tex_at(&ref, 0, astc, 200, 150, 2, 3), rb = tex_at(&ref, 1, astc, 200, 150, 2, 3);
    NvnTexView r1 = tex_at(&ref, 2, astc, 120, 90, 1, 2), r2 = tex_at(&ref, 3, NVN_FORMAT_RGBA_DXT1, 128, 64, 1, 3);
    VkTexPrefetchTest big = {SECOND, 1ull << 30, 0, 0, 0, 0};
    vk_tex_prefetch_test_set(&big);
    registered(be, 1, &a), registered(be, 2, &b), registered(be, 3, &g1), registered(be, 4, &g2);
    CHECK(vk_tex_prefetch_idle(30 * SECOND));
    scribble(&a, 5);                       // a: changed after its decoding, before its image is made
    present(), job(be);                    // a, b, g1 and g2 made ahead (a from contents that are old now)
    scribble(&b, 6);                       // b: changed after its image was made, before its first use
    vk_sync_on_replay(wrote_run, &g1);     // g1, g2: a GPU write after their images were made
    scribble(&g1, 7), scribble(&g2, 8);    // what that write put there
    vk_sync_on_replay(wrote_run, &g2);
    job(be);                               // the writes' job is over: the next use reads memory again
    copy_bytes(&ra, &a), copy_bytes(&rb, &b), copy_bytes(&r1, &g1), copy_bytes(&r2, &g2);
    describe(be, 11, &ra), describe(be, 12, &rb), describe(be, 13, &r1), describe(be, 14, &r2);
    CHECK(same_picture(1, 11));
    CHECK(same_picture(2, 12));
    CHECK(same_picture(3, 13));
    CHECK(same_picture(4, 14));
    uint64_t drawn, changed, never;
    vk_tex_prefetched_counts(&drawn, &changed, &never);
    CHECK_EQ(drawn, 4);
    CHECK_EQ(changed, 4);                  // each read again at its first use
    // queued ones: a GPU write before the decoding is published (requeued), a CPU write found by the take's hashes
    NvnTexView q = tex_at(&gpu, 2, astc, 160, 160, 1, 1), t = tex_at(&vis, 2, astc, 96, 64, 1, 1);
    NvnTexView rq = tex_at(&ref, 4, astc, 160, 160, 1, 1), rt = tex_at(&ref, 5, astc, 96, 64, 1, 1);
    VkTexPrefetchTest none = {0, 0, 0, 0, 0, 1};
    vk_tex_prefetch_test_set(&none);
    vk_tex_prefetch_test_hold(q.gpu);
    registered(be, 5, &q);
    CHECK(vk_tex_prefetch_test_held(10 * SECOND));   // q prepared, not published
    vk_sync_on_replay(wrote_run, &q);      // the helper sees the write: prepared again after it
    scribble(&q, 9);
    vk_tex_prefetch_test_hold(0);
    registered(be, 6, &t);
    CHECK(vk_tex_prefetch_idle(30 * SECOND));
    scribble(&t, 10);                      // t: changed after its decoding; its first use takes no old contents
    copy_bytes(&rq, &q), copy_bytes(&rt, &t);
    describe(be, 15, &rq), describe(be, 16, &rt);
    job(be);
    CHECK(same_picture(5, 15));
    CHECK(same_picture(6, 16));
    VkTexPrefetchCounts n = counts();
    CHECK(n.writes >= 1);
    CHECK_EQ(n.changed, 1);                // t, at its first use
    CHECK_EQ(n.taken, 1);                  // q, prepared again
    stop(be);
}

// ---- a pool finalized while its texture waits for the helper (dropped, nothing waited for) and while the helper
// decodes one (the finalize waits for it to let go). One helper, held on the first texture meanwhile.
static void t_gone(Cpu *c) {
    (void)c;
    const GfxBackend *be = start("gfx-vk-prefetch-gone", 1, 1);
    if (!be) return;
    GfxPool pa = pool_new(971, VISIBLE, 21), pb = pool_new(972, GPU_ONLY, 22);
    be->pool(&pa, 1), be->pool(&pb, 1);
    NvnTexView a = tex_at(&pa, 0, NVN_FORMAT_RGBA_ASTC_6x5, 300, 200, 1, 3);
    NvnTexView b = tex_at(&pb, 0, NVN_FORMAT_RGBA_ASTC_6x5, 300, 200, 1, 3);
    vk_tex_prefetch_test_hold(a.gpu);
    registered(be, 1, &a);
    CHECK(vk_tex_prefetch_test_held(10 * SECOND));
    registered(be, 2, &b);
    be->pool(&pb, 0);                      // b waits behind a: dropped, nothing waited for
    VkTexPrefetchCounts n = counts();
    CHECK_EQ(n.dropped_pool, 1);
    CHECK_EQ(n.pool_waits, 0);
    be->pool(&pa, 0);                      // a is being read: the finalize waits for the helper to let go
    n = counts();
    CHECK_EQ(n.dropped_pool, 2);
    CHECK_EQ(n.pool_waits, 1);
    CHECK_EQ(n.prepared, 0);
    CHECK_EQ(n.held, 0);
    vk_tex_prefetch_test_hold(0);
    present(), job(be);
    n = counts();
    CHECK_EQ(n.adopted, 0);
    stop(be);
}

// ---- never drawn: prepared contents given back after N presents; an image made ahead and never used is counted
static void t_drop(Cpu *c) {
    (void)c;
    const GfxBackend *be = start("gfx-vk-prefetch-drop", 1, 1);
    if (!be) return;
    GfxPool p = pool_new(981, VISIBLE, 31);
    be->pool(&p, 1);
    VkTexPrefetchTest hold_off = {SECOND, 1ull << 30, 0, 0, 3, 1};   // no image made ahead; given up after 3 presents
    vk_tex_prefetch_test_set(&hold_off);
    NvnTexView a = tex_at(&p, 0, NVN_FORMAT_RGBA_ASTC_6x5, 256, 256, 1, 1);
    NvnTexView b = tex_at(&p, 1, NVN_FORMAT_RGBA_DXT1, 256, 256, 1, 1);
    registered(be, 1, &a), registered(be, 2, &b);
    CHECK(vk_tex_prefetch_idle(30 * SECOND));
    VkTexPrefetchCounts n = counts();
    CHECK_EQ(n.held, vk_tex_contents_size(&a) + vk_tex_contents_size(&b));
    present(), present();
    CHECK_EQ(counts().dropped_old, 0);
    present();
    n = counts();
    CHECK_EQ(n.dropped_old, 2);            // both: never made ahead in 3 presents
    CHECK_EQ(n.held, 0);
    CHECK_EQ(n.held_max, vk_tex_contents_size(&a) + vk_tex_contents_size(&b));
    VkTexPrefetchTest adopt = {SECOND, 1ull << 30, 0, 0, 0, 0};
    vk_tex_prefetch_test_set(&adopt);
    NvnTexView d = tex_at(&p, 2, NVN_FORMAT_RGBA_DXT1, 64, 64, 1, 1);
    registered(be, 3, &d);
    present(), job(be);                    // made ahead, never used
    uint64_t drawn, changed, never;
    vk_tex_prefetched_counts(&drawn, &changed, &never);
    CHECK_EQ(drawn, 0);
    CHECK_EQ(never, 1);
    stop(be);
}

// ---- the budgets: prepared bytes held at most the cap (the helper waits there), images made ahead within a present's
// bytes (one alone when it is larger), none while the GPU's memory is past the share.
static void t_budget(Cpu *c) {
    (void)c;
    const GfxBackend *be = start("gfx-vk-prefetch-budget", 1, 1);
    if (!be) return;
    GfxPool p = pool_new(991, VISIBLE, 41);
    be->pool(&p, 1);
    NvnTexView v[3];
    for (int i = 0; i < 3; i++) v[i] = tex_at(&p, i, NVN_FORMAT_RGBA_ASTC_6x5, 256, 240, 1, 1);
    uint64_t one = vk_tex_contents_size(&v[0]);
    VkTexPrefetchTest t = {SECOND, one, one + one / 2, 0, 0, 0};   // one texture a present; 1.5 textures held at most
    vk_tex_prefetch_test_set(&t);
    for (int i = 0; i < 3; i++) registered(be, (uint32_t)(1 + i), &v[i]);
    CHECK(wait_counts(1, 1));              // one prepared, the helper waiting at the cap
    VkTexPrefetchCounts n = counts();
    CHECK_EQ(n.prepared, 1);
    CHECK(n.held <= t.cap);
    present(), job(be);                    // one made: its bytes go, the helper goes on
    CHECK(wait_counts(2, 1));
    job(be);                               // the same present: no room for a second
    n = counts();
    CHECK_EQ(n.adopted, 1);
    CHECK(n.budget_stops >= 1);
    CHECK_EQ(n.largest_job, (256 + 5) / 6 * (240 / 5) * 16);   // the blocks' bytes, as upload_mib counts them
    uint64_t usage[VK_MAX_MEMORY_HEAPS], budget[VK_MAX_MEMORY_HEAPS];
    int has_budget = vk_mem_budget(usage, budget) && budget[0];
    VkTexPrefetchTest full = t;
    full.vram_permille = 1;                // any use is past the share
    vk_tex_prefetch_test_set(&full);
    present(), job(be);
    n = counts();
    if (has_budget) {
        CHECK_EQ(n.adopted, 1);            // paused
        CHECK(n.vram_paused >= 1);
    }
    full.vram_permille = 1000;             // never past
    vk_tex_prefetch_test_set(&full);
    present(), job(be);
    CHECK_EQ(counts().adopted, 2);
    CHECK(vk_tex_prefetch_idle(30 * SECOND));
    present(), job(be);
    n = counts();
    CHECK_EQ(n.adopted, 3);
    CHECK(n.held_max <= t.cap);
    CHECK_EQ(n.held, 0);
    stop(be);
}

// ---- the back end ended and made again with the helpers busy, held or idle: no helper is left, nothing is held,
// and each start counts its own textures. With the setting 0 no helper starts and nothing is queued.
static void t_restart(Cpu *c) {
    (void)c;
    int base = helpers_alive();   // -1 where the system cannot list the threads
    for (int round = 0; round < 3; round++) {
        const GfxBackend *be = start("gfx-vk-prefetch-restart", 1, 2);
        if (!be) return;
        GfxPool p = pool_new(1001, VISIBLE, 51);
        be->pool(&p, 1);
        NvnTexView v[4];
        for (int i = 0; i < 4; i++) v[i] = tex_at(&p, i, NVN_FORMAT_RGBA_ASTC_6x5, 512, 300, 1, 4);
        v[1].d.flags = NVN_TEXTURE_FLAGS_IMAGE;   // the game's compressed textures all carry it: still queued
        NvnTexView sparse = tex_at(&p, 4, NVN_FORMAT_RGBA_ASTC_6x5, 512, 300, 1, 4);
        sparse.d.flags = NVN_TEXTURE_FLAGS_SPARSE;
        if (round == 1) vk_tex_prefetch_test_hold(v[0].gpu);   // the end comes while a helper is held there
        registered(be, 9, &sparse);
        for (int i = 0; i < 4; i++) registered(be, (uint32_t)(1 + i), &v[i]);
        if (round == 1) CHECK(vk_tex_prefetch_test_held(10 * SECOND));
        if (round == 2) CHECK(vk_tex_prefetch_idle(30 * SECOND));
        CHECK_EQ(counts().queued, 4);
        if (base >= 0) CHECK_EQ(helpers_alive(), 2);
        stop(be);
        if (base >= 0) CHECK_EQ(helpers_alive(), 0);
        VkTexPrefetchCounts n = counts();   // the start that ended: what it did, read after its end
        CHECK_EQ(n.queued, 4);
        CHECK_EQ(n.skip_flags, 1);
        CHECK_EQ(n.held, 0);
    }
    vk_tex_prefetch_test_hold(0);
    const GfxBackend *be = start("gfx-vk-prefetch-off", 0, 2);
    if (!be) return;
    GfxPool p = pool_new(1011, VISIBLE, 61), r = pool_new(1012, VISIBLE, 62);
    be->pool(&p, 1), be->pool(&r, 1);
    NvnTexView a = tex_at(&p, 0, NVN_FORMAT_RGBA_ASTC_6x5, 128, 128, 1, 2), ra = tex_at(&r, 0, a.d.format, 128, 128, 1, 2);
    copy_bytes(&ra, &a);
    registered(be, 1, &a), describe(be, 2, &ra);
    NvnTexView depth = tex_at(&p, 1, NVN_FORMAT_DEPTH32F, 128, 128, 1, 1);
    describe(be, 3, &depth);
    present(), job(be);
    CHECK(same_picture(1, 2));
    VkTexPrefetchCounts n = counts();
    CHECK_EQ(n.registered, 0);
    CHECK_EQ(n.depth_queued, 0);
    CHECK_EQ(n.queued, 0);
    CHECK_EQ(n.helpers, 0);
    if (base >= 0) CHECK_EQ(helpers_alive(), 0);
    stop(be);
}

// doc: docs/dev/reference/vk-formats.md#virtual-textures
static void t_paged(Cpu *c) {
    (void)c;
    const GfxBackend *be = start("gfx-vk-virtual-textures", 0, 1);
    if (!be) return;
    uint64_t messages = vk_backend_validation_count();
    GfxPool gpu = pool_new(970, GPU_ONLY, 1), ref = pool_new(971, VISIBLE, 2);
    be->pool(&gpu, 1), be->pool(&ref, 1);
    paged = gpu.gpu;
    for (int i = 0; i < 9; i++) {
        // The 512 KiB RGBA8 images occupy exactly eight pages. Test tail bytes, holes, layers/mips
        // and an all-zero compressed storage whose encoded blocks must survive unchanged.
        int bc = i == 6;
        NvnTexView v = tex_at(&gpu, i, bc ? NVN_FORMAT_RGBA_DXT1 : NVN_FORMAT_RGBA8,
                              bc ? 1024 : i == 5 ? 128 : 512, bc ? 1024 : i == 5 ? 128 : 256,
                              i == 5 ? 3 : 1, i == 5 ? 4 : 1);
        if (bc) CHECK_EQ(v.L.size, SLOT);
        if (i >= 7) {   // The small render targets at court entry have a second level on a separate page.
            v = tex_at(&gpu, i, NVN_FORMAT_RGBA8_SRGB, 128, 128, 1, 2);
            CHECK(v.L.size > NVN_SPARSE_PAGE && v.L.size < 2 * NVN_SPARSE_PAGE);
        }
        NvnTexView reference = v;
        reference.gpu = ref.gpu + (uint64_t)i * SLOT;
        uint8_t *dst = (uint8_t *)(uintptr_t)reference.gpu;
        memset(dst, 0, SLOT);
        if (i < 3 || i == 5)
            for (size_t b = 0; b < v.L.size; b++) dst[b] = (uint8_t)(b / NVN_SPARSE_PAGE * 7 + b + 1);
        if (i == 3) dst[SLOT - 1] = 0x55;
        if (i == 8) dst[v.L.size - 1] = 0x55;
        for (uint64_t k = 0; k < SLOT; k += NVN_SPARSE_PAGE) {
            uint8_t *page = host_of(v.gpu + k, NULL);
            if (page) memcpy(page, dst + k, NVN_SPARSE_PAGE);
            else memset(dst + k, 0, NVN_SPARSE_PAGE);
        }
        // Start inside a page and ask for more than the slot. This exercises a non-aligned head,
        // partial final mips, a hole in the middle or at the beginning, and clamping at the pool end.
        uint64_t head = NVN_SPARSE_PAGE - 13;
        VkTexSource span = vk_tex_source(v.gpu + head, SLOT, 0);
        CHECK_EQ(span.size, SLOT - head);
        CHECK(span.data && !memcmp(span.data, dst + head, SLOT - head));
        CHECK(!span.zero);
        free(span.owned);
        if (i == 3 || i == 4) {
            span = vk_tex_source(v.gpu + head, SLOT - head, 1);
            CHECK_EQ(span.zero, i == 4);
            CHECK(i == 4 ? !span.data && !span.owned : span.data && !memcmp(span.data, dst + head, SLOT - head));
            free(span.owned);
        }
        uint32_t id = (uint32_t)i + 1;
        describe(be, id, &v), describe(be, id + 16, &reference);
        uint64_t before = vk_tex_upload_total();
        CHECK(same_picture(id, id + 16));
        uint64_t copies = i == 4 || i == 7 ? 1 : 2;   // only zero GPU-only uncompressed storage can be cleared
        CHECK_EQ(vk_tex_upload_total() - before, copies * vk_tex_contents_size(&v));
    }
    CHECK_EQ(vk_backend_validation_count(), messages);
    stop(be);
    paged = 0;
}

// The original nonzero contents must survive outside the first clear, including other levels and layers.
// doc: docs/dev/reference/vk-backend.md#transfers-reports-and-events
static void t_first_clear(Cpu *c) {
    (void)c;
    const GfxBackend *be = start("gfx-vk-first-clear", 0, 1);
    if (!be) return;
    uint64_t messages = vk_backend_validation_count();
    GfxPool gpu = pool_new(972, GPU_ONLY, 1);
    be->pool(&gpu, 1);
    for (int i = 0; i < 6; i++) {
        int partial = i == 1, all_layers = i == 4;
        uint32_t layers = i == 2 || i == 4 || i == 5 ? 2 : 1;
        uint32_t levels = i == 3 ? 3 : 1;
        NvnTexView v = tex_at(&gpu, i, NVN_FORMAT_RGBA8, 64, 64, layers, levels);
        memset((void *)(uintptr_t)v.gpu, 0x33, v.L.size);
        uint32_t id = (uint32_t)i + 1;
        describe(be, id, &v);
        NvnTexView sub = v;
        if (i == 5) sub.min_layer = 1, sub.num_layers = 1;
        if (i == 3) sub.num_levels = 1;
        describe(be, id + 8, &sub);
        struct {
            NvnOp op;
            uint64_t view;
            int32_t region[6];
            float color[4];
            uint64_t mask;
        } cmd = {{NVN_ID_nvnCommandBufferClearTexture, 8, NVN_OP_RESOLVED}, id + 8,
                 {partial ? 32 : 0, 0, 0, partial ? 32 : 64, 64, all_layers ? 2 : 1}, {1, 1, 1, 1}, 15};
        uint64_t before = vk_tex_upload_total();
        GfxSubmit submit = {1, {(const uint8_t *)&cmd, sizeof cmd, 1}};
        be->submit(&submit);
        CHECK(be->wait(be->fence(), 10 * SECOND));
        uint64_t n;
        uint8_t *out = read_image(id, &n);
        CHECK(out && n == vk_tex_contents_size(&v));
        int same = 1;
        for (uint64_t j = 0; out && j < n; j++) {
            int painted = i == 5 ? j >= 64 * 64 * 4 : all_layers || j < 64 * 64 * 4;
            if (partial && j / 4 % 64 < 32) painted = 0;
            if (out[j] != (painted ? 0xff : 0x33)) same = 0;
        }
        CHECK(same);
        CHECK_EQ(vk_tex_upload_total() - before, i == 0 || all_layers ? 0 : n);
        free(out);
    }
    CHECK_EQ(vk_backend_validation_count(), messages);
    stop(be);
}

// doc: docs/dev/reference/vk-formats.md#depth-images
static void t_depth(Cpu *c) {
    (void)c;
    const GfxBackend *be = start("gfx-vk-prefetch-depth", 1, 2);
    if (!be) return;
    uint64_t messages = vk_backend_validation_count();
    GfxPool p = pool_new(973, GPU_ONLY, 1);
    be->pool(&p, 1);
    VkTexPrefetchTest t = {.hold_depth = 1, .vram_permille = 100000, .drop_after = 3};
    vk_tex_prefetch_test_set(&t);
    NvnTexView a = tex_at(&p, 0, NVN_FORMAT_DEPTH32F, 128, 128, 1, 1);
    NvnTexView b = tex_at(&p, 1, NVN_FORMAT_DEPTH32F, 128, 128, 1, 1);
    NvnTexView other = tex_at(&p, 2, NVN_FORMAT_DEPTH32F, 64, 64, 1, 1);
    NvnTexView layers = tex_at(&p, 3, NVN_FORMAT_DEPTH32F, 128, 128, 2, 1);
    NvnTexView levels = tex_at(&p, 4, NVN_FORMAT_DEPTH32F, 128, 128, 1, 2);
    describe(be, 1, &a), describe(be, 4, &layers), describe(be, 5, &levels);
    CHECK_EQ(counts().depth_queued, 1);
    // First use cancels the held hint and supplies a block with room for the next images.
    uint64_t n;
    uint8_t *bytes = read_image(1, &n);
    CHECK(bytes && n == 128 * 128 * 4 && !bytes[0] && !memcmp(bytes, bytes + 1, (size_t)n - 1));
    free(bytes);
    CHECK_EQ(counts().depth_missed, 1);
    CHECK(vk_tex_prefetch_idle(10 * SECOND));
    t.hold_depth = 0;
    vk_tex_prefetch_test_set(&t);
    describe(be, 2, &b);
    CHECK(vk_tex_prefetch_idle(10 * SECOND));
    VkTexPrefetchCounts ready = counts();
    CHECK_EQ(ready.depth_made, 1);
    CHECK(ready.depth_held > 0 && ready.depth_held == ready.depth_peak);
    // Images the ready one does not fit are made the ordinary way and leave it in the reserve: another size, format
    // or usage (counted as misses), and a shape the reserve never holds (two layers or levels, samples, linear
    // tiling, a flag, a chained structure: refused before the reserve is looked at)
    const VkFmt *df = vk_format(NVN_FORMAT_DEPTH32F);
    int storage;
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.imageType = VK_IMAGE_TYPE_2D, ci.format = df->vk, ci.extent = (VkExtent3D){128, 128, 1};
    ci.mipLevels = ci.arrayLayers = 1, ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.usage = vk_format_usage(df->vk, df, &storage);
    VkImageFormatListCreateInfo list = {VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO};
    VkImageCreateInfo bad[9];
    for (int i = 0; i < 9; i++) bad[i] = ci;
    bad[0].extent.width = 64, bad[1].format = VK_FORMAT_D16_UNORM, bad[2].usage &= ~VK_IMAGE_USAGE_SAMPLED_BIT;
    bad[3].arrayLayers = 2, bad[4].mipLevels = 2, bad[5].samples = VK_SAMPLE_COUNT_4_BIT;
    bad[6].tiling = VK_IMAGE_TILING_LINEAR, bad[7].flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT, bad[8].pNext = &list;
    uint64_t missed = counts().depth_missed;
    int taken = 0;
    for (int i = 0; i < 9; i++) {
        VkImage image = VK_NULL_HANDLE;
        VkAlloc memory = {0};
        taken += vk_tex_take_depth(&bad[i], &image, &memory) || image != VK_NULL_HANDLE;
    }
    CHECK_EQ(taken, 0);
    CHECK_EQ(counts().depth_missed, missed + 3);
    CHECK_EQ(counts().depth_taken, 0);
    CHECK_EQ(counts().depth_held, ready.depth_held);
    t.hold_depth = 1;
    vk_tex_prefetch_test_set(&t);
    describe(be, 3, &other);
    bytes = read_image(3, &n);
    CHECK(bytes && n == 64 * 64 * 4);
    free(bytes);
    CHECK_EQ(counts().depth_taken, 0);
    CHECK_EQ(counts().depth_held, ready.depth_held);
    CHECK(same_picture(1, 2));
    CHECK_EQ(counts().depth_taken, 1);
    CHECK_EQ(counts().depth_held, 0);

    t.hold_depth = 0, t.cap = 1;   // no room, ordinary creation remains available
    vk_tex_prefetch_test_set(&t);
    vk_tex_prefetch_depth(&a, 0);
    CHECK(vk_tex_prefetch_idle(10 * SECOND));
    CHECK_EQ(counts().depth_failed, 1);
    t.cap = 0;
    vk_tex_prefetch_test_set(&t);
    vk_tex_prefetch_depth(&a, 0);
    CHECK(vk_tex_prefetch_idle(10 * SECOND));
    present(), present();
    CHECK_EQ(counts().depth_expired, 0);
    present();
    CHECK_EQ(counts().depth_expired, 1);
    CHECK_EQ(counts().depth_held, 0);
    vk_tex_prefetch_depth(&a, 0);   // a ready image at shutdown belongs to the reserve
    CHECK(vk_tex_prefetch_idle(10 * SECOND));
    CHECK(counts().depth_held > 0);
    CHECK_EQ(vk_backend_validation_count(), messages);
    stop(be);
    CHECK_EQ(counts().depth_held, 0);
    CHECK_EQ(vk_backend_validation_count(), messages);
}

// ---- large depth targets made ahead (vk_target_ahead.c): only the exact image is taken, once; another view of the same
// texture adds none; one described and not begun is left to the replay thread; the cap, the expiry, the shutdown
static VkTargetAhead ahead(void) {
    VkTargetAhead a;
    vk_target_ahead_counts(&a);
    return a;
}

static int take_one(const NvnTexView *v, int spoil) {   // spoil: ask for an image with another usage
    VkImageCreateInfo ci;
    VkImage image = VK_NULL_HANDLE;
    VkAlloc memory = {0};
    CHECK(vk_tex_image_info(v, &ci));
    if (spoil) ci.usage &= ~(VkImageUsageFlags)VK_IMAGE_USAGE_SAMPLED_BIT;
    if (!vk_target_ahead_take(&ci, &image, &memory)) return 0;
    CHECK(image != VK_NULL_HANDLE && memory.mem != VK_NULL_HANDLE);
    vkDestroyImage(g_vk.dev, image, NULL);
    vk_mem_free(&memory);
    return 1;
}

static void t_target_ahead(Cpu *c) {
    (void)c;
    const GfxBackend *be = start("gfx-vk-target-ahead", 1, 2);
    if (!be) return;
    uint64_t messages = vk_backend_validation_count();
    GfxPool p = pool_new(974, GPU_ONLY, 1);
    be->pool(&p, 1);
    vk_target_ahead_test(0, 64 << 20, 3);
    NvnTexView big = tex_at(&p, 0, NVN_FORMAT_DEPTH16, 512, 256, 1, 3), wide = tex_at(&p, 4, NVN_FORMAT_DEPTH24, 272, 256, 1, 1);
    NvnTexView small = tex_at(&p, 6, NVN_FORMAT_DEPTH16, 256, 256, 1, 1);
    NvnTexView layers = tex_at(&p, 7, NVN_FORMAT_DEPTH16, 272, 256, 2, 1), colour = tex_at(&p, 9, NVN_FORMAT_RGBA8, 272, 256, 1, 1);
    describe(be, 1, &big), describe(be, 2, &big), describe(be, 3, &small), describe(be, 4, &layers), describe(be, 5, &colour);
    vk_target_ahead_note(&wide, 1);   // it has an image already
    CHECK(vk_target_ahead_idle(10 * SECOND));
    CHECK_EQ(ahead().noted, 1);
    CHECK_EQ(ahead().made, 1);
    CHECK(ahead().held > 0);
    CHECK(!take_one(&big, 1));
    CHECK(!take_one(&wide, 0));
    CHECK(take_one(&big, 0));
    CHECK(!take_one(&big, 0));
    CHECK_EQ(ahead().taken, 1);
    CHECK_EQ(ahead().held, 0);

    vk_target_ahead_note(&big, 0);   // taken by the texture's own first use
    CHECK(vk_target_ahead_idle(10 * SECOND));
    uint64_t n;
    uint8_t *bytes = read_image(1, &n);
    CHECK(bytes && n);
    free(bytes);
    CHECK_EQ(ahead().taken, 2);

    vk_target_ahead_test(1, 64 << 20, 3);   // the helper has not begun: made by the user, and not again after
    vk_target_ahead_note(&wide, 0);
    CHECK(!take_one(&wide, 0));
    vk_target_ahead_test(0, 1, 3);
    CHECK(vk_target_ahead_idle(10 * SECOND));
    CHECK_EQ(ahead().late, 1);
    CHECK_EQ(ahead().made, 2);
    vk_target_ahead_note(&wide, 0);   // over the cap
    CHECK(vk_target_ahead_idle(10 * SECOND));
    CHECK_EQ(ahead().refused, 1);
    vk_target_ahead_test(0, 64 << 20, 3);
    vk_target_ahead_note(&wide, 0);
    CHECK(vk_target_ahead_idle(10 * SECOND));
    present(), present();
    CHECK_EQ(ahead().expired, 0);
    present();
    CHECK_EQ(ahead().expired, 1);
    CHECK_EQ(ahead().held, 0);
    vk_target_ahead_note(&wide, 0);   // ready at the end: given back by the stop
    CHECK(vk_target_ahead_idle(10 * SECOND));
    vk_target_ahead_test(0, 0, 0);
    stop(be);
    CHECK_EQ(ahead().held, 0);
    CHECK_EQ(vk_backend_validation_count(), messages);
}

const SelfTest st_vk_prefetch[] = {
    {"gfx-vk-target-ahead", NULL, t_target_ahead},
    {"gfx-vk-prefetch-depth", NULL, t_depth},
    {"gfx-vk-first-clear", NULL, t_first_clear},
    {"gfx-vk-virtual-textures", NULL, t_paged},
    {"gfx-vk-hash-chunks", NULL, t_hash_chunks},
    {"gfx-vk-prefetch-same", NULL, t_same},
    {"gfx-vk-prefetch-changed", NULL, t_changed},
    {"gfx-vk-prefetch-gone", NULL, t_gone},
    {"gfx-vk-prefetch-drop", NULL, t_drop},
    {"gfx-vk-prefetch-budget", NULL, t_budget},
    {"gfx-vk-prefetch-restart", NULL, t_restart},
    {NULL, NULL, NULL},
};
