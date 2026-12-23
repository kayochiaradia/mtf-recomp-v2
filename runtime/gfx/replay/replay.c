// The replayer: a capture written by the capture decorator (runtime/gfx/backend/gfx_capture.c) played through a back
// end without the game. doc: docs/dev/reference/replay.md
//
// It plays the front end's part: the memory pools are host memory it allocates (the capture's GPU addresses are kept;
// gfx_gpu_to_host answers through its table and the virtual pools' page tables), the interned texture views, sampler
// states and shaders are the file's, and each record goes to the back end in the file's order. The game's syncs are
// not in a capture: before guest memory changes (a MEMORY record) after work was submitted, the replayer waits for
// the GPU, so no submission reads bytes written after it. Record layouts: tools/gfx/capture_read.py.
#include "replay.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/log.h"
#include "nvn/nvn.h"
#include "nvn/nvn_ids.h"
#include "nvn/nvn_obj.h"
#include "platform/platform.h"

enum { R_NAMES = 1, R_POOL, R_TEXVIEW, R_SAMPLER, R_SHADER, R_PROGRAM, R_SUBMIT, R_PRESENT, R_MEMORY, R_TEXELS, R_END, R_MAP,
       R_HOST_WRITE, R_DEVICE };

typedef struct {
    uint64_t serial, gpu, size;
    uint8_t *mem;              // host memory (NULL for a virtual pool)
    uint8_t **pages;           // a virtual pool's page table (NVN_SPARSE_PAGE pages)
    uint32_t flags;
    int alive;
} Pool;

static Pool *g_pools;
static uint32_t g_npools;
static PlatMutex g_lock;       // the pools (the back end's threads read them)
static NvnTexView *g_views;
static uint32_t g_nviews;
static uint8_t (*g_samplers)[NVN_SAMPLER_STATE_BYTES];
static uint32_t g_nsamplers;
static GfxShader **g_shaders;
static uint32_t g_nshaders;
static uint64_t g_t0;
static int64_t g_clock_offset;

// ---- the front end's part
static Pool *pool_at(uint64_t gpu) {   // g_lock held
    for (uint32_t i = 0; i < g_npools; i++) {
        Pool *q = &g_pools[i];
        if (q->alive && q->gpu && gpu >= q->gpu && gpu - q->gpu < q->size) return q;
    }
    return NULL;
}

static uint64_t r_virtual_bytes(uint64_t gpu) {
    plat_mutex_lock(&g_lock);
    Pool *q = pool_at(gpu);
    uint64_t bytes = q && q->pages ? q->size - (gpu - q->gpu) : 0;
    plat_mutex_unlock(&g_lock);
    return bytes;
}

static uint8_t *r_gpu_to_host(uint64_t gpu, uint64_t *avail) {
    uint8_t *p = NULL;
    uint64_t n = 0;
    plat_mutex_lock(&g_lock);
    Pool *q = pool_at(gpu);
    if (q) {
        uint64_t off = gpu - q->gpu;
        if (q->pages) {
            uint8_t *page = q->pages[off / NVN_SPARSE_PAGE];
            if (page) p = page + off % NVN_SPARSE_PAGE, n = NVN_SPARSE_PAGE - off % NVN_SPARSE_PAGE;
        } else if (q->mem) {
            p = q->mem + off, n = q->size - off;
        }
    }
    plat_mutex_unlock(&g_lock);
    if (avail) *avail = n;
    return p;
}
static const NvnTexView *r_texview(uint32_t id) { return id < g_nviews ? &g_views[id] : NULL; }
static const uint8_t *r_sampler(uint32_t id) { return id && id < g_nsamplers ? g_samplers[id] : NULL; }
static const GfxShader *r_shader(uint64_t id) {
    for (uint32_t i = 0; i < g_nshaders; i++)
        if (g_shaders[i]->id == id) return g_shaders[i];
    return NULL;
}
static uint64_t r_now(void) { return (uint64_t)((int64_t)(plat_now_ns() - g_t0) + g_clock_offset); }

static const GfxHost g_host = {r_gpu_to_host, r_texview, r_sampler, r_shader, r_now, r_virtual_bytes};
const GfxHost *replay_host(void) { return &g_host; }

// ---- records
typedef struct {
    FILE *f;
    const GfxBackend *be;
    const ReplayOptions *o;
    ReplayStats *st;
    uint8_t *buf;
    uint64_t cap;
    uint16_t remap[1024];      // the file's command ids to this build's
    int submitted;             // work went to the back end since the last wait
    char *why;
    unsigned why_cap;
} R;

static int fail(R *r, const char *fmt, const char *a) {
    snprintf(r->why, r->why_cap, fmt, a);
    return 0;
}

static int names(R *r, const uint8_t *b, uint32_t n) {
    if (n < 4 || 4u + b[2] + b[3] > n) return fail(r, "a NAMES record is cut%s", "");
    uint16_t id;
    memcpy(&id, b, 2);
    char name[256], sig[256];
    snprintf(name, sizeof name, "%.*s", b[2], (const char *)b + 4);
    snprintf(sig, sizeof sig, "%.*s", b[3], (const char *)b + 4 + b[2]);
    for (int i = 0; i < NVN_ID_COUNT; i++)
        if (nvn_cmd_name(i) && !strcmp(nvn_cmd_name(i), name)) {
            if (strcmp(nvn_cmd_sig(i), sig)) return fail(r, "the capture's %s has another signature than this build's", name);
            if (id < 1024) r->remap[id] = (uint16_t)i;
            return 1;
        }
    if (id < 1024) r->remap[id] = 0xffff;   // a command this build does not have: fatal if a submission uses it
    return 1;
}

static void pool(R *r, const uint8_t *b) {
    uint64_t q[3];
    uint32_t f[2];
    memcpy(q, b, 24), memcpy(f, b + 24, 8);
    GfxPool gp = {q[0], q[1], q[2], NULL, f[0]};
    plat_mutex_lock(&g_lock);
    Pool *p = NULL;
    for (uint32_t i = 0; i < g_npools; i++)
        if (g_pools[i].serial == q[0]) p = &g_pools[i];
    if (f[1] && !p) {
        g_pools = realloc(g_pools, (g_npools + 1) * sizeof *g_pools);
        p = &g_pools[g_npools++];
        memset(p, 0, sizeof *p);
        p->serial = q[0], p->gpu = q[1], p->size = q[2], p->flags = f[0], p->alive = 1;
        if (f[0] & NVN_MEMORY_POOL_FLAGS_VIRTUAL) p->pages = calloc(q[2] / NVN_SPARSE_PAGE + 1, sizeof *p->pages);
        else if (!(p->mem = plat_mem_alloc(q[2]))) rt_fatal("replay: no host memory for a pool of %llu MiB", (unsigned long long)(q[2] >> 20));
    }
    if (p) gp.mem = p->mem;
    plat_mutex_unlock(&g_lock);
    if (!p) return;
    r->be->pool(&gp, (int)f[1]);
    if (!f[1]) {   // finalized: its memory goes once the GPU is done with it
        r->be->wait(r->be->fence(), ~0ull);
        plat_mutex_lock(&g_lock);
        p->alive = 0;
        if (p->mem) plat_mem_free(p->mem, p->size), p->mem = NULL;
        free(p->pages), p->pages = NULL;
        plat_mutex_unlock(&g_lock);
    }
}

static void map(R *r, const uint8_t *b) {
    GfxMap m;
    memcpy(&m, b, 40);
    plat_mutex_lock(&g_lock);
    Pool *v = NULL, *ph = NULL;
    for (uint32_t i = 0; i < g_npools; i++) {
        if (g_pools[i].serial == m.pool) v = &g_pools[i];
        if (m.phys_serial && g_pools[i].serial == m.phys_serial) ph = &g_pools[i];
    }
    if (v && v->pages && m.gpu >= v->gpu)
        for (uint64_t k = 0; k < m.size; k += NVN_SPARSE_PAGE) {
            uint64_t page = (m.gpu - v->gpu + k) / NVN_SPARSE_PAGE;
            if (page <= v->size / NVN_SPARSE_PAGE) v->pages[page] = ph && ph->mem ? ph->mem + m.phys_offset + k : NULL;
        }
    plat_mutex_unlock(&g_lock);
    r->be->map(&m);
}

static void texview(R *r, const uint8_t *b) {
    int32_t i[25];
    uint64_t q[3];
    memcpy(i, b, sizeof i), memcpy(q, b + sizeof i, sizeof q);
    uint32_t id = (uint32_t)i[0];
    if (id >= g_nviews) {
        uint32_t n = g_nviews ? g_nviews : 1024;
        while (n <= id) n *= 2;
        g_views = realloc(g_views, n * sizeof *g_views);
        memset(g_views + g_nviews, 0, (n - g_nviews) * sizeof *g_views);
        g_nviews = n;
    }
    NvnTexView *v = &g_views[id];
    memset(v, 0, sizeof *v);
    v->d.target = i[1], v->d.format = i[2], v->d.flags = i[3], v->d.samples = i[4];
    v->d.width = (uint32_t)i[5], v->d.height = (uint32_t)i[6], v->d.depth = (uint32_t)i[7], v->d.levels = (uint32_t)i[8];
    v->d.stride = (uint32_t)i[9];
    v->target = i[10], v->format = i[11], v->ds_mode = i[12];
    for (int k = 0; k < 4; k++) v->swizzle[k] = v->d.swizzle[k] = i[13 + k];
    v->d.ds_mode = i[12];
    v->base_level = (uint32_t)i[17], v->num_levels = (uint32_t)i[18], v->min_layer = (uint32_t)i[19], v->num_layers = (uint32_t)i[20];
    v->L.bpb = (uint32_t)i[21], v->L.tile_h = (uint8_t)(i[22] & 0xff), v->L.tile_d = (uint8_t)(i[22] >> 8 & 0xff);
    v->L.linear = (uint8_t)(i[22] >> 16 & 1), v->L.layers = (uint32_t)i[23], v->L.align = (uint32_t)i[24];
    v->gpu = q[0], v->L.size = q[1], v->L.layer_size = q[2];
    // the capture has no packaged layout byte: the storage's own tiles stand for it (the same layout)
    v->d.has_pkg = 1, v->d.pkg_byte0 = (uint8_t)(v->L.tile_h | v->L.tile_d << 4);
    r->be->texview(id, v);
}

static void sampler(R *r, const uint8_t *b) {
    uint32_t id;
    memcpy(&id, b, 4);
    if (id >= g_nsamplers) {
        uint32_t n = g_nsamplers ? g_nsamplers : 256;
        while (n <= id) n *= 2;
        g_samplers = realloc(g_samplers, n * sizeof *g_samplers);
        memset(g_samplers + g_nsamplers, 0, (n - g_nsamplers) * sizeof *g_samplers);
        g_nsamplers = n;
    }
    memcpy(g_samplers[id], b + 4, NVN_SAMPLER_STATE_BYTES);
    r->be->sampler(id, g_samplers[id]);
}

static int shader(R *r, const uint8_t *b, uint32_t n) {
    int32_t st[3];
    memcpy(st, b + 8, 12);
    if (52ull + (uint32_t)st[1] + (uint32_t)st[2] > n) return fail(r, "a SHADER record is cut%s", "");
    GfxShader *s = calloc(1, sizeof *s);
    if (!s) return fail(r, "out of memory for %s", "SHADER");
    memcpy(&s->id, b, 8), memcpy(s->key, b + 20, 32);
    s->stage = st[0], s->control_size = (uint32_t)st[1], s->code_size = (uint32_t)st[2];
    uint32_t c1 = n - 52 - s->control_size - s->code_size;   // version 3: the shader's own constants (else 0)
    uint8_t *c = malloc(s->control_size + s->code_size + c1 + 1);
    GfxShader **more = c ? realloc(g_shaders, (g_nshaders + 1) * sizeof *g_shaders) : NULL;
    if (!more) {
        free(c);
        free(s);
        return fail(r, "out of memory for %s", "SHADER");
    }
    memcpy(c, b + 52, s->control_size + s->code_size + c1);
    s->control = c, s->code = c + s->control_size;
    if (c1) s->c1 = c + s->control_size + s->code_size, s->c1_size = c1;
    g_shaders = more;
    g_shaders[g_nshaders++] = s;
    r->be->shader(s);
    return 1;
}

static void program(R *r, const uint8_t *b) {
    GfxProgram p;
    uint32_t m[2];
    memcpy(&p.serial, b, 8), memcpy(m, b + 8, 8), memcpy(p.shader, b + 16, 64);
    p.stage_mask = m[0];
    r->be->program(&p, (int)m[1]);
}

static int submit(R *r, uint8_t *b, uint32_t n) {
    GfxSubmit s = {0};   // the step is not known, and the file's bytes have no owner to keep
    uint32_t c[2];
    memcpy(&s.queue, b, 8), memcpy(c, b + 8, 8);
    s.s.ops = b + 16, s.s.bytes = n - 16, s.s.count = c[0];
    uint32_t count = 0;
    for (uint8_t *p = b + 16, *end = b + n; p < end;) {
        if ((size_t)(end - p) < sizeof(NvnOp)) return fail(r, "a command header is cut%s", "");
        NvnOp *op = (NvnOp *)(void *)p;
        if (!op->words || op->words * 8u > end - p) return fail(r, "a submission's command runs past it%s", "");
        uint16_t id = op->proc < 1024 ? r->remap[op->proc] : 0xffff;
        if (id == 0xffff) return fail(r, "the capture uses a command this build does not have%s", "");
        op->proc = id;
        p += op->words * 8u;
        count++;
    }
    if (count != c[0]) return fail(r, "a SUBMIT command count is wrong%s", "");
    r->be->submit(&s);
    r->submitted = 1, r->st->submits++, r->st->records += c[0];
    return 1;
}

static int memory(R *r, const uint8_t *b, uint32_t n) {
    uint64_t q[2];
    memcpy(q, b, 16);
    if (q[1] != n - 16) return fail(r, "a MEMORY byte count is wrong%s", "");
    if (r->submitted) {   // the game would have waited for its sync before writing memory the GPU reads
        r->be->wait(r->be->fence(), ~0ull);
        r->submitted = 0, r->st->drains++;
    }
    for (uint64_t at = 0; at < q[1] && 16 + at < n;) {
        uint64_t avail;
        uint8_t *h = r_gpu_to_host(q[0] + at, &avail);
        uint64_t k = q[1] - at < avail ? q[1] - at : avail;
        if (!h || !k) break;
        memcpy(h, b + 16 + at, k);
        at += k;
    }
    r->st->memory_bytes += q[1];
    return 1;
}

static int texels(R *r, uint8_t *b, uint32_t n) {
    GfxTexels t;
    uint32_t a[2];
    uint64_t s[2];
    memcpy(a, b, 8), memcpy(t.region, b + 8, 24), memcpy(s, b + 32, 16);
    t.texview = a[0], t.row_stride = s[0], t.image_stride = s[1];
    uint64_t d = (uint64_t)(t.region[5] > 0 ? t.region[5] : 1), h = (uint64_t)(t.region[4] > 0 ? t.region[4] : 1);
    const NvnTexView *v = r_texview(t.texview);
    uint64_t row = s[0] ? s[0] : (uint64_t)(t.region[3] > 0 ? t.region[3] : 1) * (v && v->L.bpb ? v->L.bpb : 4);
    if (row > SIZE_MAX / h) return fail(r, "invalid %s row stride", "TEXELS");
    uint64_t img = s[1] ? s[1] : row * h;
    uint64_t images = a[1] ? d - 1 : d;
    if (images > (SIZE_MAX - row * h) / img) return fail(r, "invalid %s image stride", "TEXELS");
    uint64_t bytes = img * images + row * h;
    if (a[1]) {
        if (!s[0] || !s[1] || bytes != n - 48) return fail(r, "a TEXELS byte count is wrong%s", "");
        t.host = b + 48;
        r->be->write_texels(&t);
    } else {   // a read: its bytes go nowhere (a capture has no answer to compare them with)
        t.host = calloc(1, bytes);
        if (!t.host) return fail(r, "out of memory for %s", "TEXELS");
        r->be->read_texels(&t);
        free(t.host);
    }
    r->st->texels++;
    return 1;
}

static void present(R *r, const uint8_t *b) {
    GfxPresent p = {.replay = 1};
    int32_t i[6];
    memcpy(&p.window, b, 8), memcpy(&p.frame, b + 8, 8), memcpy(i, b + 16, 24), memcpy(&p.display_ns, b + 40, 8);
    p.texview = (uint32_t)i[0], p.interval = i[5];
    memcpy(p.crop, i + 1, 16);
    if (!r->st->frames) g_clock_offset = (int64_t)p.display_ns - (int64_t)(plat_now_ns() - g_t0);   // first shown now
    if (!r->o->paced) p.display_ns = 0;
    r->be->present(&p);
    r->st->frames++;
}

// doc: docs/dev/reference/replay.md#how-it-works
static int record(R *r, uint32_t type, uint8_t *b, uint32_t n) {
    static const uint8_t minimum[] = {
        [R_POOL] = 32, [R_MAP] = 40, [R_TEXVIEW] = 124, [R_SAMPLER] = 4 + NVN_SAMPLER_STATE_BYTES,
        [R_SHADER] = 52, [R_PROGRAM] = 80, [R_SUBMIT] = 16, [R_MEMORY] = 16, [R_TEXELS] = 48,
        [R_PRESENT] = 48, [R_HOST_WRITE] = 16, [R_DEVICE] = 12, [R_END] = 8,
    };
    if (type < sizeof minimum && n < minimum[type]) return fail(r, "a record is too short%s", "");
    switch (type) {
    case R_NAMES: return names(r, b, n);
    case R_POOL: pool(r, b); break;
    case R_MAP: map(r, b); break;
    case R_TEXVIEW: texview(r, b); break;
    case R_SAMPLER: sampler(r, b); break;
    case R_SHADER: return shader(r, b, n);
    case R_PROGRAM: program(r, b); break;
    case R_SUBMIT: return submit(r, b, n);
    case R_MEMORY: return memory(r, b, n);
    case R_TEXELS: return texels(r, b, n);
    case R_PRESENT: present(r, b); break;
    case R_HOST_WRITE: {
        GfxHostWrite w = {0, 0, "capture"};
        memcpy(&w.gpu, b, 8), memcpy(&w.size, b + 8, 8);
        r->be->host_write(&w);   // its bytes follow as MEMORY records, before the next submission
        break;
    }
    case R_DEVICE: {
        GfxDevice d;
        memcpy(&d, b, 12);
        r->be->device(&d);
        break;
    }
    case R_END: break;
    default: return fail(r, "unknown record type%s (a newer capture?)", "");
    }
    return 1;
}

int replay_run(const char *path, const GfxBackend *be, const ReplayOptions *o, ReplayStats *st, char *why, unsigned cap) {
    R r = {fopen(path, "rb"), be, o, st, NULL, 0, {0}, 0, why, cap};
    memset(st, 0, sizeof *st);
    memset(r.remap, 0xff, sizeof r.remap);
    if (!r.f) return snprintf(why, cap, "cannot open %s", path), 1;
    uint8_t h[16];
    uint32_t version = 0;
    if (fread(h, 1, 16, r.f) != 16 || memcmp(h, "NVNCAP01", 8) || (memcpy(&version, h + 8, 4), version < 1 || version > 3)) {
        fclose(r.f);
        return snprintf(why, cap, "%s is not a capture this build reads (version %u)", path, version), 1;
    }
    g_t0 = plat_now_ns();
    int ok = 1;
    uint32_t rh[2];
    while (ok) {
        size_t got = fread(rh, 1, sizeof rh, r.f);
        if (!got && feof(r.f) && !ferror(r.f)) break;
        if (got != sizeof rh) {
            ok = fail(&r, "%s is cut inside a record header", path);
            break;
        }
        if (rh[1] + 1ull > r.cap) {
            r.cap = rh[1] + 1ull + (rh[1] >> 2);
            uint8_t *more = realloc(r.buf, r.cap);
            if (!more) {
                ok = fail(&r, "out of memory reading %s", path);
                break;
            }
            r.buf = more;
        }
        if (fread(r.buf, 1, rh[1], r.f) != rh[1]) {
            snprintf(why, cap, "%s is cut inside a record", path);
            ok = 0;
            break;
        }
        ok = record(&r, rh[0], r.buf, rh[1]);
        if (rh[0] == R_END || (o->frames && st->frames >= o->frames)) break;
    }
    fclose(r.f);
    free(r.buf);
    be->wait(be->fence(), ~0ull);
    st->seconds = (plat_now_ns() - g_t0) / 1e9;
    rt_log("replay: %llu frames, %llu submissions (%llu commands), %.1f MiB of memory records, %llu waits for the GPU "
           "before memory changed, %llu texel transfers, in %.2f s", (unsigned long long)st->frames,
           (unsigned long long)st->submits, (unsigned long long)st->records, st->memory_bytes / 1048576.0,
           (unsigned long long)st->drains, (unsigned long long)st->texels, st->seconds);
    be->finish();
    return ok ? 0 : 1;
}
