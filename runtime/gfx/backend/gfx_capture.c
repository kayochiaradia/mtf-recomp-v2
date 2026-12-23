// The capture decorator: everything the front end hands the back end, written to a file, then forwarded.
// doc: docs/dev/reference/gfx-backend.md#capture-files
//
// The file is what a back end needs to run the frames again without the game: the command names and signatures,
// every pool and sparse mapping, interned texture view and sampler state, shader (control section and code) and program, every resolved
// submission and present, and the guest memory those submissions read, written before the submission that reads it.
// Memory is written by 4 KiB page, again only when its bytes changed since they were last written: the vertex, index,
// uniform, storage and indirect buffers a submission binds or names, the source of buffer copies, the descriptors
// its texture handles name, and the storage of each texture a descriptor names (once, at its first use, and again
// after its pool was finalized: what the CPU later rewrites in place, outside NVN, is not seen). Record layouts:
// tools/gfx/capture_read.py.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/log.h"
#include "dispatch.h"
#include "gfx_backends.h"
#include "nvn/nvn_ids.h"
#include "nvn/nvn_obj.h"
#include "platform/platform.h"

enum { R_NAMES = 1, R_POOL, R_TEXVIEW, R_SAMPLER, R_SHADER, R_PROGRAM, R_SUBMIT, R_PRESENT, R_MEMORY, R_TEXELS, R_END, R_MAP,
       R_HOST_WRITE, R_DEVICE };
#define CAPTURE_VERSION 3   // 2: R_DEVICE (the device's flags and modes); 3: a shader's own constants in R_SHADER
#define PAGE 4096ull
#define RANGE_CAP (64ull << 20)

static const GfxBackend *g_in;
static FILE *g_f;
static uint64_t g_frames_left, g_frame, g_bytes, g_mem_bytes, g_truncated;
static PlatMutex g_lock;   // the file (objects come from any thread; work comes under the front end's lock)

// ---- writing
static void put(const void *p, uint64_t n) {
    if (n && fwrite(p, 1, n, g_f) != n) rt_fatal("capture: write failed (disk full?)");
    g_bytes += n;
}
static void head(uint32_t type, uint64_t n) {
    uint32_t h[2] = {type, (uint32_t)n};
    if (n > 0xFFFFFFFFull) rt_fatal("capture: a record of %llu bytes", (unsigned long long)n);
    put(h, 8);
}
static int on(void) { return g_f != NULL; }

static void names(void) {
    uint8_t buf[256];
    for (int id = 0; id < NVN_ID_COUNT; id++) {
        const char *sig = nvn_cmd_sig(id), *name = nvn_cmd_name(id);
        if (!sig) continue;
        uint16_t i = (uint16_t)id;
        uint8_t nl = (uint8_t)strlen(name), sl = (uint8_t)strlen(sig);
        memcpy(buf, &i, 2), buf[2] = nl, buf[3] = sl;
        memcpy(buf + 4, name, nl), memcpy(buf + 4 + nl, sig, sl);
        head(R_NAMES, 4u + nl + sl);
        put(buf, 4u + nl + sl);
    }
}

// ---- guest memory by page, written when its bytes changed
typedef struct { uint64_t page, hash; int stale; } Seen;   // stale: its pool was finalized, written again at next use
static Seen *g_seen;
static uint64_t g_seen_cap, g_seen_n;

static uint64_t hash_bytes(const uint8_t *p, uint64_t n) {
    uint64_t h = 0x9E3779B97F4A7C15ull ^ n, w;
    uint64_t i = 0;
    for (; i + 8 <= n; i += 8) memcpy(&w, p + i, 8), h = (h ^ w) * 0xff51afd7ed558ccdull, h ^= h >> 32;
    for (; i < n; i++) h = (h ^ p[i]) * 0x100000001b3ull;
    return h;
}

static Seen *seen_slot(uint64_t page) {
    if ((g_seen_n + 1) * 2 > g_seen_cap) {
        uint64_t cap = g_seen_cap ? g_seen_cap * 2 : 1 << 16;
        Seen *t = calloc(cap, sizeof *t);
        if (!t) rt_fatal("capture: out of host memory");
        for (uint64_t i = 0; i < g_seen_cap; i++)
            if (g_seen[i].page) {
                uint64_t j = (g_seen[i].page / PAGE * 0x9E3779B97F4A7C15ull) & (cap - 1);
                while (t[j].page) j = (j + 1) & (cap - 1);
                t[j] = g_seen[i];
            }
        free(g_seen);
        g_seen = t, g_seen_cap = cap;
    }
    uint64_t j = (page / PAGE * 0x9E3779B97F4A7C15ull) & (g_seen_cap - 1);
    while (g_seen[j].page && g_seen[j].page != page) j = (j + 1) & (g_seen_cap - 1);
    if (!g_seen[j].page) g_seen[j].page = page, g_seen_n++;
    return &g_seen[j];
}

static void memory(uint64_t gpu, uint64_t size) {
    uint64_t avail;
    uint8_t *host = gfx_gpu_to_host(gpu, &avail);
    if (!host || !size) return;
    if (size > avail) size = avail;
    if (size > RANGE_CAP) size = RANGE_CAP, g_truncated++;
    for (uint64_t at = gpu & ~(PAGE - 1); at < gpu + size; at += PAGE) {
        uint64_t lo = at < gpu ? gpu : at, hi = at + PAGE < gpu + size ? at + PAGE : gpu + size;
        uint64_t pool_left;
        uint8_t *p = gfx_gpu_to_host(at, &pool_left);
        if (p) lo = at, hi = at + (pool_left < PAGE ? pool_left : PAGE);   // the whole page, inside its pool
        else p = host + (lo - gpu);
        uint64_t h = hash_bytes(p, hi - lo);
        Seen *s = seen_slot(at);
        if (s->hash == h && !s->stale) continue;
        s->hash = h, s->stale = 0;
        uint64_t rec[2] = {lo, hi - lo};
        head(R_MEMORY, 16 + (hi - lo));
        put(rec, 16), put(p, hi - lo);
        g_mem_bytes += hi - lo;
    }
}

// ---- what a submission reads
static uint64_t g_tex_pool, g_tex_count, g_samp_pool, g_samp_count;
static uint8_t *g_tex_done;   // texture views whose storage was written
static uint64_t g_tex_done_cap;

static void texture_storage(uint32_t view) {
    if (view >= g_tex_done_cap) {
        uint64_t cap = g_tex_done_cap ? g_tex_done_cap : 4096;
        while (cap <= view) cap *= 2;
        if (!(g_tex_done = realloc(g_tex_done, cap))) rt_fatal("capture: out of host memory");
        memset(g_tex_done + g_tex_done_cap, 0, cap - g_tex_done_cap);
        g_tex_done_cap = cap;
    }
    if (g_tex_done[view]) return;
    g_tex_done[view] = 1;
    const NvnTexView *v = gfx_texview(view);
    if (v) memory(v->gpu, v->L.size);
}

static void handle(uint64_t h) {   // a texture or image handle: id | sampler << 20
    uint64_t id = h & 0xFFFFF, sid = (h >> 20) & 0xFFF;
    if (g_tex_pool && id < g_tex_count) {
        memory(g_tex_pool + id * 32, 32);
        const NvnDescriptor *d = (const NvnDescriptor *)(const void *)gfx_gpu_to_host(g_tex_pool + id * 32, NULL);
        if (d && (d->magic == NVN_DESC_TEXTURE || d->magic == NVN_DESC_IMAGE)) texture_storage(d->desc);
    }
    if (g_samp_pool && sid && sid < g_samp_count) memory(g_samp_pool + sid * 32, 32);
}

static uint64_t index_bytes(int64_t type, int64_t count) { return (uint64_t)count << (type == 2 ? 2 : type == 1 ? 1 : 0); }

static void reads(const NvnOp *op) {
    const uint64_t *w = NVN_OP_WORDS(op);
    switch (op->proc) {
    case NVN_ID_nvnCommandBufferSetTexturePool: g_tex_pool = w[0], g_tex_count = w[1]; break;
    case NVN_ID_nvnCommandBufferSetSamplerPool: g_samp_pool = w[0], g_samp_count = w[1]; break;
    case NVN_ID_nvnCommandBufferBindVertexBuffer: memory(w[1], w[2]); break;   // i I(address) I(size)
    case NVN_ID_nvnCommandBufferBindVertexBuffers:   // i(first) i(count) a16{address, size}
        for (uint64_t i = 0; i < w[1]; i++) memory(w[2 + 2 * i], w[3 + 2 * i]);
        break;
    case NVN_ID_nvnCommandBufferBindUniformBuffer: case NVN_ID_nvnCommandBufferBindStorageBuffer:
        memory(w[2], w[3]);   // i(stage) i(index) I(address) I(size)
        break;
    case NVN_ID_nvnCommandBufferBindUniformBuffers: case NVN_ID_nvnCommandBufferBindUniformBuffersDeferred:
    case NVN_ID_nvnCommandBufferBindStorageBuffers: case NVN_ID_nvnCommandBufferBindStorageBuffersDeferred:
        for (uint64_t i = 0; i < w[2]; i++) memory(w[3 + 2 * i], w[4 + 2 * i]);   // i i i(count) a16
        break;
    case NVN_ID_nvnCommandBufferBindTexture: case NVN_ID_nvnCommandBufferBindImage: handle(w[2]); break;
    case NVN_ID_nvnCommandBufferBindTextures: case NVN_ID_nvnCommandBufferBindTexturesDeferred:
    case NVN_ID_nvnCommandBufferBindImages: case NVN_ID_nvnCommandBufferBindImagesDeferred:
        for (uint64_t i = 0; i < w[2]; i++) handle(w[3 + i]);
        break;
    case NVN_ID_nvnCommandBufferDrawElements: case NVN_ID_nvnCommandBufferDrawElementsBaseVertex:
    case NVN_ID_nvnCommandBufferDrawElementsInstanced:   // i(mode) i(type) i(count) I(indices) ...
        memory(w[3], index_bytes((int64_t)w[1], (int64_t)w[2]));
        break;
    case NVN_ID_nvnCommandBufferDrawArraysIndirect: memory(w[1], 16); break;
    case NVN_ID_nvnCommandBufferDrawElementsIndirect: memory(w[3], 20); break;
    case NVN_ID_nvnCommandBufferDispatchComputeIndirect: memory(w[0], 12); break;
    case NVN_ID_nvnCommandBufferCopyBufferToBuffer: memory(w[0], w[2]); break;
    default: break;
    }
}

// ---- the decorator
#define FORWARD(call) do { if (g_in) g_in->call; } while (0)

static GfxDevice g_device;   // the last one: written at the start of the file too (the device comes first)

static void c_device(const GfxDevice *d) {
    plat_mutex_lock(&g_lock);
    g_device = *d;
    if (on()) head(R_DEVICE, 12), put(d, 12);   // flags, depth mode, window origin
    plat_mutex_unlock(&g_lock);
    g_in->device(d);
}

// doc: docs/dev/reference/gfx-backend.md#capture-files
// A finalized pool's addresses may come back with a new pool (the game's heap, the GPU window's ranges used again): its
// pages are written again at their next use even when their bytes hash the same (the replay gives the new pool new,
// zeroed memory), and so is the storage of every texture view in it.
static void forget_range(uint64_t gpu, uint64_t size) {   // g_lock held
    for (uint64_t i = 0; i < g_seen_cap; i++)
        if (g_seen[i].page && g_seen[i].page >= (gpu & ~(PAGE - 1)) && g_seen[i].page < gpu + size)
            g_seen[i].stale = 1;
    for (uint64_t id = 0; id < g_tex_done_cap; id++) {
        const NvnTexView *v = g_tex_done[id] ? gfx_texview((uint32_t)id) : NULL;
        if (v && v->gpu >= gpu && v->gpu - gpu < size) g_tex_done[id] = 0;
    }
}

static void c_pool(const GfxPool *p, int alive) {
    plat_mutex_lock(&g_lock);
    if (on()) {
        uint64_t r[3] = {p->serial, p->gpu, p->size};
        uint32_t f[2] = {p->flags, (uint32_t)alive};
        head(R_POOL, 32), put(r, 24), put(f, 8);
        if (!alive && p->gpu) forget_range(p->gpu, p->size);
    }
    plat_mutex_unlock(&g_lock);
    g_in->pool(p, alive);
}

static void c_map(const GfxMap *m) {
    plat_mutex_lock(&g_lock);
    if (on()) head(R_MAP, 40), put(m, 40);   // pool, gpu, physical pool, physical offset, size
    plat_mutex_unlock(&g_lock);
    g_in->map(m);
}

static void c_texview(uint32_t id, const NvnTexView *v) {
    plat_mutex_lock(&g_lock);
    if (on()) {
        int32_t i[25] = {(int32_t)id, v->d.target, v->d.format, v->d.flags, v->d.samples, (int32_t)v->d.width,
                         (int32_t)v->d.height, (int32_t)v->d.depth, (int32_t)v->d.levels, (int32_t)v->d.stride,
                         v->target, v->format, v->ds_mode, v->swizzle[0], v->swizzle[1], v->swizzle[2], v->swizzle[3],
                         (int32_t)v->base_level, (int32_t)v->num_levels, (int32_t)v->min_layer, (int32_t)v->num_layers,
                         (int32_t)v->L.bpb, v->L.tile_h | v->L.tile_d << 8 | v->L.linear << 16, (int32_t)v->L.layers,
                         (int32_t)v->L.align};
        uint64_t q[3] = {v->gpu, v->L.size, v->L.layer_size};
        head(R_TEXVIEW, sizeof i + sizeof q), put(i, sizeof i), put(q, sizeof q);
    }
    plat_mutex_unlock(&g_lock);
    g_in->texview(id, v);
}

// A registration is not recorded (a capture's replay has none): forwarded only.
static void c_texture_registered(uint32_t id, const NvnTexView *v) {
    if (g_in->texture_registered) g_in->texture_registered(id, v);
}

static void c_sampler(uint32_t id, const uint8_t *s) {
    plat_mutex_lock(&g_lock);
    if (on()) head(R_SAMPLER, 4 + NVN_SAMPLER_STATE_BYTES), put(&id, 4), put(s, NVN_SAMPLER_STATE_BYTES);
    plat_mutex_unlock(&g_lock);
    g_in->sampler(id, s);
}

static void c_shader(const GfxShader *s) {
    plat_mutex_lock(&g_lock);
    if (on()) {
        uint64_t id = s->id;
        int32_t st[3] = {s->stage, (int32_t)s->control_size, (int32_t)s->code_size};
        head(R_SHADER, 8 + 12 + 32 + s->control_size + s->code_size + s->c1_size);   // the constants: the rest
        put(&id, 8), put(st, 12), put(s->key, 32), put(s->control, s->control_size), put(s->code, s->code_size);
        if (s->c1_size) put(s->c1, s->c1_size);
    }
    plat_mutex_unlock(&g_lock);
    g_in->shader(s);
}

static void c_program(const GfxProgram *p, int alive) {
    plat_mutex_lock(&g_lock);
    if (on()) {
        uint32_t m[2] = {p->stage_mask, (uint32_t)alive};
        head(R_PROGRAM, 8 + 8 + 64), put(&p->serial, 8), put(m, 8), put(p->shader, 64);
    }
    plat_mutex_unlock(&g_lock);
    g_in->program(p, alive);
}

static void c_submit(const GfxSubmit *s) {
    plat_mutex_lock(&g_lock);
    if (on()) {
        for (const uint8_t *p = s->s.ops, *end = s->s.ops + s->s.bytes; p < end; p += ((const NvnOp *)p)->words * 8u)
            reads((const NvnOp *)p);
        uint32_t n[2] = {s->s.count, 0};
        head(R_SUBMIT, 16 + s->s.bytes), put(&s->queue, 8), put(n, 8), put(s->s.ops, s->s.bytes);
    }
    plat_mutex_unlock(&g_lock);
    g_in->submit(s);
}

static void finish_file(void) {   // g_lock held
    if (!on()) return;
    head(R_END, 8), put(&g_frame, 8);
    fclose(g_f), g_f = NULL;
    rt_log("capture: %llu frames, %.1f MiB (%.1f MiB of guest memory), %llu ranges cut at 64 MiB",
           (unsigned long long)g_frame, g_bytes / 1048576.0, g_mem_bytes / 1048576.0, (unsigned long long)g_truncated);
}

static void c_present(const GfxPresent *p) {
    plat_mutex_lock(&g_lock);
    if (on()) {
        uint64_t a[2] = {p->window, p->frame};
        int32_t b[6] = {(int32_t)p->texview, p->crop[0], p->crop[1], p->crop[2], p->crop[3], p->interval};
        head(R_PRESENT, 16 + 24 + 8), put(a, 16), put(b, 24), put(&p->display_ns, 8);
        if (++g_frame >= g_frames_left) finish_file();
    }
    plat_mutex_unlock(&g_lock);
    g_in->present(p);
}

static void texels(const GfxTexels *t, int write) {
    plat_mutex_lock(&g_lock);
    if (on()) {
        const NvnTexView *v = gfx_texview(t->texview);
        uint64_t w = (uint64_t)(t->region[3] > 0 ? t->region[3] : 1), h = (uint64_t)(t->region[4] > 0 ? t->region[4] : 1);
        uint64_t d = (uint64_t)(t->region[5] > 0 ? t->region[5] : 1), bpb = v && v->L.bpb ? v->L.bpb : 4;
        uint64_t row = t->row_stride ? t->row_stride : w * bpb, img = t->image_stride ? t->image_stride : row * h;
        uint64_t n = write ? img * (d - 1) + row * h : 0;
        uint32_t a[2] = {t->texview, (uint32_t)write};
        uint64_t s[2] = {row, img};
        head(R_TEXELS, 8 + 24 + 16 + n), put(a, 8), put(t->region, 24), put(s, 16), put(t->host, n);
    }
    plat_mutex_unlock(&g_lock);
}
// A host write: the record {gpu, size}, then the range's changed pages as R_MEMORY records, so a replay has the
// picture before the submission that samples it.
static void c_host_write(const GfxHostWrite *w) {
    plat_mutex_lock(&g_lock);
    if (on()) {
        uint64_t rec[2] = {w->gpu, w->size};
        head(R_HOST_WRITE, 16), put(rec, 16);
        memory(w->gpu, w->size);
    }
    plat_mutex_unlock(&g_lock);
    g_in->host_write(w);
}
static void c_read_texels(const GfxTexels *t) { texels(t, 0), g_in->read_texels(t); }
static void c_write_texels(const GfxTexels *t) { texels(t, 1), g_in->write_texels(t); }
static uint64_t c_fence(void) { return g_in->fence(); }
static uint64_t c_completed(void) { return g_in->completed(); }
static int c_wait(uint64_t v, uint64_t t) { return g_in->wait(v, t); }
static uint64_t c_released(void) { return g_in->released(); }
static int c_wait_released(uint64_t v, uint64_t t) { return g_in->wait_released(v, t); }
static uint64_t c_present_cost(void) { return g_in->present_cost ? g_in->present_cost() : 0; }

static void c_finish(void) {
    if (plat_mutex_trylock(&g_lock)) {   // a fatal error inside a capture write holds the lock: the file stays cut
        finish_file();
        plat_mutex_unlock(&g_lock);
    }
    FORWARD(finish());
}

static GfxBackend g_cap = {
    .name = "capture",
    .device = c_device, .pool = c_pool, .map = c_map, .texview = c_texview, .texture_registered = c_texture_registered,
    .sampler = c_sampler, .shader = c_shader, .program = c_program,
    .submit = c_submit, .fence = c_fence, .completed = c_completed, .wait = c_wait,
    .released = c_released, .wait_released = c_wait_released, .present = c_present,
    .read_texels = c_read_texels, .write_texels = c_write_texels, .host_write = c_host_write, .finish = c_finish,
    .present_cost = c_present_cost,
};

const GfxBackend *gfx_capture_wrap(const GfxBackend *inner, const char *path, uint64_t frames) {
    g_in = inner, g_frames_left = frames;
    if (!(g_f = fopen(path, "wb"))) rt_fatal("capture: cannot write %s", path);
    static const char magic[8] = {'N', 'V', 'N', 'C', 'A', 'P', '0', '1'};
    uint32_t v[2] = {CAPTURE_VERSION, 0};
    put(magic, 8), put(v, 8);
    names();
    if (g_device.flags || g_device.depth_mode || g_device.window_origin) head(R_DEVICE, 12), put(&g_device, 12);
    rt_log("capture: the first %llu frames to %s", (unsigned long long)frames, path);
    return &g_cap;
}
