// The descriptor set of a draw or a dispatch: constant banks, storage buffers, textures and images as the console's
// driver would have them. doc: docs/dev/reference/vk-backend.md#banks-and-descriptors
//
// What the shader reads where (sm86-interface.md, docs/dev/reference/vk-backend.md#driver-banks):
//   bank 0, graphics: the driver's segment; the storage buffers' {address, size} at 0x110 + 16 k (vertex) and
//     0x510 + 16 k (fragment), 2047.0 at 0x610 (measured), the base instance at 0x644 (read as gl_BaseInstance)
//   bank 0, compute (NVN2): group counts at 4, 8, 12; from 0x10 the push words, then 16-byte uniform and storage
//     entries {address, size}, then 8-byte texture, separate texture, separate sampler and image handles, in counts
//     the control section gives (+0xa9, +0xb1..+0xb6; +0xba the total, checked here)
//   bank 1: the shader's inline constants (control +0x3c size, +0x40 offset in the code)
//   bank 2, graphics: texture handles at 0x20 + 8 k, image handles at 0x120 + 8 k, separate textures at 0x168 + 8 k,
//     separate samplers at 0x568 + 8 k, per stage
//   bank 3 + k: the uniform buffer bound at slot k of the stage
// A texture handle is texture id | sampler id << 20: the 32-byte descriptors this runtime writes into the game's
// texture and sampler pools (nvn_descpool.c) name the interned texture view and sampler state.
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "nvn/nvn_obj.h"
#include "vk_exec.h"
#include "vk_court.h"
#include "vk_light.h"
#include "vk_scene.h"
#include "vk_scale.h"
#include "vk_objects.h"
#include "vk_pass_stats.h"
#include "vk_temporal.h"
#include "vk_view_pass.h"

enum { BANK_BYTES = 0x1000 };
// Written by the replay thread only. Each new VkRec invalidates the associated buffers without clearing these bytes.
static uint8_t bank_snapshot[8][0x670];

typedef struct {
    VkDescriptorBufferInfo buf[6 * VK_STAGE_BINDINGS];
    VkDescriptorImageInfo img[6 * VK_STAGE_BINDINGS];
    VkWriteDescriptorSet w[6 * VK_STAGE_BINDINGS];
    VkTex *prep[6 * VK_STAGE_BINDINGS];
    VkTex *written[6 * VK_STAGE_BINDINGS];
    uint32_t n, nprep, nwritten;
    uint8_t c0[BANK_BYTES];
    uint32_t base_instance;
    int c0_made;
} Binds;

// Only the replay thread records guest commands. A new VkRec has no recorded descriptor layout, so its first bind
// replaces every slot even if Vulkan reuses the command buffer handle. Compute uses a separate bind point.
static union {
    VkDescriptorBufferInfo buf;
    VkDescriptorImageInfo img;
} recorded[6 * VK_STAGE_BINDINGS];

// doc: docs/dev/reference/vk-backend.md#banks-and-descriptors
static uint32_t changed_bindings(VkRec *r, const VkPipe *p, Binds *b) {
    uint32_t changed = 0;
    int same = r->descriptor_layout == p->layout;
    for (uint32_t i = 0; i < b->n; i++) {
        VkWriteDescriptorSet *w = &b->w[i];
        if (w->pBufferInfo) {
            const VkDescriptorBufferInfo *v = w->pBufferInfo;
            if (same && v->buffer == recorded[i].buf.buffer && v->offset == recorded[i].buf.offset &&
                v->range == recorded[i].buf.range) continue;
            recorded[i].buf = *v;
        } else {
            const VkDescriptorImageInfo *v = w->pImageInfo;
            if (same && v->sampler == recorded[i].img.sampler && v->imageView == recorded[i].img.imageView &&
                v->imageLayout == recorded[i].img.imageLayout) continue;
            recorded[i].img = *v;
        }
        // An ordinary descriptor set is freshly allocated when any slot changes and needs every write.
        if (p->push_descriptors && changed != i) b->w[changed] = *w;
        changed++;
    }
    r->descriptor_layout = p->layout;
    r->graphics_writes += b->n;
    if (p->push_descriptors || !changed) r->saved_writes += b->n - changed;
    r->reused_sets += !changed;
    return changed;
}

static uint64_t rd64(const uint8_t *b, uint32_t at) {
    uint64_t v = 0;
    if (at + 8 <= BANK_BYTES) memcpy(&v, b + at, 8);
    return v;
}
static uint32_t rd32(const uint8_t *b, uint32_t at) {
    uint32_t v = 0;
    if (at + 4 <= BANK_BYTES) memcpy(&v, b + at, 4);
    return v;
}
static void put_range(uint8_t *b, uint32_t at, VkRange r) {
    if (at + 16 > BANK_BYTES) return;
    uint32_t size = (uint32_t)(r.size > 0xffffffffu ? 0xffffffffu : r.size);
    memcpy(b + at, &r.addr, 8), memcpy(b + at + 8, &size, 4);
}

// The banks the driver writes for a stage (graphics: one bank 0 for all stages, a bank 2 per stage).
static const uint8_t *bank0(Binds *B) {
    if (B->c0_made) return B->c0;
    B->c0_made = 1;
    memset(B->c0, 0, sizeof B->c0);
    for (int k = 0; k < 16; k++) put_range(B->c0, 0x110 + 16 * k, g_st.ssbo[0][k]), put_range(B->c0, 0x510 + 16 * k, g_st.ssbo[1][k]);
    float f = 2047.0f;
    memcpy(B->c0 + 0x610, &f, 4), memcpy(B->c0 + 0x644, &B->base_instance, 4);
    return B->c0;
}

static int compute_bank(Binds *B, const VkShader *s, const uint32_t g[3]) {
    memset(B->c0, 0, sizeof B->c0);
    memcpy(B->c0 + 4, g, 12);
    uint32_t at = 0x10 + ((s->cs.push_words * 4u + 15u) & ~15u);
    for (int k = 0; k < s->cs.ubo; k++, at += 16) put_range(B->c0, at, g_st.ubo[5][k]);
    for (int k = 0; k < s->cs.ssbo; k++, at += 16) put_range(B->c0, at, g_st.ssbo[5][k]);
    for (int k = 0; k < s->cs.tex; k++, at += 8) memcpy(B->c0 + at, &g_st.texture_bank[5].tex[k < 32 ? k : 31], 4);
    for (int k = 0; k < s->cs.sep_tex; k++, at += 8) memcpy(B->c0 + at, &g_st.texture_bank[5].sep_tex[k < 128 ? k : 127], 4);
    for (int k = 0; k < s->cs.sep_smp; k++, at += 8) memcpy(B->c0 + at, &g_st.texture_bank[5].sep_smp[k < 32 ? k : 31], 4);
    for (int k = 0; k < s->cs.img; k++, at += 8) memcpy(B->c0 + at, &g_st.texture_bank[5].img[k < 8 ? k : 7], 4);
    uint16_t total = 0;
    if (s->control_size > 0xbb) memcpy(&total, s->control + 0xba, 2);
    if (total && total != at)
        vk_exec_once(s->key, "vk exec: compute shader %.16s: its bank-0 table is %u bytes, the counts give %u: its "
                     "handles may be read from the wrong place", s->key, total, at);
    return 1;
}

// ---- buffers
static void add_buffer(Binds *B, const VkBinding *b, VkDescriptorType t, VkBuffer buf, VkDeviceSize off, VkDeviceSize range) {
    uint32_t i = B->n++;
    B->buf[i] = (VkDescriptorBufferInfo){buf, off, range};
    B->w[i] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, VK_NULL_HANDLE, b->binding, 0, 1, t,
                                     NULL, &B->buf[i], NULL};
}

static void zero_buffer(Binds *B, const VkBinding *b, VkDescriptorType t) {
    VkDeviceSize n;
    VkBuffer z = vk_pool_zero(&n);
    VkDeviceSize lim = t == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER ? g_vk.caps.limits.maxUniformBufferRange : n;
    add_buffer(B, b, t, z, 0, n < lim ? n : lim);
}

// Bank data the back end makes (driver banks, inline constants, viewport corrections): copied to the job's arena.
static void arena_bank(VkRec *r, Binds *B, const VkBinding *b, const void *data, uint32_t size, int slot) {
    VkDescriptorType t = b->kind == VKB_BANK_WORDS ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    uint32_t n = size > b->bank_need ? size : b->bank_need;
    n = (n + 15) & ~15u;
    uint32_t lim = t == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER ? g_vk.caps.limits.maxUniformBufferRange
                                                          : g_vk.caps.limits.maxStorageBufferRange;
    if (n > lim) {
        vk_exec_once("bank range", "vk exec: a driver or inline bank of %u bytes is bound as %u: this GPU's %s range "
                     "(the shader sees no byte past it)", n, lim, t == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER ? "uniform" : "storage");
        n = lim;
    }
    uint32_t copied = size < n ? size : n;
    if (slot >= 0) {
        const VkDescriptorBufferInfo *last = &r->driver_bank[slot];
        r->bank_requests++;
        if (last->buffer && last->range == n && !memcmp(bank_snapshot[slot], data, copied)) {
            r->bank_hits++;
            r->bank_bytes_saved += n;
            add_buffer(B, b, t, last->buffer, last->offset, n);
            return;
        }
    }
    VkBuffer buf;
    VkDeviceSize off;
    uint8_t *p = vk_arena_get(r->job->banks, n, 256, &buf, &off);
    memcpy(p, data, copied);
    if (n > size) memset(p + size, 0, n - size);
    add_buffer(B, b, t, buf, off, n);
    if (slot >= 0) {
        memcpy(bank_snapshot[slot], data, copied); // never read back a mapped upload
        r->driver_bank[slot] = B->buf[B->n - 1];
    }
}

// Guest memory [addr, addr + size) as a uniform or storage buffer.
// doc: docs/dev/reference/vk-caps.md#uniform-range
static int guest_buffer(VkRec *r, Binds *B, const VkBinding *b, VkDescriptorType t, VkRange g,
                        const char *what, int vertex_bank) {
    if (!g.addr || !g.size) {
        if (b->kind == VKB_STORAGE) vk_exec_once(what, "vk exec: %s: storage buffer address 0: a buffer of zeros instead", what);
        zero_buffer(B, b, t);
        return 1;
    }
    VkSpan s;
    if (!(b->written ? vk_pool_span(g.addr, g.size, &s) : vk_pool_read(g.addr, g.size, &s))) {
        vk_exec_once(what, "vk exec: %s at GPU %#llx is in no memory pool: zeros instead", what, (unsigned long long)g.addr);
        zero_buffer(B, b, t);
        return 1;
    }
    if (vertex_bank && vk_scene_on && !b->written) vk_scene_vertex_bank(b->bank, &s);
    VkDeviceSize range = g.size < s.avail ? g.size : s.avail;
    VkDeviceSize align = t == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER ? g_vk.caps.limits.minUniformBufferOffsetAlignment
                                                                : g_vk.caps.limits.minStorageBufferOffsetAlignment;
    if (t == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER && range > g_vk.caps.limits.maxUniformBufferRange) {
        vk_exec_once("uniform range", "vk exec: %s at GPU %#llx binds %llu bytes as a uniform buffer: cut to this GPU's "
                     "range of %u (the shader sees no byte past it; said once)", what, (unsigned long long)g.addr,
                     (unsigned long long)range, g_vk.caps.limits.maxUniformBufferRange);
        range = g_vk.caps.limits.maxUniformBufferRange;
    }
    if (s.off % align) {
        if (b->written) {
            vk_exec_once(what, "vk exec: %s at GPU %#llx is not %llu-aligned for this GPU and is written: draw skipped",
                         what, (unsigned long long)g.addr, (unsigned long long)align);
            return 0;
        }
        VkBuffer buf;
        VkDeviceSize off;
        void *p = vk_arena_get(r->job->banks, range, 256, &buf, &off);
        memcpy(p, s.host, range);   // read-only: a copy at submit-record time
        add_buffer(B, b, t, buf, off, range);
        return 1;
    }
    if (b->written) vk_pool_wrote(g.addr, range);
    add_buffer(B, b, t, s.buf, s.off, range);
    return 1;
}

static int bind_bank(VkRec *r, Binds *B, const VkShader *s, const VkBinding *b, int stage) {
    VkDescriptorType t = b->kind == VKB_UNIFORM_BANK ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    if (b->bank == 0) return arena_bank(r, B, b, bank0(B), stage == 5 ? 0x400 : 0x650,
                                        stage == 5 ? -1 : 0), 1;
    if (b->bank == 1) {
        if (!s->c1) zero_buffer(B, b, t);
        else if (r->inline_bank[stage].binding == b) {
            VkDescriptorBufferInfo v = r->inline_bank[stage].buffer;
            add_buffer(B, b, t, v.buffer, v.offset, v.range);
        } else {
            arena_bank(r, B, b, s->c1, s->c1_size, -1);
            r->inline_bank[stage].binding = b;   // belongs to this immutable VkShader, including its range and type
            r->inline_bank[stage].buffer = B->buf[B->n - 1];
        }
        return 1;
    }
    if (b->bank == 2 && stage != 5)
        return arena_bank(r, B, b, g_st.texture_bank[stage].bytes, 0x670, 1 + stage), 1;
    if (vk_scene_on && (b->bank == 4 || b->bank == 5) && stage < 5) {
        uint8_t camera[1024];
        if (vk_scale_camera(r, b, g_st.ubo[stage][b->bank - 3], camera)) {
            arena_bank(r, B, b, camera, (unsigned)g_st.ubo[stage][b->bank - 3].size, 7);
            return 1;
        }
    }
    if (b->bank >= 3 && b->bank < 3 + 18)
        return guest_buffer(r, B, b, t, g_st.ubo[stage][b->bank - 3], "uniform buffer", stage == 0);
    vk_exec_once(s->key, "vk exec: shader %.16s reads bank %u, which this back end does not fill: zeros", s->key, b->bank);
    zero_buffer(B, b, t);
    return 1;
}

// ---- textures and images
static const uint8_t *pool_entry(uint64_t pool, uint64_t count, uint32_t id, uint32_t magic, uint32_t magic2, uint32_t *desc) {
    if (!pool || id >= count) return NULL;
    uint64_t avail;
    const uint8_t *e = gfx_gpu_to_host(pool + 32ull * id, &avail);
    if (!e || avail < 8) return NULL;
    uint32_t m;
    memcpy(&m, e, 4), memcpy(desc, e + 4, 4);
    return m == magic || (magic2 && m == magic2) ? e : NULL;
}

// The view of a texture id for a binding's type, asked of vk_tex.c once a recording: its lock, and a search by the
// type's name. Images leave its tables only between recordings (vk_tex_gc.c), so a view found stays until this one ends.
// doc: docs/dev/reference/vk-backend.md#kept-between-draws
static const VkTexView *view_of(const VkRec *r, uint32_t id, const VkBinding *b) {
    enum { SLOTS = 512 };
    static struct { uint64_t recording; const VkBinding *b; const VkTexView *v; uint32_t id; } kept[SLOTS];
    const char *what = b->kind == VKB_IMAGE ? "image" : "texture";
    int mode = g_keep[KEEP_TEXTURES].mode, slot = id % SLOTS;
    if (!mode || !r->serial) return vk_tex_view(id, b->type, what);
    // the recording first: a binding of an earlier start of the back end is never read
    int found = kept[slot].recording == r->serial && kept[slot].id == id &&
                (kept[slot].b == b || !strcmp(kept[slot].b->type, b->type));
    if (vk_exec_keep(KEEP_TEXTURES, found)) return kept[slot].v;
    const VkTexView *v = vk_tex_view(id, b->type, what);
    if (found && kept[slot].v != v) vk_exec_keep_wrong(KEEP_TEXTURES);
    kept[slot].recording = v ? r->serial : 0;   // none: asked again, as vk_tex.c may have it later
    kept[slot].b = b, kept[slot].v = v, kept[slot].id = id;
    return v;
}

static void add_image(Binds *B, const VkBinding *b, VkDescriptorType t, const VkTexView *v, VkSampler smp) {
    uint32_t i = B->n++;
    VkImageView view = vk_scene_on && t == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER ? vk_scale_sample(v) : v->view;
    B->img[i] = (VkDescriptorImageInfo){smp, view, VK_IMAGE_LAYOUT_GENERAL};
    B->w[i] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, VK_NULL_HANDLE, b->binding, 0, 1, t,
                                     &B->img[i], NULL, NULL};
    if (v->tex) {
        B->prep[B->nprep++] = v->tex;
        if (t == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE && b->written) B->written[B->nwritten++] = v->tex;   // not a read-only input
    }
}

// A handle whose pool entry holds no descriptor of this runtime: logged once per pool and id, with the entry's bytes
// (zeros: never registered there; other bytes: the game's own, or a descriptor of another kind).
static void unregistered(const VkShader *s, const VkBinding *b, uint32_t h, int image) {
    uint32_t tid = h & 0xfffff, e[4] = {0};
    uint64_t avail = 0;
    const uint8_t *m = tid < g_st.tex_count ? gfx_gpu_to_host(g_st.tex_pool + 32ull * tid, &avail) : NULL;
    if (m && avail >= 16) memcpy(e, m, 16);
    char what[24];
    snprintf(what, sizeof what, "tex %llx %x", (unsigned long long)(g_st.tex_pool & 0xffffffffffull), tid);
    vk_exec_once(what, "vk exec: shader %.16s: handle %#x (binding %u) names no registered %s: a texture of zeros "
                 "(texture pool %#llx, %llu entries; entry %u: %08x %08x %08x %08x)", s->key, h, b->binding,
                 image ? "image" : "texture", (unsigned long long)g_st.tex_pool, (unsigned long long)g_st.tex_count, tid,
                 e[0], e[1], e[2], e[3]);
}

// A texture the draw reads that is also one of its targets. Its own colour pixels are read from a copy; the depth it
// tests without writing may be read as it is. What is left (another level or layer of the same image, depth that is
// written) is logged once per shader. doc: docs/dev/reference/vk-backend.md#a-draw-that-reads-its-own-target
static VkImageView own_target(VkRec *r, const VkShader *s, const VkTexView *v) {
    if (!v->tex) return VK_NULL_HANDLE;
    for (int i = 0; i < g_st.nrt; i++) {
        const VkTexView *t = r->color[i];
        if (!t || t->tex != v->tex) continue;
        if (vk_feedback_same(v, t)) return vk_feedback_view(r, v, t);
        if (v->base_level < t->base_level + 1 && t->base_level < v->base_level + v->levels)
            vk_exec_once(s->key, "vk exec: shader %.16s samples levels %u to %u of its own colour target (level %u)",
                         s->key, v->base_level, v->base_level + v->levels - 1, t->base_level);
    }
    if (r->depth && r->depth->tex == v->tex && vk_state_field(VKS_DS_DEPTH_TEST, g_st.ds) &&
        vk_state_field(VKS_DS_DEPTH_WRITE, g_st.ds))
        vk_exec_once(s->key, "vk exec: shader %.16s reads the depth its draw writes", s->key);
    return VK_NULL_HANDLE;
}

static void bind_texture(VkRec *r, Binds *B, const VkShader *s, const VkBinding *b, int stage) {
    const uint8_t *bank = b->bank == 2 ? g_st.texture_bank[stage].bytes : bank0(B);
    uint32_t h = rd32(bank, b->byte), tid = h & 0xfffff, sid = h >> 20, view = 0, sdesc = 0;
    int image = b->kind == VKB_IMAGE;
    const VkTexView *v = NULL;
    if (pool_entry(g_st.tex_pool, g_st.tex_count, tid, image ? NVN_DESC_IMAGE : NVN_DESC_TEXTURE,
                   image ? NVN_DESC_TEXTURE : 0, &view))
        v = view_of(r, view, b);
    else if (h)
        unregistered(s, b, h, image);
    if (r->observe_views) {
        if (!v || image || r->view_sample || v->layers != 1 || v->levels != 1 || v->samples != 1)
            vk_view_refuse(VIEW_ATTACHMENT);
        r->view_sample = v;
    }
    if (s->scene_post && b->binding == VK_STAGE_BINDINGS + 1 && v && !v->base_level && !v->base_layer &&
        v->samples == 1 && v->layers == 1 && v->format == VK_FORMAT_B10G11R11_UFLOAT_PACK32)
        r->post_input = v->image;
    if (stage == 5 && v) vk_light_bound(r, v, image && b->written);   // frame-pipeline.md#light-replay
    // the census's stale reads: a draw binds only when it runs; a dispatch of a step without a picture that would read
    // one is left out (vk_light_dispatch)
    if (vk_light_census && v && !(image && b->written) && (stage != 5 || !r->light)) vk_light_read(r, v);
    if (vk_temporal_active && !image) vk_temporal_sample(v);
    if (vk_scene_on && !image) vk_scene_sample(v);
    if (vk_pass_stats_on && v && r->rendering) vk_pass_sample(v);
    if (s->game_composite && v && r->color[0]) vk_fxaa_sizes(v->width, v->height, r->color[0]->width, r->color[0]->height);
    vk_trace_note(v ? view : 0, image ? "image" : "sampled");
    vk_trace_log("  %.12s binding %u (%s): handle %#x -> view %u%s", s->key, b->binding, b->type, h, v ? view : 0,
                 v ? "" : " (none: zeros)");
    if (!v && view && b->shadow) {   // a colour texture where the shader compares depths (vk_tex.c names the texture)
        char once[24];
        snprintf(once, sizeof once, "depth %.16s", s->key);
        vk_exec_once(once, "vk exec: shader %.16s compares with zero depth at binding %u", s->key, b->binding);
    }
    if (!v) v = vk_tex_dummy(b->type);
    if (image) return add_image(B, b, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, v, VK_NULL_HANDLE);
    VkSampler smp;
    int boost = v->levels > 1 && !b->shadow && !v->depth && !v->integer && g_vk.caps.aniso &&
                vk_texture_af() && !strcmp(b->type, "sampler2D");
    if (pool_entry(g_st.smp_pool, g_st.smp_count, sid, NVN_DESC_SAMPLER, 0, &sdesc))
        smp = vk_sampler(sdesc, b->shadow, boost, vk_scene_on && !b->shadow ? vk_scale_texture_bias(r, v) : 0);
    else smp = vk_sampler(0, b->shadow, 0, 0);   // state 0: unknown, the default sampler (logged by vk_sampler)
    if (vk_trace_active()) {
        char d[160];
        vk_sampler_describe(sdesc, d, sizeof d);
        vk_trace_log("    sampler %u: %s", sdesc, d);
    }
    add_image(B, b, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, v, smp);
    VkImageView copy = stage == 5 ? VK_NULL_HANDLE : own_target(r, s, v);
    if (copy) B->img[B->n - 1].imageView = copy;
}

static int bind_stage(VkRec *r, Binds *B, const VkShader *s, int stage) {
    for (int i = 0; i < s->nbind; i++) {
        const VkBinding *b = &s->bind[i];
        switch (b->kind) {
        case VKB_UNIFORM_BANK:
        case VKB_BANK_WORDS:
            if (!bind_bank(r, B, s, b, stage)) return 0;
            break;
        case VKB_STORAGE: {
            if (r->observe_views) vk_view_refuse(VIEW_ATTACHMENT);
            const uint8_t *bank = bank0(B);   // the address is a bank-0 word (driver segment)
            VkRange g = {rd64(bank, b->byte), rd32(bank, b->byte + 8)};
            if (!guest_buffer(r, B, b, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, g, "storage buffer", 0)) return 0;
            break;
        }
        case VKB_VIEWPORT_FIX:   // doc: docs/dev/reference/vk-caps.md#viewport-limits
            arena_bank(r, B, b, r->vp_k, sizeof r->vp_k, 6);
            break;
        default: bind_texture(r, B, s, b, stage); break;
        }
    }
    return 1;
}

int vk_exec_bind(VkRec *r, VkPipe *p, VkPipelineBindPoint bp, const uint32_t groups[3], uint32_t base_instance) {
    static Binds B;
    if (vk_temporal_active) vk_temporal_bind();
    vk_scene_bind();   // court markings read a model bank even when no one asks for the scene's camera
    B.n = B.nprep = B.nwritten = 0;
    B.base_instance = base_instance;
    B.c0_made = bp == VK_PIPELINE_BIND_POINT_COMPUTE;
    int ok = 1;
    if (bp == VK_PIPELINE_BIND_POINT_COMPUTE) {
        compute_bank(&B, p->stage[0], groups);
        ok = bind_stage(r, &B, p->stage[0], 5);
    } else {
        for (int k = 0; k < 5 && ok; k++)
            if (p->stage[k]) ok = bind_stage(r, &B, p->stage[k], k);
    }
    if (!ok) return 0;
    // Textures whose contents must come from memory first: outside the render pass.
    int stale = 0;
    for (uint32_t i = 0; i < B.nprep; i++) stale |= vk_tex_stale(B.prep[i]);
    if (stale) {
        vk_exec_end_pass(r);
        for (uint32_t i = 0; i < B.nprep; i++)
            if (vk_tex_stale(B.prep[i])) vk_tex_prepare(r->cb, B.prep[i], r->job->arena);
    }
    for (uint32_t i = 0; i < B.nwritten; i++) vk_tex_written(B.written[i]);
    if (B.n != p->nwrites)
        rt_fatal("vk exec: %u descriptors for a set of %u (vk_exec_bind.c and vk_pipe.c disagree)", B.n, p->nwrites);
    if (!B.n) return 1;
    uint32_t writes = B.n;
    if (bp == VK_PIPELINE_BIND_POINT_GRAPHICS) {
        if (vk_scene_on) vk_objects_bind(p, B.w, B.n);
        if (p->push_descriptors && (p->court == COURT_STRIPE || p->court == COURT_TURF))
            vk_court_bind(p->court, B.w, B.n);
        uint32_t changed = changed_bindings(r, p, &B);
        if (!changed) return 1;
        if (p->push_descriptors) writes = changed;
    }
    if (p->push_descriptors) {
        vkCmdPushDescriptorSetKHR(r->cb, bp, p->layout, 0, writes, B.w);
        return 1;
    }
    VkDescriptorSet set = vk_job_descriptor_set(r->job, p->set_layout);
    for (uint32_t i = 0; i < B.n; i++) B.w[i].dstSet = set;
    vkUpdateDescriptorSets(g_vk.dev, B.n, B.w, 0, NULL);
    vkCmdBindDescriptorSets(r->cb, bp, p->layout, 0, 1, &set, 0, NULL);
    if (bp == VK_PIPELINE_BIND_POINT_GRAPHICS) r->graphics_set = set;
    return 1;
}
