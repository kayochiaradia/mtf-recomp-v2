// The replay thread records a submission's NVN commands in stream order, in one or two parts.
// doc: docs/dev/reference/vk-backend.md#replay
//
// One handler per command (a table by procedure id); a command with no handler is logged once by name and has no
// effect. State commands write g_st (it persists across submissions, as the console's GPU state); a draw turns the
// state into a pipeline key, a descriptor set and dynamic state, opening a render pass on the current render targets
// when none is open. A pass closes when the render targets change, at a barrier, before a copy or clear outside it,
// and at the end of the submission, each time with a full memory barrier: coarse ordering that is always correct.
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "nvn/nvn.h"
#include "nvn/nvn_ids.h"
#include "vk_exec.h"
#include "vk_court.h"
#include "vk_light.h"
#include "vk_scene.h"
#include "vk_scale.h"
#include "vk_objects.h"
#include "vk_temporal.h"
#include "vk_view_pass.h"
#include "vk_tex_prefetch.h"

VkNvnState g_st;
int g_depth_minus_one = 0, g_lower_left = 0;
static VkBuf g_default_attr;     // (0, 0, 0, 1): what an attribute without a format reads
static int g_ready;               // init() ran for this back end (vk_exec_destroy: the next one runs it again)
static uint64_t g_compute_skipped, g_compute_shader_skipped;
static uint64_t g_draws, g_skipped, g_dispatches, g_passes, g_tess_draws;
static uint64_t g_graphics_writes, g_saved_writes, g_reused_sets;
static uint64_t g_vertex_requests, g_vertex_calls, g_bank_requests, g_bank_hits, g_bank_bytes_saved;
static uint64_t g_index_requests, g_index_repeated;
static uint64_t g_disabled, g_patch_draws, g_tess_binds;   // draws under SetRenderEnable(false); PATCHES draws; binds of
                                                            // programs with tessellation stages
static uint32_t g_unimpl[NVN_ID_COUNT];   // uses of each procedure this back end does not implement (logged at the first)
// The current job's last programs (--vk-serial names them when the GPU fails the job): stage keys, ring of 24.
static struct { const char *k[2]; uint64_t program; VkGfxKey key; uint32_t n; } g_recent[24];
static uint32_t g_nrecent;

static void note_recent(uint64_t program, const char *a, const char *b, const VkGfxKey *key) {
    uint32_t last = (g_nrecent + 23) % 24;
    if (g_nrecent && g_recent[last].program == program && g_recent[last].k[0] == a && g_recent[last].k[1] == b &&
        (!key || !memcmp(&g_recent[last].key, key, sizeof *key))) {
        g_recent[last].n++;
        return;
    }
    uint32_t at = g_nrecent % 24;
    g_recent[at].program = program, g_recent[at].k[0] = a, g_recent[at].k[1] = b, g_recent[at].n = 1;
    if (key) g_recent[at].key = *key;
    else memset(&g_recent[at].key, 0, sizeof g_recent[at].key);
    g_nrecent++;
}

// --vk-skip: a shader whose key starts with one of the option's prefixes (debugging a lost GPU).
static int skipped_shader(const VkPipe *p) {
    const char *list = g_vkcfg.skip;
    if (!list || !*list) return 0;
    for (int s = 0; s < 5; s++) {
        if (!p->stage[s]) continue;
        for (const char *a = list; *a;) {
            size_t n = strcspn(a, ",");
            if (n && !strncmp(p->stage[s]->key, a, n)) {
                vk_exec_once(p->stage[s]->key, "vk exec: --vk-skip: draws with shader %.16s are not drawn", p->stage[s]->key);
                return 1;
            }
            a += n + (a[n] == ',');
        }
    }
    return 0;
}

void vk_exec_recent_log(void) {
    uint32_t n = g_nrecent < 24 ? g_nrecent : 24;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t at = (g_nrecent - n + i) % 24;
        const VkGfxKey *k = &g_recent[at].key;
        rt_log("vk:   program %#llx: %.16s %.16s x%u: samples %u a2c %u mask %#x colour %u/%u/%u depth %u stencil %u "
               "blend %#x channels %#x topology %u gs %u tess %u",
               (unsigned long long)g_recent[at].program, g_recent[at].k[0] ? g_recent[at].k[0] : "-",
               g_recent[at].k[1] ? g_recent[at].k[1] : "-", g_recent[at].n, k->samples, k->a2c, k->sample_mask,
               k->color_fmt[0], k->color_fmt[1], k->color_fmt[2], k->depth_fmt, k->stencil_fmt, k->blend_enable,
               k->channel_mask, k->topology_class, k->shader[2] != 0, k->shader[3] != 0);
    }
}

typedef void (*Handler)(VkRec *r, const NvnOp *op, const uint64_t *w);
static Handler g_handlers[NVN_ID_COUNT];

void vk_exec_set_device_modes(int depth_minus_one, int lower_left) {
    g_depth_minus_one = depth_minus_one, g_lower_left = lower_left;
}

// Logged once for each distinct `what` (a short string; up to 512 of them).
void vk_exec_once(const char *what, const char *fmt, ...) {
    static char seen[512][24];
    static int n;
    for (int i = 0; i < n; i++)
        if (!strncmp(seen[i], what, 23)) return;
    if (n < 512) snprintf(seen[n++], 24, "%s", what);
    va_list ap;
    va_start(ap, fmt);
    rt_logv(fmt, ap);
    va_end(ap);
}

void vk_exec_barrier(VkCommandBuffer cb) {
    VkMemoryBarrier2 mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, NULL, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                           VK_ACCESS_2_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                           VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT};
    VkDependencyInfo di = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO, NULL, 0, 1, &mb};
    vkCmdPipelineBarrier2(cb, &di);
}

void vk_exec_end_pass(VkRec *r) {
    if (!r->rendering) return;
    r->court_next = 0;
    vkCmdEndRendering(r->cb);
    vk_exec_barrier(r->cb);
    r->rendering = 0;
    if (vk_scene_on) vk_objects_flush(r);
}

// ---- render passes
static const VkTexView *target(uint32_t id, const char *what) { return id ? vk_tex_view(id, "target", what) : NULL; }

int vk_exec_open_pass(VkRec *r) {
    vk_exec_end_pass(r);
    r->targets_dirty = 0;
    uint32_t w = UINT32_MAX, h = UINT32_MAX, layers = UINT32_MAX;
    VkRenderingAttachmentInfo ca[8], za = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO}, sa = za;
    for (int i = 0; i < 8; i++) {
        r->color[i] = i < g_st.nrt ? target(g_st.rt[i], "render target") : NULL;
        ca[i] = (VkRenderingAttachmentInfo){VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    }
    r->depth = target(g_st.zt, "depth target");
    uint32_t ncolor = 0;
    for (int i = 0; i < 8; i++) {
        const VkTexView *v = r->color[i];
        if (!v) continue;
        if (vk_tex_stale(v->tex)) vk_tex_prepare(r->cb, v->tex, r->job->arena);
        vk_tex_written(v->tex);
        vk_trace_note(g_st.rt[i], "target");
        ca[i].imageView = v->view, ca[i].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        ca[i].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, ca[i].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        w = v->width < w ? v->width : w, h = v->height < h ? v->height : h;
        layers = v->layers < layers ? v->layers : layers;
        ncolor = (uint32_t)i + 1;
    }
    if (r->depth) {
        const VkTexView *v = r->depth;
        if (vk_tex_stale(v->tex)) vk_tex_prepare(r->cb, v->tex, r->job->arena);
        vk_tex_written(v->tex);
        vk_trace_note(g_st.zt, "depth-target");
        VkRenderingAttachmentInfo a = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, NULL, v->view, VK_IMAGE_LAYOUT_GENERAL};
        a.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, a.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        if (v->depth) za = a;
        if (v->stencil) sa = a;
        w = v->width < w ? v->width : w, h = v->height < h ? v->height : h;
        layers = v->layers < layers ? v->layers : layers;
    }
    if (w == UINT32_MAX) return 0;   // no render target: nothing to draw into
    if (vk_trace_full()) {
        char label[96];
        snprintf(label, sizeof label, "pass %llu: targets %u %u %u %u depth %u, %ux%u", (unsigned long long)g_passes,
                 g_st.nrt > 0 ? g_st.rt[0] : 0, g_st.nrt > 1 ? g_st.rt[1] : 0, g_st.nrt > 2 ? g_st.rt[2] : 0,
                 g_st.nrt > 3 ? g_st.rt[3] : 0, g_st.zt, w, h);
        vk_gputime_trace_mark(r->cb, label);
    }
    // doc: docs/dev/reference/vk-backend.md#render-targets: the targets' common layers (a geometry shader picks one)
    VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO, NULL, 0, {{0, 0}, {w, h}}, layers ? layers : 1, 0, ncolor, ca,
                          r->depth && r->depth->depth ? &za : NULL, r->depth && r->depth->stencil ? &sa : NULL};
    if (vk_scene_on) vk_scale_rendering(r, &ri, ca, &za, &sa);
    vkCmdBeginRendering(r->cb, &ri);
    r->rendering = 1, r->width = w, r->height = h, r->layers = ri.layerCount;
    g_passes++;
    return 1;
}

// ---- state commands
#define H(name) static void name(VkRec *r, const NvnOp *op, const uint64_t *w)
#define UNUSED (void)r, (void)op, (void)w
static int stage_ok(int64_t s) { return s >= 0 && s < 6; }
static void range_set(VkRange *t, int n, int64_t i, uint64_t a, uint64_t s) {
    if (i >= 0 && i < n) t[i] = (VkRange){a, s};
}

H(h_bind_program) {
    UNUSED;
    g_st.program = w[0];
    uint32_t mask;
    uint64_t sh[8];
    if (vk_program_get(g_st.program, &mask, sh) && mask & (1u << 3 | 1u << 4) && !g_tess_binds++)
        rt_log("vk exec: first bind of a program with tessellation stages (%#llx)", (unsigned long long)g_st.program);
}
H(h_bind_ubo) { UNUSED; if (stage_ok((int32_t)w[0])) range_set(g_st.ubo[(int32_t)w[0]], 18, (int32_t)w[1], w[2], w[3]); }
H(h_bind_ubos) {
    UNUSED;
    int s = (int32_t)w[0], first = (int32_t)w[1], n = (int32_t)w[2];
    const uint64_t *a = w + 3;
    for (int i = 0; stage_ok(s) && i < n; i++) range_set(g_st.ubo[s], 18, first + i, a[2 * i], a[2 * i + 1]);
}
H(h_bind_ssbo) { UNUSED; if (stage_ok((int32_t)w[0])) range_set(g_st.ssbo[(int32_t)w[0]], 16, (int32_t)w[1], w[2], w[3]); }
H(h_bind_ssbos) {
    UNUSED;
    int s = (int32_t)w[0], first = (int32_t)w[1], n = (int32_t)w[2];
    for (int i = 0; stage_ok(s) && i < n; i++) range_set(g_st.ssbo[s], 16, first + i, w[3 + 2 * i], w[4 + 2 * i]);
}
static void handles(uint64_t *t, int cap, const uint64_t *w, int many) {
    int s = (int32_t)w[0], first = (int32_t)w[1], n = many ? (int32_t)w[2] : 1;
    (void)s;
    const uint64_t *h = many ? w + 3 : w + 2;
    for (int i = 0; i < n; i++)
        if (first + i >= 0 && first + i < cap) t[first + i] = (uint32_t)h[i];
}
H(h_bind_tex) { UNUSED; if (stage_ok((int32_t)w[0])) handles(g_st.texture_bank[(int32_t)w[0]].tex, 32, w, 0); }
H(h_bind_texs) { UNUSED; if (stage_ok((int32_t)w[0])) handles(g_st.texture_bank[(int32_t)w[0]].tex, 32, w, 1); }
H(h_bind_img) { UNUSED; if (stage_ok((int32_t)w[0])) handles(g_st.texture_bank[(int32_t)w[0]].img, 8, w, 0); }
H(h_bind_imgs) { UNUSED; if (stage_ok((int32_t)w[0])) handles(g_st.texture_bank[(int32_t)w[0]].img, 8, w, 1); }
H(h_bind_septex) { UNUSED; if (stage_ok((int32_t)w[0])) handles(g_st.texture_bank[(int32_t)w[0]].sep_tex, 128, w, 0); }
H(h_bind_septexs) { UNUSED; if (stage_ok((int32_t)w[0])) handles(g_st.texture_bank[(int32_t)w[0]].sep_tex, 128, w, 1); }
H(h_bind_sepsmp) { UNUSED; if (stage_ok((int32_t)w[0])) handles(g_st.texture_bank[(int32_t)w[0]].sep_smp, 32, w, 0); }
H(h_bind_sepsmps) { UNUSED; if (stage_ok((int32_t)w[0])) handles(g_st.texture_bank[(int32_t)w[0]].sep_smp, 32, w, 1); }
H(h_bind_vb) { UNUSED; range_set(g_st.vb, 16, (int32_t)w[0], w[1], w[2]); }
H(h_bind_vbs) {
    UNUSED;
    int first = (int32_t)w[0], n = (int32_t)w[1];
    for (int i = 0; i < n; i++) range_set(g_st.vb, 16, first + i, w[2 + 2 * i], w[3 + 2 * i]);
}
H(h_vattr) {
    UNUSED;
    int n = (int32_t)w[0];
    const uint8_t *a = (const uint8_t *)(w + 1);
    for (int i = 0; i < 16; i++) g_st.vattr[i] = 0;
    for (int i = 0; i < n && i < 16; i++) memcpy(&g_st.vattr[i], a + 4 * i, 4);
}
H(h_vstream) {
    UNUSED;
    int n = (int32_t)w[0];
    for (int i = 0; i < 16; i++) g_st.vstream[i] = 0;
    for (int i = 0; i < n && i < 16; i++) g_st.vstream[i] = w[1 + i];
}
H(h_blend) {
    UNUSED;
    uint32_t t = vk_state_field(VKS_BLEND_TARGET, (const uint8_t *)w);
    memcpy(g_st.blend[t & 7], w, 8);
}
H(h_color) { UNUSED; memcpy(&g_st.color, w, 4); }
H(h_channel) { UNUSED; memcpy(&g_st.channel_mask, w, 4); }
H(h_ds) { UNUSED; memcpy(g_st.ds, w, 8); }
H(h_ms) { UNUSED; memcpy(g_st.ms, w, 24); }
H(h_poly) { UNUSED; memcpy(&g_st.poly, w, 4); }
H(h_targets) {
    UNUSED;
    int n = (int32_t)w[0];
    g_st.nrt = n < 0 ? 0 : n > 8 ? 8 : n;
    for (int i = 0; i < 8; i++) g_st.rt[i] = i < g_st.nrt ? (uint32_t)w[1 + i] : 0;
    g_st.zt = n >= 0 && n <= 8 ? (uint32_t)w[1 + n] : 0;
    r->targets_dirty = 1;
}
static float f32w(uint64_t w) {
    float f;
    uint32_t u = (uint32_t)w;
    memcpy(&f, &u, 4);
    return f;
}
H(h_viewports) {
    UNUSED;
    int first = (int32_t)w[0], n = (int32_t)w[1];
    const float *f = (const float *)(w + 2);
    for (int i = 0; i < n; i++)
        if (first + i >= 0 && first + i < 16) g_st.vp[first + i] = (VkViewport){f[4 * i], f[4 * i + 1], f[4 * i + 2], f[4 * i + 3], 0, 1};
    if (first + n > g_st.nvp) g_st.nvp = first + n > 16 ? 16 : first + n;
}
// SetViewportSwizzles (NV_viewport_swizzle): per viewport, each output component of the clip position taken from
// +-x, y, z or w. Recorded and traced; a draw under a swizzle other than identity is logged once (not applied yet).
H(h_vp_swizzles) {
    UNUSED;
    int first = (int32_t)w[0], n = (int32_t)w[1];
    const int32_t *s = (const int32_t *)(w + 2);
    for (int i = 0; i < n; i++) {
        if (first + i < 0 || first + i >= 16) continue;
        uint16_t v = 0;
        for (int k = 0; k < 4; k++) v |= (uint16_t)((s[4 * i + k] & 7) << (3 * k));
        g_st.vp_swizzle[first + i] = v;
        vk_trace_log("viewport %d swizzle %d %d %d %d", first + i, s[4 * i], s[4 * i + 1], s[4 * i + 2], s[4 * i + 3]);
    }
}
H(h_viewport) {
    UNUSED;
    g_st.vp[0] = (VkViewport){(float)(int32_t)w[0], (float)(int32_t)w[1], (float)(int32_t)w[2], (float)(int32_t)w[3], 0, 1};
    if (!g_st.nvp) g_st.nvp = 1;
}
H(h_scissors) {
    UNUSED;
    int first = (int32_t)w[0], n = (int32_t)w[1];
    const int32_t *s = (const int32_t *)(w + 2);
    for (int i = 0; i < n; i++)
        if (first + i >= 0 && first + i < 16)
            g_st.sc[first + i] = (VkRect2D){{s[4 * i], s[4 * i + 1]}, {(uint32_t)s[4 * i + 2], (uint32_t)s[4 * i + 3]}};
    if (first + n > g_st.nsc) g_st.nsc = first + n > 16 ? 16 : first + n;
}
H(h_scissor) {
    UNUSED;
    g_st.sc[0] = (VkRect2D){{(int32_t)w[0], (int32_t)w[1]}, {(uint32_t)w[2], (uint32_t)w[3]}};
    if (!g_st.nsc) g_st.nsc = 1;
}
H(h_depth_range) {
    UNUSED;
    for (int i = 0; i < 16; i++) g_st.depth[i][0] = f32w(w[0]), g_st.depth[i][1] = f32w(w[1]);
}
H(h_depth_ranges) {   // first, count, then (near, far) pairs
    UNUSED;
    int first = (int32_t)w[0], n = (int32_t)w[1];
    const float *f = (const float *)(w + 2);
    for (int i = 0; i < n; i++)
        if (first + i >= 0 && first + i < 16) g_st.depth[first + i][0] = f[2 * i], g_st.depth[first + i][1] = f[2 * i + 1];
}
H(h_blend_color) { UNUSED; memcpy(g_st.blend_color, w, 16); }
static void per_face(uint32_t *v, uint64_t face, uint64_t value) {
    if (face & NVN_FACE_FRONT) v[0] = (uint32_t)value;
    if (face & NVN_FACE_BACK) v[1] = (uint32_t)value;
}
H(h_stencil_ref) { UNUSED; per_face(g_st.stencil_ref, w[0], w[1]); }
H(h_stencil_mask) { UNUSED; per_face(g_st.stencil_mask, w[0], w[1]); }
H(h_stencil_vmask) { UNUSED; per_face(g_st.stencil_vmask, w[0], w[1]); }
H(h_depth_bounds) { UNUSED; g_st.depth_bounds = (int)(w[0] & 1), g_st.bounds[0] = f32w(w[1]), g_st.bounds[1] = f32w(w[2]); }
H(h_poly_offset) { UNUSED; g_st.bias[0] = f32w(w[0]), g_st.bias[1] = f32w(w[1]), g_st.bias[2] = f32w(w[2]); }
H(h_depth_clamp) { UNUSED; g_st.depth_clamp = (int)(w[0] & 1); }
H(h_discard) { UNUSED; g_st.discard = (int)(w[0] & 1); }
H(h_sample_mask) { UNUSED; g_st.sample_mask = (uint32_t)w[0]; }
H(h_point_size) { UNUSED; g_st.point_size = f32w(w[0]); }
H(h_line_width) { UNUSED; g_st.line_width = f32w(w[0]); }
H(h_alpha_ref) { UNUSED; g_st.alpha_ref = f32w(w[0]); }
H(h_restart) { UNUSED; g_st.restart = (int)(w[0] & 1), g_st.restart_index = (uint32_t)w[1]; }
H(h_patch) { UNUSED; g_st.patch_size = (int32_t)w[0]; }
H(h_render_enable) { UNUSED; g_st.render_enable = (int)(w[0] & 1); }
H(h_tex_pool) { UNUSED; g_st.tex_pool = w[0], g_st.tex_count = w[1]; }
H(h_smp_pool) { UNUSED; g_st.smp_pool = w[0], g_st.smp_count = w[1]; }
H(h_copy_row) { UNUSED; g_st.copy_row = w[0]; }
H(h_copy_img) { UNUSED; g_st.copy_img = w[0]; }
H(h_barrier) { (void)op, (void)w; vk_exec_end_pass(r); vk_exec_barrier(r->cb); }
H(h_nothing) { UNUSED; }   // debug markers, syncs (one queue, in order), tiled-cache hints, scratch memory
H(h_conservative) {
    UNUSED;
    if (w[0] & 1) vk_exec_once("conservative", "vk exec: conservative rasterization asked for: drawn without it");
}
H(h_xfer) { vk_exec_xfer(r, op); (void)w; }

// ---- draws (Draw: vk_exec.h)
static void key_targets(VkGfxKey *k, VkRec *r) {
    for (int i = 0; i < 8; i++)
        if (r->color[i]) {
            k->color_fmt[i] = (uint32_t)r->color[i]->format;
            if (r->color[i]->integer) k->color_int |= (uint8_t)(1u << i);
        }
    if (r->depth) {
        if (r->depth->depth) k->depth_fmt = (uint32_t)r->depth->format;
        if (r->depth->stencil) k->stencil_fmt = (uint32_t)r->depth->format;
    }
    uint8_t s = r->color[0] ? r->color[0]->samples : r->depth ? r->depth->samples : 1;
    k->samples = s ? s : 1;
}

// --vk-trace: why a draw has no pipeline, by stage (a shader not usable says why).
static void trace_no_pipeline(const VkPipe *p) {
    if (!vk_trace_active()) return;
    uint32_t mask;
    uint64_t sh[8];
    char line[640];
    int n = snprintf(line, sizeof line, "draw of program %#llx: no pipeline%s: skipped", (unsigned long long)g_st.program,
                     p && p->pipe ? " (a --vk-skip shader)" : "");
    if (vk_program_get(g_st.program, &mask, sh))
        for (int i = 0; i < 5 && n > 0 && n < (int)sizeof line; i++) {
            if (!(mask >> i & 1)) continue;
            const VkShader *s = vk_shader_get(sh[i]);
            n += snprintf(line + n, sizeof line - (size_t)n, "; stage %d %.12s %s", i, s ? s->key : "?",
                          !s ? "not loaded" : s->module ? "ok" : s->missing ? s->missing : "not usable");
        }
    vk_trace_log("%s", line);
}

static int make_key(VkGfxKey *k, VkRec *r, VkPrimitiveTopology topo, VkShader **vs_out) {
    memset(k, 0, sizeof *k);
    uint32_t mask;
    uint64_t sh[8];
    if (!vk_program_get(g_st.program, &mask, sh)) return 0;
    for (int i = 0; i < 5; i++) k->shader[i] = mask >> i & 1 ? sh[i] : 0;
    VkShader *vs = k->shader[0] ? vk_shader_get(k->shader[0]) : NULL;
    if (!vs || !vs->module) return 0;
    *vs_out = vs;
    for (int loc = 0; loc < 16; loc++)
        if (vs->inputs_mask >> loc & 1) {
            k->vattr[loc] = g_st.vattr[loc];
            uint32_t stream = vk_state_field(VKS_VATTR_STREAM, (const uint8_t *)&g_st.vattr[loc]);
            if (vk_state_field(VKS_VSTREAM_DIVISOR, (const uint8_t *)&g_st.vstream[stream])) k->vinstance |= 1u << stream;
        }
    k->topology_class = (uint8_t)vk_state_topology_class(topo);
    key_targets(k, r);
    k->sample_mask = g_st.sample_mask & ((1u << k->samples) - 1);
    k->blend_enable = vk_state_field(VKS_COLOR_BLEND_MASK, (const uint8_t *)&g_st.color);
    k->logic_op = (uint8_t)vk_state_field(VKS_COLOR_LOGIC_OP, (const uint8_t *)&g_st.color);
    for (int t = 0; t < 8; t++) {
        static const int F[6] = {VKS_BLEND_SRC, VKS_BLEND_DST, VKS_BLEND_SRC_A, VKS_BLEND_DST_A, VKS_BLEND_EQ, VKS_BLEND_EQ_A};
        if (!(k->blend_enable >> t & 1)) continue;
        for (int f = 0; f < 6; f++) k->blend[t][f] = (uint8_t)vk_state_field(F[f], g_st.blend[t]);
    }
    k->channel_mask = g_st.channel_mask;
    k->polygon_mode = (uint8_t)vk_state_field(VKS_POLY_MODE, (const uint8_t *)&g_st.poly);
    k->a2c = (uint8_t)vk_state_field(VKS_MS_A2C, g_st.ms);
    k->depth_clamp = (uint8_t)g_st.depth_clamp, k->depth_minus_one = (uint8_t)g_depth_minus_one;
    // Patch size persists into later triangle draws. Their pipeline has no tessellation state.
    // doc: docs/dev/reference/vk-pipelines.md#made-ahead
    k->patch_points = (uint8_t)(topo == VK_PRIMITIVE_TOPOLOGY_PATCH_LIST && g_st.patch_size > 0 ? g_st.patch_size : 3);
    k->point_size = g_st.point_size;
    uint32_t af = vk_state_field(VKS_COLOR_ALPHA_FUNC, (const uint8_t *)&g_st.color);
    if (af != NVN_ALPHA_FUNC_ALWAYS && af)
        vk_exec_once("alpha test", "vk exec: the fixed alpha test (func %u, ref %g) is not drawn: no shader patch yet", af,
                     g_st.alpha_ref);
    return 1;
}

// doc: docs/dev/reference/vk-caps.md#viewport-limits
typedef struct { uint64_t draws, frames, first, last; } VpCount;   // draws whose viewport was past the limits
static VpCount g_vp_kept, g_vp_fanout, g_vp_pushed;   // kept inside them; corrected by the fan-out program, pushed

static void vp_note(VpCount *c) {
    uint64_t f = vk_trace_frame();
    if (!c->draws++) c->first = f;
    if (f != c->last || c->draws == 1) c->frames++;
    c->last = f;
}

static int has_viewport_fix(const VkShader *s) {
    for (int i = 0; s && i < s->nbind; i++)
        if (s->bind[i].kind == VKB_VIEWPORT_FIX) return 1;
    return 0;
}

static VkVpLimits vp_limits(void) {
    const VkPhysicalDeviceLimits *l = &g_vk.caps.limits;
    return (VkVpLimits){(float)l->maxViewportDimensions[0], (float)l->maxViewportDimensions[1],
                        l->viewportBoundsRange[0], l->viewportBoundsRange[1]};
}

// The draw's viewports as the device takes them (vk_viewport.c), with the window origin's flip. The first fixn
// viewports are corrected by the program itself (r->vp_k): all of them in the program that fans out by its viewport
// mask (its viewport_fix binding), viewport 0 in a vp_fix pipeline (pushed, vk_spirv_position.c); one past the limits
// becomes the target's extent and keeps the game's projection. Any other of the used ones (all with a geometry stage,
// viewport 0 without: no vertex or tessellation program of the game writes a viewport index) is kept inside the
// limits, logged once per program (vs, gs: its keys); an unused one is only made valid.
static int g_vp_fix = -1;   // --vk-viewport-fix 0: every viewport kept inside the limits, as before 2026-12-08;
                            // set at once by vk_live.c's applier
int vk_viewport_fix_set(int on) {
    if (on < 0) on = __atomic_load_n(&g_vp_fix, __ATOMIC_RELAXED);
    if (on < 0) on = (int)cfg_int("vk-viewport-fix");
    int was = __atomic_exchange_n(&g_vp_fix, on, __ATOMIC_RELAXED);
    if (was >= 0 && was != on)
        rt_log("vk exec: the viewport fix %s (vk-viewport-fix); so far %llu draws past the limits fixed, %llu kept "
               "inside them", on ? "on" : "off", (unsigned long long)(g_vp_fanout.draws + g_vp_pushed.draws),
               (unsigned long long)g_vp_kept.draws);
    return on;
}

// doc: docs/dev/reference/vk-backend.md#optional-scene-quality
static int32_t shadow_edge(int64_t x) { return x < 0 ? 0 : x > 1024 ? 2048 : (int32_t)x * 2; }

VkRect2D vk_exec_scissor(const VkRec *r, VkRect2D s) {
    if (r->depth && r->depth->shadow_hd) {
        int32_t x = shadow_edge(s.offset.x), y = shadow_edge(s.offset.y);
        s.extent.width = (uint32_t)(shadow_edge((int64_t)s.offset.x + s.extent.width) - x);
        s.extent.height = (uint32_t)(shadow_edge((int64_t)s.offset.y + s.extent.height) - y);
        s.offset = (VkOffset2D){x, y};
    }
    return vk_scene_on ? vk_scale_scissor(r, s) : s;
}

static VkViewport game_viewport(const VkRec *r, uint32_t i) {
    if (!g_st.nvp) return (VkViewport){0, 0, (float)r->width, (float)r->height, 0, 1};
    VkViewport v = g_st.vp[i];
    if (r->depth && r->depth->shadow_hd) {
        v.x *= 2, v.y *= 2, v.width *= 2, v.height *= 2;
    }
    return v;
}

static void viewports(VkRec *r, uint32_t fixn, uint32_t used, const char *vs, const char *gs) {
    int on = vk_viewport_fix_set(-1);
    VkVpLimits lim = vp_limits();
    uint32_t nvp = g_st.nvp ? (uint32_t)g_st.nvp : 1, nsc = g_st.nsc ? (uint32_t)g_st.nsc : 1;
    if (!g_vk.caps.feat.multiViewport) nvp = nsc = 1;
    if (nvp < nsc) nvp = nsc;
    int kept = 0, fixed = 0;
    for (uint32_t i = 0; i < 16; i++) r->vp_k[i][0] = r->vp_k[i][1] = 1, r->vp_k[i][2] = r->vp_k[i][3] = 0;
    for (uint32_t i = 0; i < nvp; i++) {
        VkViewport *v = &r->vp[i];
        *v = game_viewport(r, i);
        float n = g_st.depth[i][0], f = g_st.depth[i][1];   // Vulkan's range is 0..1 (no depth_range_unrestricted)
        v->minDepth = n < 0 ? 0 : n > 1 ? 1 : n;
        v->maxDepth = f < 0 ? 0 : f > 1 ? 1 : f;
        // doc: docs/dev/reference/vk-backend.md#window-origin
        if (!g_lower_left) v->y += v->height, v->height = -v->height;   // upper left: NDC +1 on row y
        if (v->width <= 0) v->width = 1;
        VkViewport game = *v;
        int corrected = i < fixn && on && vk_viewport_correct(v, r->vp_k[i], &lim, (float)r->width, (float)r->height);
        if (corrected) fixed = 1;
        else if (!vk_viewport_clamp(v, &lim) || i >= used) continue;
        else kept = 1;
        char what[24];
        snprintf(what, sizeof what, "vp %.8s %.8s", vs, gs);
        vk_exec_once(corrected ? "viewport fix" : what, "vk exec: viewport %u (%g,%g %gx%g) past this device's limits "
                     "(%gx%g, bounds %g..%g): %s (vs %.12s gs %.12s; docs/dev/reference/vk-caps.md#viewport-limits)", i,
                     game.x, game.y, game.width, game.height, lim.max_w, lim.max_h, lim.lo, lim.hi, !corrected
                     ? "kept inside them, that pass's projection changes" : fixn > 1 ? "corrected in the program that "
                     "fans out by its viewport mask" : "corrected in the program's last stage, pushed", vs, gs);
    }
    r->nvp = nvp;
    if (fixed) vp_note(fixn > 1 ? &g_vp_fanout : &g_vp_pushed);
    if (kept) vp_note(&g_vp_kept);
}

// doc: docs/dev/reference/vk-caps.md#viewport-limits
// 1 when the draw takes a vp_fix pipeline: its viewport 0 is past the device's limits, the correction is on and its
// program does not fan out by its viewport mask with a binding of its own. Its last stage before the rasteriser then
// moves every vertex by viewport 0's correction, pushed (vk_spirv_position.c).
static int pushed_fix(const VkGfxKey *k, const VkRec *r) {
    VkViewport v = game_viewport(r, 0);
    VkVpLimits lim = vp_limits();
    if (!g_st.nvp || vk_viewport_fits(&v, &lim) || !vk_viewport_fix_set(-1)) return 0;
    return !has_viewport_fix(k->shader[2] ? vk_shader_get(k->shader[2]) : NULL);
}

// The draw's pipeline, with vp_fix set when it needs the pushed correction; without it when that variant cannot be
// made (vk_shader.c said why): the viewport is then kept inside the limits.
static VkPipe *draw_pipe(VkGfxKey *k, const VkRec *r) {
    k->vp_fix = (uint8_t)pushed_fix(k, r);
    k->fxaa_off = (uint8_t)vk_fxaa_bypass(k);
    VkPipe *p = vk_pipe_graphics(k);
    if (k->fxaa_off) {
        if (!p || !p->pipe) {
            vk_exec_once("FXAA fallback", "vk exec: the scene sampler failed; using the original FXAA pass");
            k->fxaa_off = 0;
            p = vk_pipe_graphics(k);
        } else vk_exec_once("FXAA off", "vk exec: FXAA off, sampling the scene before HUD composition");
    }
    if (p && !p->pipe && k->vp_fix) k->vp_fix = 0, p = vk_pipe_graphics(k);
    return p;
}

// Depth and stencil persist across dynamic-rendering passes and graphics pipeline binds in the same command buffer.
static void depth_state(VkRec *r) {
    VkRecordedDepth state;
    memcpy(state.ds, g_st.ds, sizeof state.ds);
    memcpy(state.ref, g_st.stencil_ref, sizeof state.ref);
    memcpy(state.mask, g_st.stencil_mask, sizeof state.mask);
    memcpy(state.vmask, g_st.stencil_vmask, sizeof state.vmask);
    memcpy(state.bounds, g_st.bounds, sizeof state.bounds);
    state.bounds_test = g_st.depth_bounds;
    const VkRecordedDepth *old = &r->recorded_depth;
    int first = !r->have_depth_state;
    if (!first && !memcmp(old, &state, sizeof state)) return;

    // Use the same field table for comparisons and decoding. The first draw sets every dynamic state.
    uint8_t changed[sizeof state.ds];
    for (size_t i = 0; i < sizeof changed; i++) changed[i] = first ? 0xff : old->ds[i] ^ state.ds[i];
    const uint8_t *ds = state.ds;
    VkCommandBuffer cb = r->cb;
    if (vk_state_field(VKS_DS_DEPTH_TEST, changed))
        vkCmdSetDepthTestEnable(cb, vk_state_field(VKS_DS_DEPTH_TEST, ds));
    if (vk_state_field(VKS_DS_DEPTH_WRITE, changed))
        vkCmdSetDepthWriteEnable(cb, vk_state_field(VKS_DS_DEPTH_WRITE, ds));
    if (vk_state_field(VKS_DS_DEPTH_FUNC, changed))
        vkCmdSetDepthCompareOp(cb, vk_state_compare((int)vk_state_field(VKS_DS_DEPTH_FUNC, ds)));
    if (first || old->bounds_test != state.bounds_test)
        vkCmdSetDepthBoundsTestEnable(cb, state.bounds_test && g_vk.caps.depth_bounds);
    if (first || memcmp(old->bounds, state.bounds, sizeof state.bounds)) {
        float bounds[2];
        vk_state_depth_bounds(state.bounds, bounds);
        vkCmdSetDepthBounds(cb, bounds[0], bounds[1]);
    }
    if (vk_state_field(VKS_DS_STENCIL_TEST, changed))
        vkCmdSetStencilTestEnable(cb, vk_state_field(VKS_DS_STENCIL_TEST, ds));
    for (unsigned i = 0; i < 2; i++) {
        VkStencilFaceFlags face = i ? VK_STENCIL_FACE_BACK_BIT : VK_STENCIL_FACE_FRONT_BIT;
        int fail = i ? VKS_DS_BACK_FAIL : VKS_DS_FRONT_FAIL;
        int pass = i ? VKS_DS_BACK_PASS : VKS_DS_FRONT_PASS;
        int dfail = i ? VKS_DS_BACK_DFAIL : VKS_DS_FRONT_DFAIL;
        int func = i ? VKS_DS_BACK_FUNC : VKS_DS_FRONT_FUNC;
        if (vk_state_field(fail, changed) || vk_state_field(pass, changed) ||
            vk_state_field(dfail, changed) || vk_state_field(func, changed))
            vkCmdSetStencilOp(cb, face, vk_state_stencil_op((int)vk_state_field(fail, ds)),
                              vk_state_stencil_op((int)vk_state_field(pass, ds)),
                              vk_state_stencil_op((int)vk_state_field(dfail, ds)),
                              vk_state_compare((int)vk_state_field(func, ds)));
        if (first || old->ref[i] != state.ref[i]) vkCmdSetStencilReference(cb, face, state.ref[i]);
        if (first || old->mask[i] != state.mask[i]) vkCmdSetStencilWriteMask(cb, face, state.mask[i]);
        if (first || old->vmask[i] != state.vmask[i]) vkCmdSetStencilCompareMask(cb, face, state.vmask[i]);
    }
    r->recorded_depth = state;
    r->have_depth_state = 1;
}

static int depth_bias_enabled(uint32_t poly) {
    uint32_t mode = vk_state_field(VKS_POLY_MODE, (const uint8_t *)&poly);
    uint32_t offsets = vk_state_field(VKS_POLY_OFFSET, (const uint8_t *)&poly);
    return (offsets >> (mode < 3 ? mode : 2)) & 1;
}

static int restart_enabled(const VkRecordedRaster *s) {
    return s->restart && (s->topology == VK_PRIMITIVE_TOPOLOGY_LINE_STRIP ||
                          s->topology == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP ||
                          s->topology == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN);
}

static void dynamic_state(VkRec *r, VkPrimitiveTopology topo) {
    VkCommandBuffer cb = r->cb;
    VkRect2D sc[16];
    uint32_t nvp = r->nvp, nsc = g_st.nsc ? (uint32_t)g_st.nsc : 1;   // viewports(): nvp is at least nsc
    if (!g_vk.caps.feat.multiViewport) nsc = 1;
    if (nsc < nvp) nsc = nvp;
    for (uint32_t i = 0; i < nsc; i++) {
        VkRect2D s = g_st.nsc ? vk_exec_scissor(r, g_st.sc[i]) : (VkRect2D){{0, 0}, {r->width, r->height}};
        if (s.offset.x < 0) s.extent.width = (uint32_t)((int32_t)s.extent.width + s.offset.x > 0 ? (int32_t)s.extent.width + s.offset.x : 0), s.offset.x = 0;
        if (s.offset.y < 0) s.extent.height = (uint32_t)((int32_t)s.extent.height + s.offset.y > 0 ? (int32_t)s.extent.height + s.offset.y : 0), s.offset.y = 0;
        sc[i] = s;
    }
    size_t vp_bytes = nvp * sizeof *r->vp, sc_bytes = nsc * sizeof *sc;
    if (r->viewport_count != nvp || memcmp(r->recorded_viewports, r->vp, vp_bytes)) {
        vkCmdSetViewportWithCount(cb, nvp, r->vp);
        memcpy(r->recorded_viewports, r->vp, vp_bytes);
        r->viewport_count = nvp;
    }
    if (r->scissor_count != nsc || memcmp(r->recorded_scissors, sc, sc_bytes)) {
        vkCmdSetScissorWithCount(cb, nsc, sc);
        memcpy(r->recorded_scissors, sc, sc_bytes);
        r->scissor_count = nsc;
    }
    depth_state(r);
    // All game pipelines declare these fields dynamic. A new VkRec emits them on its first draw.
    VkRecordedRaster raster = {.poly = g_st.poly, .topology = topo, .discard = g_st.discard,
                               .restart = g_st.restart, .line_width = g_st.line_width};
    memcpy(raster.bias, g_st.bias, sizeof raster.bias);
    memcpy(raster.blend_color, g_st.blend_color, sizeof raster.blend_color);
    vk_exec_raster(r, raster);
}

void vk_exec_raster(VkRec *r, VkRecordedRaster raster) {
    VkCommandBuffer cb = r->cb;
    VkPrimitiveTopology topo = raster.topology;
    const VkRecordedRaster *old = &r->recorded_raster;
    int first = !r->have_raster_state;
    if (!first && !memcmp(old, &raster, sizeof raster)) return;
    uint32_t poly_changes = first ? UINT32_MAX : old->poly ^ raster.poly;
    static const VkCullModeFlags CULL[4] = {VK_CULL_MODE_NONE, VK_CULL_MODE_FRONT_BIT, VK_CULL_MODE_BACK_BIT,
                                            VK_CULL_MODE_FRONT_AND_BACK};
    if (vk_state_field(VKS_POLY_CULL, (const uint8_t *)&poly_changes))
        vkCmdSetCullMode(cb, CULL[vk_state_field(VKS_POLY_CULL, (const uint8_t *)&raster.poly)]);
    if (vk_state_field(VKS_POLY_FRONT_CCW, (const uint8_t *)&poly_changes))
        vkCmdSetFrontFace(cb, vk_state_field(VKS_POLY_FRONT_CCW, (const uint8_t *)&raster.poly)
                                  ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE);
    if (first || old->topology != topo) vkCmdSetPrimitiveTopology(cb, topo);
    if (first || old->discard != raster.discard) vkCmdSetRasterizerDiscardEnable(cb, raster.discard);
    if (first || (poly_changes && depth_bias_enabled(old->poly) != depth_bias_enabled(raster.poly)))
        vkCmdSetDepthBiasEnable(cb, depth_bias_enabled(raster.poly));
    if (first || memcmp(old->bias, raster.bias, sizeof raster.bias))
        vkCmdSetDepthBias(cb, raster.bias[1], raster.bias[2], raster.bias[0]);
    if (first || memcmp(old->blend_color, raster.blend_color, sizeof raster.blend_color))
        vkCmdSetBlendConstants(cb, raster.blend_color);
    if (first || (g_vk.caps.wide_lines && old->line_width != raster.line_width)) {
        float width = raster.line_width > 0 ? raster.line_width : 1.0f;
        vkCmdSetLineWidth(cb, g_vk.caps.wide_lines ? width : 1.0f);
    }
    if (first || restart_enabled(old) != restart_enabled(&raster))
        vkCmdSetPrimitiveRestartEnable(cb, restart_enabled(&raster));
    r->recorded_raster = raster;
    r->have_raster_state = 1;
}

// doc: docs/dev/reference/vk-backend.md#replay
static uint32_t vertex_slot(VkRecordedVertices *v, uint32_t slot, VkBuffer buf, VkDeviceSize off,
                            VkDeviceSize size, VkDeviceSize stride) {
    v->requests++;
    if (v->buffer[slot] == buf && v->offset[slot] == off && v->size[slot] == size && v->stride[slot] == stride) return 0;
    v->buffer[slot] = buf;
    v->offset[slot] = off;
    v->size[slot] = size;
    v->stride[slot] = stride;
    return 1u << slot;
}

// Motion draws replay the captured bindings in their own pass. Only look at inputs this draw uses.
// doc: docs/dev/reference/vk-backend.md#previous-position-vertex-variant
uint32_t vk_exec_restore_slots(VkRecordedVertices *to, const VkRecordedVertices *from, uint32_t slots) {
    uint32_t changed = 0;
    while (slots) {
        unsigned i = (unsigned)__builtin_ctz(slots);
        changed |= vertex_slot(to, i, from->buffer[i], from->offset[i], from->size[i], from->stride[i]);
        slots &= slots - 1;
    }
    return changed;
}

static void bind_vertex_buffers(VkRec *r, const VkGfxKey *k) {
    VkRecordedVertices *v = &r->vertices;
    uint32_t changed = 0;
    uint32_t used = vk_state_used_streams(k);
    for (uint32_t s = 0; s < 16; s++) {
        if (!(used >> s & 1)) continue;
        VkSpan sp;
        VkDeviceSize stride = vk_state_field(VKS_VSTREAM_STRIDE, (const uint8_t *)&g_st.vstream[s]);
        if (g_st.vb[s].addr && vk_pool_read(g_st.vb[s].addr, g_st.vb[s].size, &sp)) {
            VkDeviceSize size = g_st.vb[s].size < sp.avail ? g_st.vb[s].size : sp.avail;
            changed |= vertex_slot(v, s, sp.buf, sp.off, size, stride);
        } else {
            VkDeviceSize size;
            VkBuffer zero = vk_pool_zero(&size);
            changed |= vertex_slot(v, s, zero, 0, size, 0);
            vk_exec_once("vertex buffer", "vk exec: vertex stream %u has no buffer in a memory pool: zeros", s);
        }
    }
    uint32_t def = vk_state_default_binding(used, g_vk.caps.limits.maxVertexInputBindings);
    if (def < g_vk.caps.limits.maxVertexInputBindings)
        changed |= vertex_slot(v, def, g_default_attr.buf, 0, 16, 0);
    vk_exec_vertex_slots(r, changed);
}

void vk_exec_vertex_slots(VkRec *r, uint32_t changed) {
    VkRecordedVertices *v = &r->vertices;
    while (changed) { // Emit contiguous runs only, so an untouched slot never receives a null buffer.
        uint32_t first = (uint32_t)__builtin_ctz(changed);
        uint32_t count = (uint32_t)__builtin_ctz(~(changed >> first));
        vkCmdBindVertexBuffers2(r->cb, first, count, v->buffer + first, v->offset + first, v->size + first, v->stride + first);
        changed &= ~(((1u << count) - 1u) << first);
        v->calls++;
    }
}

// doc: docs/dev/reference/vk-backend.md#indirect-draws
void vk_exec_bind_index(VkRec *r, VkBuffer buffer, VkDeviceSize offset, VkIndexType type) {
    r->index_requests++;
    if (r->index_buffer == buffer && r->index_offset == offset && r->index_type == type) {
        r->index_repeated++;
        return;
    }
    r->index_buffer = buffer;
    r->index_offset = offset;
    r->index_type = type;
    vkCmdBindIndexBuffer(r->cb, buffer, offset, type);
}

// Indices the draw needs in another form: quads as triangle pairs, 8-bit indices where the device lacks them.
static int indices(VkRec *r, Draw *d, VkPrimitiveTopology *topo) {
    int quads = d->mode == NVN_DRAW_PRIMITIVE_QUADS;
    if (quads) *topo = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    if (!d->indexed && !quads) return 1;
    static const uint32_t SIZE[3] = {1, 2, 4};
    uint32_t isz = d->indexed ? SIZE[d->type < 3 && d->type >= 0 ? d->type : 2] : 4;
    VkSpan sp = {0};
    // the draw reads indices first..first+count: the span asked for covers them (a mirror is refreshed where read)
    if (d->indexed && !vk_pool_read(d->index_addr, (uint64_t)(d->first + d->count) * isz, &sp)) {
        vk_exec_once("index buffer", "vk exec: an index buffer at %#llx is in no memory pool: draw skipped",
                     (unsigned long long)d->index_addr);
        return 0;
    }
    if (!quads && (isz != 1 || g_vk.caps.index_u8)) {
        if (sp.off % isz) return vk_exec_once("index align", "vk exec: an index buffer is not aligned to its index size: skipped"), 0;
        vk_exec_bind_index(r, sp.buf, sp.off, isz == 1 ? VK_INDEX_TYPE_UINT8_EXT : isz == 2 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32);
        return 1;
    }
    uint32_t n = quads ? d->count / 4 * 6 : d->count;
    VkBuffer buf;
    VkDeviceSize off;
    uint32_t *o = vk_arena_get(r->job->banks, (VkDeviceSize)n * 4 + 4, 256, &buf, &off);
    for (uint32_t i = 0, k = 0; i < (quads ? d->count / 4 * 4 : d->count); i += quads ? 4 : 1) {
        uint32_t v[4];
        for (int j = 0; j < (quads ? 4 : 1); j++) {
            uint32_t at = i + (uint32_t)j;
            if (!d->indexed) v[j] = d->first + at;
            else if (isz == 1) v[j] = sp.host[at];
            else if (isz == 2) v[j] = ((const uint16_t *)(const void *)sp.host)[at];
            else v[j] = ((const uint32_t *)(const void *)sp.host)[at];
        }
        if (quads) o[k++] = v[0], o[k++] = v[1], o[k++] = v[2], o[k++] = v[0], o[k++] = v[2], o[k++] = v[3];
        else o[k++] = v[0];
    }
    vk_exec_bind_index(r, buf, off, VK_INDEX_TYPE_UINT32);
    d->count = n, d->first = 0, d->indexed = 1;
    return 1;
}

static void trace_draw(const VkRec *r, const Draw *d, const VkPipe *p, VkPrimitiveTopology topo) {
    const VkViewport *v = &g_st.vp[0];
    const VkViewport *device = &r->recorded_viewports[0];
    const VkRect2D *sc = &r->recorded_scissors[0];
    char extra[64] = "";   // the geometry and tessellation stages, when the program has them
    for (int i = 2, n = 0; i < 5; i++)
        if (p->stage[i]) n += snprintf(extra + n, sizeof extra - (size_t)n, " %s %.12s", i == 2 ? "gs" : i == 3 ? "tcs" : "tes",
                                       p->stage[i]->key);
    vk_trace_log("draw %u: mode %d topology %d, %u vertices x %u, first %u, base vertex %d; program %#llx vs %.12s fs %.12s%s; "
                 "targets %u %u %u %u depth %u (%ux%u); viewport %g,%g %gx%g depth %g..%g; blend %#x mask %#x; "
                 "a2c %u, depth test %u write %u func %u, stencil %u, cull %u; "
                 "device viewport0 %g,%g %gx%g; scissor0 %d,%d %ux%u%s",
                 (unsigned)g_draws, d->mode, (int)topo, d->count, d->instances, d->first, d->base_vertex,
                 (unsigned long long)g_st.program, p->stage[0] ? p->stage[0]->key : "-", p->stage[1] ? p->stage[1]->key : "-",
                 extra,
                 g_st.nrt > 0 ? g_st.rt[0] : 0, g_st.nrt > 1 ? g_st.rt[1] : 0, g_st.nrt > 2 ? g_st.rt[2] : 0,
                 g_st.nrt > 3 ? g_st.rt[3] : 0, g_st.zt, r->width, r->height, v->x, v->y, v->width, v->height,
                 g_st.depth[0][0], g_st.depth[0][1], vk_state_field(VKS_COLOR_BLEND_MASK, (const uint8_t *)&g_st.color),
                 g_st.channel_mask, vk_state_field(VKS_MS_A2C, g_st.ms), vk_state_field(VKS_DS_DEPTH_TEST, g_st.ds),
                 vk_state_field(VKS_DS_DEPTH_WRITE, g_st.ds), vk_state_field(VKS_DS_DEPTH_FUNC, g_st.ds),
                 vk_state_field(VKS_DS_STENCIL_TEST, g_st.ds), vk_state_field(VKS_POLY_CULL, (const uint8_t *)&g_st.poly),
                 device->x, device->y, device->width, device->height, sc->offset.x, sc->offset.y,
                 sc->extent.width, sc->extent.height, p->stage[1] && p->stage[1]->game_composite ? "; scene composite" : "");
    if (p->stage[2] && g_st.nvp > 1) {   // a geometry stage may send a primitive to the other viewports
        char vps[640];
        int m = 0;
        for (int i = 1; i < g_st.nvp && m < (int)sizeof vps - 64; i++)
            m += snprintf(vps + m, sizeof vps - (size_t)m, " %d:%g,%g %gx%g", i, g_st.vp[i].x, g_st.vp[i].y,
                          g_st.vp[i].width, g_st.vp[i].height);
        vk_trace_log("  viewports%s", vps);
    }
    if (!p->stage[0]) return;
    char line[1024];   // the vertex attributes the vertex program reads: location format @stream+offset, stride, divisor
    int n = 0;
    for (int loc = 0; loc < 16 && n < (int)sizeof line - 96; loc++) {
        if (!(p->stage[0]->inputs_mask >> loc & 1)) continue;
        const uint8_t *a = (const uint8_t *)&g_st.vattr[loc];
        uint32_t st = vk_state_field(VKS_VATTR_STREAM, a);
        const uint8_t *v = (const uint8_t *)&g_st.vstream[st];
        n += snprintf(line + n, sizeof line - (size_t)n, " %d:%s@%u+%u/%u%s", loc,
                      vk_format_name((int)vk_state_field(VKS_VATTR_FORMAT, a)), st, vk_state_field(VKS_VATTR_OFFSET, a),
                      vk_state_field(VKS_VSTREAM_STRIDE, v), vk_state_field(VKS_VSTREAM_DIVISOR, v) ? " per instance" : "");
    }
    vk_trace_log("  vertex attributes:%s", n ? line : " none");
    n = 0;   // the first two vertices of the buffers as the game wrote them (raw words, before the format's decoding)
    for (int loc = 0; loc < 16 && n < (int)sizeof line - 120; loc++) {
        if (!(p->stage[0]->inputs_mask >> loc & 1)) continue;
        const uint8_t *a = (const uint8_t *)&g_st.vattr[loc];
        uint32_t st = vk_state_field(VKS_VATTR_STREAM, a), off = vk_state_field(VKS_VATTR_OFFSET, a);
        uint32_t stride = vk_state_field(VKS_VSTREAM_STRIDE, (const uint8_t *)&g_st.vstream[st]);
        uint64_t avail = 0;
        const uint8_t *m = g_st.vb[st].addr ? gfx_gpu_to_host(g_st.vb[st].addr + off, &avail) : NULL;
        n += snprintf(line + n, sizeof line - (size_t)n, " %d:", loc);
        for (uint32_t v = 0; v < 2 && m; v++)
            for (uint32_t i = 0; i < 3 && (uint64_t)v * stride + i * 4 + 4 <= avail; i++) {
                uint32_t word;
                memcpy(&word, m + v * stride + i * 4, 4);
                n += snprintf(line + n, sizeof line - (size_t)n, "%s%08x", i ? "." : v ? "|" : "", word);
            }
    }
    vk_trace_log("  first vertices:%s", n ? line : " none");
}

static void draw(VkRec *r, Draw *d) {
    if (d->mode == NVN_DRAW_PRIMITIVE_PATCHES) g_patch_draws++;
    if (!g_st.render_enable) {
        vk_trace_log("draw: rendering disabled (SetRenderEnable): not drawn");
        g_disabled++;
        return;
    }
    if (vk_light_draw(r)) return;   // a step without a picture: the next picture draws it again (frame-pipeline.md#light-replay)
    VkIndPlan ind = {0};
    if (d->ind && !vk_indirect_check(d, &ind)) {   // logged and counted there
        g_skipped += ind.records != 0;
        return;
    }
    int restart_ok;
    VkPrimitiveTopology topo = vk_state_topology(d->mode, &restart_ok);
    if ((int)topo < 0 && d->mode != NVN_DRAW_PRIMITIVE_QUADS) {
        vk_exec_once("topology", "vk exec: primitive %d has no Vulkan topology (line loops, quad strips, polygons): "
                     "skipped", d->mode);
        g_skipped++;
        return;
    }
    if (d->mode == NVN_DRAW_PRIMITIVE_QUADS) topo = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    // the render targets first: their formats are in the pipeline's key
    if (!vk_exec_begin_pass(r)) {
        vk_exec_once("no target", "vk exec: a draw with no render target: skipped");
        g_skipped++;
        return;
    }
    VkGfxKey k;
    VkShader *vs = NULL;
    VkPipe *p = make_key(&k, r, topo, &vs) ? draw_pipe(&k, r) : NULL;
    if (!p || !p->pipe || skipped_shader(p)) {
        trace_no_pipeline(p);
        g_skipped++;
        return;
    }
    for (int i = 0; i < (g_st.nvp ? g_st.nvp : 1); i++)
        if (g_st.vp_swizzle[i] != VP_SWIZZLE_IDENTITY) {
            vk_trace_log("  viewport %d swizzle %#x is not applied", i, g_st.vp_swizzle[i]);
            vk_exec_once("viewport swizzle", "vk exec: a draw under viewport swizzle %#x (viewport %d): not applied "
                         "(fs %.12s)", g_st.vp_swizzle[i], i, p->stage[1] ? p->stage[1]->key : "-");
        }
    if (p->stage[2] && p->stage[2]->layer_is_viewport && (uint32_t)g_st.nvp > r->layers)
        vk_exec_once("viewport layer", "vk exec: a viewport mask over %d viewports into %u layers (fs %.12s): copies past "
                     "the last layer are not defined in Vulkan", g_st.nvp, r->layers, p->stage[1] ? p->stage[1]->key : "-");
    if (k.shader[3] || k.shader[4]) {   // the stadium's grass, the sea of clouds (docs/dev/game/rendering.md)
        if (!g_tess_draws++)
            rt_log("vk exec: first draw with tessellation stages: program %#llx, primitive %d, patch size %d",
                   (unsigned long long)g_st.program, d->mode, k.patch_points);
    }
    uint32_t fixn = has_viewport_fix(p->stage[2]) ? 16 : k.vp_fix ? 1 : 0, used = p->stage[2] ? 16 : 1;
    viewports(r, fixn, used, p->stage[0] ? p->stage[0]->key : "-",
              p->stage[2] ? p->stage[2]->key : "-");   // before binding: the fan-out program reads r->vp_k
    if (r->observe_views) r->view_sample = NULL;
    if (r->scene_effects || vk_scene_on) r->post_input = VK_NULL_HANDLE;
    if (!vk_exec_bind(r, p, VK_PIPELINE_BIND_POINT_GRAPHICS, NULL, d->base_instance)) {
        vk_trace_log("draw of program %#llx: binding failed: skipped", (unsigned long long)g_st.program);
        g_skipped++;
        return;
    }
    // doc: docs/dev/reference/vk-backend.md#the-scene-producer
    int scene_end = vk_scene_on ? vk_scene_draw(r, p, &k) : 0;
    if (scene_end) {
        if (scene_end > 0) vk_scene_evaluate(r);
        // A resolve can bind its own graphics or compute descriptors. Restore the reader's complete set.
        if (!vk_exec_bind(r, p, VK_PIPELINE_BIND_POINT_GRAPHICS, NULL, d->base_instance)) {
            g_skipped++;
            return;
        }
    }
    if (p->roles && r->scene_effects) p = vk_quality_pass(r, p, &k);
    if (!vk_exec_begin_pass(r)) {   // binding may have closed it to fill a texture
        vk_trace_log("draw: no render target after binding: skipped");
        g_skipped++;
        return;
    }
    if (r->bound_graphics != p->pipe) {
        vkCmdBindPipeline(r->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p->pipe);
        r->bound_graphics = p->pipe;
    }
    if (p->push) vkCmdPushConstants(r->cb, p->layout, p->push, 0, VK_POSITION_FIX_BYTES, r->vp_k[0]);
    if (!d->ind && !indices(r, d, &topo)) {   // an indirect draw binds its indices as it records
        vk_trace_log("draw of program %#llx: indices unusable: skipped", (unsigned long long)g_st.program);
        g_skipped++;
        return;
    }
    dynamic_state(r, topo);
    bind_vertex_buffers(r, &k);
    uint32_t inst = d->instances ? d->instances : 1;
    if (vk_trace_full()) {
        char label[96];
        snprintf(label, sizeof label, "draw %llu: vs %.8s fs %.8s, %u x %u%s", (unsigned long long)g_draws,
                 p->stage[0] ? p->stage[0]->key : "-", p->stage[1] ? p->stage[1]->key : "-", d->count, inst,
                 d->ind ? " indirect" : "");
        vk_gputime_trace_mark(r->cb, label);
    }
    if (d->ind) {
        if (!vk_indirect_record(r, d, &ind)) {
            g_skipped++;
            return;
        }
    } else if (d->indexed) {
        if (p->court == COURT_PAINT && vk_court_paint(r, p, &k, d)) dynamic_state(r, topo);
        vkCmdDrawIndexed(r->cb, d->count, inst, d->first, d->base_vertex, d->base_instance);
        if (p->court == COURT_STRIPE || p->court == COURT_TURF) vk_court_grass(r, p, &k, d, g_draws);
    } else {
        vkCmdDraw(r->cb, d->count, inst, d->first, d->base_instance);
    }
    if (vk_scene_on) vk_objects_draw(r, p, &k, d);
    if (vk_temporal_active) vk_temporal_draw(r, p, &k, d, g_passes);
    if (r->observe_views) vk_view_record_draw(r, &k, p);
    if (r->scene_effects && p->stage[1] && p->stage[1]->scene_post && !p->stage[2] && !p->stage[3] &&
        !p->stage[4] && !d->ind && d->count == 3 && inst == 1)
        vk_quality_draw(r, 1);
    else if (r->scene_effects && r->depth && (r->color[2] || r->color[0]) &&
             vk_state_field(VKS_DS_DEPTH_TEST, g_st.ds) && vk_state_field(VKS_DS_DEPTH_WRITE, g_st.ds))
        vk_quality_draw(r, 0);
    g_draws++;
    note_recent(g_st.program, p->stage[0] ? p->stage[0]->key : NULL, p->stage[1] ? p->stage[1]->key : NULL, &k);
    if (vk_trace_active()) trace_draw(r, d, p, topo), vk_trace_pixel(r, g_draws, p->stage[0], p->stage[1]);
}

H(h_draw_arrays) { (void)op; Draw d = {(int32_t)w[0], 0, 0, (uint32_t)w[2], (uint32_t)w[1], 1, 0, 0, 0}; draw(r, &d); }
H(h_draw_arrays_inst) {
    (void)op;
    Draw d = {(int32_t)w[0], 0, 0, (uint32_t)w[2], (uint32_t)w[1], (uint32_t)w[4], (uint32_t)w[3], 0, 0};
    draw(r, &d);
}
H(h_draw_elements) { (void)op; Draw d = {(int32_t)w[0], 1, (int32_t)w[1], (uint32_t)w[2], 0, 1, 0, 0, w[3]}; draw(r, &d); }
H(h_draw_elements_bv) {
    (void)op;
    Draw d = {(int32_t)w[0], 1, (int32_t)w[1], (uint32_t)w[2], 0, 1, 0, (int32_t)w[4], w[3]};
    draw(r, &d);
}
H(h_draw_elements_inst) {   // mode, type, count, indices, base vertex, base instance, instances
    (void)op;
    Draw d = {(int32_t)w[0], 1, (int32_t)w[1], (uint32_t)w[2], 0, (uint32_t)w[6], (uint32_t)w[5], (int32_t)w[4], w[3]};
    draw(r, &d);
}
// doc: docs/dev/reference/vk-backend.md#indirect-draws
static void draw_indirect(VkRec *r, Draw *d) {
    if (d->ind) draw(r, d);
    else vk_exec_once("indirect 0", "vk exec: an indirect draw with its arguments at address 0: skipped");
}
H(h_draw_arrays_ind) { (void)op; Draw d = {.mode = (int32_t)w[0], .ind = w[1], .max = 1}; draw_indirect(r, &d); }
H(h_draw_elements_ind) {   // mode, index type, index buffer, arguments
    (void)op;
    Draw d = {.mode = (int32_t)w[0], .indexed = 1, .type = (int32_t)w[1], .index_addr = w[2], .ind = w[3], .max = 1};
    draw_indirect(r, &d);
}
static uint32_t positive(uint64_t w) { return (int32_t)w > 0 ? (uint32_t)w : 0; }
H(h_multi_draw_arrays_ind) {   // mode, arguments, count, max draws, stride
    (void)op;
    Draw d = {.mode = (int32_t)w[0], .ind = w[1], .count_addr = w[2], .max = positive(w[3]), .stride = positive(w[4])};
    draw_indirect(r, &d);
}
H(h_multi_draw_elements_ind) {   // mode, index type, index buffer, arguments, count, max draws, stride
    (void)op;
    Draw d = {.mode = (int32_t)w[0], .indexed = 1, .type = (int32_t)w[1], .index_addr = w[2], .ind = w[3],
              .count_addr = w[4], .max = positive(w[5]), .stride = positive(w[6])};
    draw_indirect(r, &d);
}

H(h_dispatch) {
    (void)op;
    if (!g_st.render_enable) return;
    if (r->observe_views) vk_view_refuse(VIEW_TRANSFER);
    uint32_t mask, g[3] = {(uint32_t)w[0], (uint32_t)w[1], (uint32_t)w[2]};
    uint64_t sh[8];
    if (!g[0] || !g[1] || !g[2] || !vk_program_get(g_st.program, &mask, sh) || !(mask & NVN_SHADER_STAGE_COMPUTE_BIT)) {
        if (g[0] && g[1] && g[2]) {
            vk_exec_once("dispatch", "vk exec: a dispatch with no compute program bound: skipped");
            g_compute_skipped++;
        }
        return;
    }
    VkShader *cs = vk_shader_get(sh[5]);
    VkPipe *p = cs && cs->module ? vk_pipe_compute(cs) : NULL;
    if (!p || !p->pipe) {
        g_compute_shader_skipped += !cs || !cs->module;
        g_compute_skipped++;
        return;
    }
    vk_exec_end_pass(r);
    r->light_stale = 0, r->light_nout = 0, r->light_why = NULL;   // vk_light_bound fills them during the bind
    if (!vk_exec_bind(r, p, VK_PIPELINE_BIND_POINT_COMPUTE, g, 0)) {
        g_compute_skipped++;
        return;
    }
    if (vk_light_dispatch(r)) return;   // a step without a picture, a binding stale (frame-pipeline.md#light-replay)
    if (vk_scene_on && vk_scene_dispatch(r)) {   // the view ends before this dispatch: its work used the compute point
        vk_scene_evaluate(r);
        if (!vk_exec_bind(r, p, VK_PIPELINE_BIND_POINT_COMPUTE, g, 0)) {
            g_compute_skipped++;
            return;
        }
    }
    vkCmdBindPipeline(r->cb, VK_PIPELINE_BIND_POINT_COMPUTE, p->pipe);
    if (vk_trace_full()) {
        char label[96];
        snprintf(label, sizeof label, "dispatch %ux%ux%u", g[0], g[1], g[2]);
        vk_gputime_trace_mark(r->cb, label);
    }
    vkCmdDispatch(r->cb, g[0], g[1], g[2]);
    vk_exec_barrier(r->cb);
    g_dispatches++;
    note_recent(0, cs->key, NULL, NULL);
    vk_trace_log("dispatch %ux%ux%u: cs %.12s", g[0], g[1], g[2], cs->key);
}

// ---- the table
static void init(void) {
    static const struct { int id; Handler h; } T[] = {
#define E(n, h) {NVN_ID_nvnCommandBuffer##n, h}
        E(BindProgram, h_bind_program), E(BindUniformBuffer, h_bind_ubo), E(BindUniformBuffers, h_bind_ubos),
        E(BindUniformBuffersDeferred, h_bind_ubos), E(BindStorageBuffer, h_bind_ssbo), E(BindStorageBuffers, h_bind_ssbos),
        E(BindStorageBuffersDeferred, h_bind_ssbos), E(BindTexture, h_bind_tex), E(BindTextures, h_bind_texs),
        E(BindTexturesDeferred, h_bind_texs), E(BindImage, h_bind_img), E(BindImages, h_bind_imgs),
        E(BindImagesDeferred, h_bind_imgs), E(BindSeparateTexture, h_bind_septex), E(BindSeparateTextures, h_bind_septexs),
        E(BindSeparateTexturesDeferred, h_bind_septexs), E(BindSeparateSampler, h_bind_sepsmp),
        E(BindSeparateSamplers, h_bind_sepsmps), E(BindSeparateSamplersDeferred, h_bind_sepsmps),
        E(BindVertexBuffer, h_bind_vb), E(BindVertexBuffers, h_bind_vbs), E(BindVertexAttribState, h_vattr),
        E(BindVertexStreamState, h_vstream), E(BindBlendState, h_blend), E(BindColorState, h_color),
        E(BindChannelMaskState, h_channel), E(BindDepthStencilState, h_ds), E(BindMultisampleState, h_ms),
        E(BindPolygonState, h_poly), E(SetRenderTargets, h_targets), E(SetViewports, h_viewports),
        E(SetViewport, h_viewport), E(SetScissors, h_scissors), E(SetScissor, h_scissor), E(SetDepthRange, h_depth_range),
        E(SetDepthRanges, h_depth_ranges),
        E(SetBlendColor, h_blend_color), E(SetStencilRef, h_stencil_ref), E(SetStencilMask, h_stencil_mask),
        E(SetStencilValueMask, h_stencil_vmask), E(SetDepthBounds, h_depth_bounds),
        E(SetPolygonOffsetClamp, h_poly_offset), E(SetDepthClamp, h_depth_clamp), E(SetRasterizerDiscard, h_discard),
        E(SetSampleMask, h_sample_mask), E(SetPointSize, h_point_size), E(SetLineWidth, h_line_width),
        E(SetAlphaRef, h_alpha_ref), E(SetPrimitiveRestart, h_restart), E(SetPatchSize, h_patch), E(SetViewportSwizzles, h_vp_swizzles),
        E(SetRenderEnable, h_render_enable), E(SetTexturePool, h_tex_pool), E(SetSamplerPool, h_smp_pool),
        E(SetCopyRowStride, h_copy_row), E(SetCopyImageStride, h_copy_img), E(Barrier, h_barrier),
        E(SetConservativeRasterEnable, h_conservative), E(FenceSync, h_nothing), E(WaitSync, h_nothing),
        E(InsertDebugMarker, h_nothing), E(InsertDebugMarkerCompute, h_nothing), E(InsertDebugMarkerGraphics, h_nothing),
        E(PushDebugGroup, h_nothing), E(PushDebugGroupCompute, h_nothing), E(PushDebugGroupGraphics, h_nothing),
        E(PopDebugGroup, h_nothing), E(PopDebugGroupCompute, h_nothing), E(PopDebugGroupGraphics, h_nothing),
        E(SetShaderScratchMemory, h_nothing), E(SetTiledCacheAction, h_nothing), E(SetTiledCacheTileSize, h_nothing),
        E(DiscardColor, h_nothing), E(DiscardDepthStencil, h_nothing), E(DrawArrays, h_draw_arrays),
        E(DrawArraysInstanced, h_draw_arrays_inst), E(DrawElements, h_draw_elements),
        E(DrawElementsBaseVertex, h_draw_elements_bv), E(DrawElementsInstanced, h_draw_elements_inst),
        E(DrawArraysIndirect, h_draw_arrays_ind), E(DrawElementsIndirect, h_draw_elements_ind),
        E(MultiDrawArraysIndirectCount, h_multi_draw_arrays_ind),
        E(MultiDrawElementsIndirectCount, h_multi_draw_elements_ind),
        E(DispatchCompute, h_dispatch), E(ClearBuffer, h_xfer), E(ClearTexture, h_xfer), E(ClearTexturei, h_xfer),
        E(ClearTextureui, h_xfer), E(ClearDepthStencil, h_xfer), E(ClearColor, h_xfer), E(ClearColori, h_xfer),
        E(ClearColorui, h_xfer), E(CopyBufferToBuffer, h_xfer), E(CopyBufferToTexture, h_xfer),
        E(CopyTextureToBuffer, h_xfer), E(CopyTextureToTexture, h_xfer), E(UpdateUniformBuffer, h_xfer),
        E(ReportCounter, h_xfer), E(ReportValue, h_xfer), E(SignalEvent, h_xfer), E(WaitEvent, h_xfer),
#undef E
    };
    for (size_t i = 0; i < sizeof T / sizeof *T; i++) g_handlers[T[i].id] = T[i].h;
    g_st.render_enable = 1, g_st.sample_mask = ~0u, g_st.point_size = 1.0f, g_st.line_width = 1.0f;
    for (int i = 0; i < 16; i++) g_st.depth[i][0] = 0, g_st.depth[i][1] = 1, g_st.vp_swizzle[i] = VP_SWIZZLE_IDENTITY;
    g_st.stencil_mask[0] = g_st.stencil_mask[1] = g_st.stencil_vmask[0] = g_st.stencil_vmask[1] = 0xff;
    // the state objects' defaults, as their SetDefaults write them (tools/survey/nvn_state_layout.py)
    static const uint8_t DS[8] = {0x22, 0, 0, 0, 0x18, 0x11, 0x18, 0x11};
    memcpy(g_st.ds, DS, 8);
    g_st.color = 0x08030000u, g_st.channel_mask = ~0u, g_st.poly = 0x14;
    for (int t = 0; t < 8; t++) {
        static const uint8_t B[8] = {0, 0, 0x0c, 0x11, 0x02, 0x01, 0x02, 0x01};
        memcpy(g_st.blend[t], B, 8);
        g_st.blend[t][0] = (uint8_t)t;
    }
    if (!vk_buf_make(&g_default_attr, 16, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                     VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, "default attribute"))
        rt_fatal("vk: no memory for the default vertex attribute");
    static const float ONE[4] = {0, 0, 0, 1};
    memcpy(g_default_attr.a.map, ONE, 16);
}

void vk_exec_record(VkJob *job, VkCommandBuffer cb) {
    if (!g_ready) init(), g_ready = 1;
    VkRec r = {job, cb};
    vk_light_job(&r);
    uint32_t threshold = g_vkcfg.first_submit_draws;
    if (job->count <= threshold) threshold = 0;
    uint64_t first_draw = g_draws;
    r.targets_dirty = 1;
    r.observe_views = vk_view_observing();
    r.scene_effects = vk_quality_gtao() || vk_scene_smaa();
    uint64_t skipped_before = g_skipped;
    g_nrecent = 0;
    vk_tex_frame(job->seq);
    vk_pool_sync(cb, job->arena);
    vk_tex_prefetch_job(cb, job->arena, job->seq);   // images of textures prepared ahead, within the present's budget
    for (const uint8_t *p = job->ops, *end = job->ops + job->bytes; p < end;) {
        const NvnOp *op = (const NvnOp *)p;
        if (!op->words) {
            if (r.observe_views) vk_view_refuse(VIEW_SEQUENCE);
            break;
        }
        Handler h = op->proc < NVN_ID_COUNT ? g_handlers[op->proc] : NULL;
        if (!h && r.observe_views) vk_view_refuse(VIEW_SEQUENCE);
        if (vk_light_census) vk_light_op(&r, op, NVN_OP_WORDS(op));
        if (h) h(&r, op, NVN_OP_WORDS(op));
        else if (op->proc < NVN_ID_COUNT && !g_unimpl[op->proc]++)
            rt_log("vk exec: %s is not implemented in the Vulkan back end: it has no effect", nvn_cmd_name(op->proc));
        p += op->words * 8u;
        // Only between guest operations, after a closed pass and all of its motion draws.
        // doc: docs/dev/reference/vk-backend.md#early-submission
        if (threshold && !r.rendering && p < end && g_draws - first_draw >= threshold) {
            threshold = 0;
            VkCommandBuffer next = vk_sync_submit_prefix(job);
            if (next) {
                cb = r.cb = next;
                vk_exec_invalidate_graphics(&r);
                r.index_buffer = VK_NULL_HANDLE;
            }
        }
    }
    if (r.observe_views && g_skipped != skipped_before) vk_view_refuse(VIEW_SEQUENCE);
    vk_exec_end_pass(&r);
    if (r.index_requests) {
        __atomic_fetch_add(&g_index_requests, r.index_requests, __ATOMIC_RELAXED);
        __atomic_fetch_add(&g_index_repeated, r.index_repeated, __ATOMIC_RELAXED);
    }
    if (r.vertices.requests) {
        __atomic_fetch_add(&g_vertex_requests, r.vertices.requests, __ATOMIC_RELAXED);
        __atomic_fetch_add(&g_vertex_calls, r.vertices.calls, __ATOMIC_RELAXED);
    }
    if (r.bank_requests) {
        __atomic_fetch_add(&g_bank_requests, r.bank_requests, __ATOMIC_RELAXED);
        __atomic_fetch_add(&g_bank_hits, r.bank_hits, __ATOMIC_RELAXED);
        __atomic_fetch_add(&g_bank_bytes_saved, r.bank_bytes_saved, __ATOMIC_RELAXED);
    }
    if (r.graphics_writes) {
        __atomic_fetch_add(&g_graphics_writes, r.graphics_writes, __ATOMIC_RELAXED);
        __atomic_fetch_add(&g_saved_writes, r.saved_writes, __ATOMIC_RELAXED);
        __atomic_fetch_add(&g_reused_sets, r.reused_sets, __ATOMIC_RELAXED);
    }
    // doc: docs/dev/reference/vk-backend.md#transfers-reports-and-events
    // The GPU's writes to the game's memory made visible to the CPU before the job's completion is signalled (the
    // guest reads them after its fence; Vulkan's host access rule).
    VkMemoryBarrier2 mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, NULL, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                           VK_ACCESS_2_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT};
    VkDependencyInfo di = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO, NULL, 0, 1, &mb};
    vkCmdPipelineBarrier2(cb, &di);
}

void vk_exec_counts(uint64_t *draws, uint64_t *dispatches, uint64_t *passes, uint64_t *skipped, uint64_t *compute_skipped) {
    *draws = __atomic_load_n(&g_draws, __ATOMIC_RELAXED), *dispatches = __atomic_load_n(&g_dispatches, __ATOMIC_RELAXED);
    *compute_skipped = __atomic_load_n(&g_compute_skipped, __ATOMIC_RELAXED);
    *passes = __atomic_load_n(&g_passes, __ATOMIC_RELAXED), *skipped = __atomic_load_n(&g_skipped, __ATOMIC_RELAXED);
}

void vk_exec_stats_log(void) {
    rt_log("vk exec: %llu draws (%llu with tessellation stages), %llu dispatches, %llu skipped (logged above by "
           "reason), %llu render passes", (unsigned long long)g_draws, (unsigned long long)g_tess_draws,
           (unsigned long long)g_dispatches, (unsigned long long)(g_skipped + g_compute_skipped), (unsigned long long)g_passes);
    rt_log("vk exec: skipped %llu graphics draws and %llu compute dispatches (%llu without a usable compute shader)",
           (unsigned long long)g_skipped, (unsigned long long)g_compute_skipped, (unsigned long long)g_compute_shader_skipped);
    rt_log("vk exec: %llu draws under SetRenderEnable(false) (not drawn), %llu PATCHES draws, %llu binds of programs "
           "with tessellation stages", (unsigned long long)g_disabled, (unsigned long long)g_patch_draws,
           (unsigned long long)g_tess_binds);
    vk_indirect_stats_log();
    rt_log("vk exec: index buffers: %llu of %llu requests repeat the recorded binding",
           (unsigned long long)__atomic_exchange_n(&g_index_repeated, 0, __ATOMIC_RELAXED),
           (unsigned long long)__atomic_exchange_n(&g_index_requests, 0, __ATOMIC_RELAXED));
    rt_log("vk exec: vertex buffers: %llu calls for %llu slot requests",
           (unsigned long long)__atomic_exchange_n(&g_vertex_calls, 0, __ATOMIC_RELAXED),
           (unsigned long long)__atomic_exchange_n(&g_vertex_requests, 0, __ATOMIC_RELAXED));
    rt_log("vk exec: graphics bank uploads: %llu of %llu reused, %llu bytes of uploads avoided",
           (unsigned long long)__atomic_exchange_n(&g_bank_hits, 0, __ATOMIC_RELAXED),
           (unsigned long long)__atomic_exchange_n(&g_bank_requests, 0, __ATOMIC_RELAXED),
           (unsigned long long)__atomic_exchange_n(&g_bank_bytes_saved, 0, __ATOMIC_RELAXED));
    rt_log("vk exec: graphics descriptors: %llu of %llu writes avoided, %llu complete sets reused",
           (unsigned long long)__atomic_exchange_n(&g_saved_writes, 0, __ATOMIC_RELAXED),
           (unsigned long long)__atomic_exchange_n(&g_graphics_writes, 0, __ATOMIC_RELAXED),
           (unsigned long long)__atomic_exchange_n(&g_reused_sets, 0, __ATOMIC_RELAXED));
    static const char *const VP_WHAT[3] = {"kept inside them (their projection changes)",
                                           "corrected in the program that fans out by its viewport mask",
                                           "corrected in the program's last stage, pushed"};
    const VpCount *const VP[3] = {&g_vp_kept, &g_vp_fanout, &g_vp_pushed};
    for (int k = 0; k < 3; k++) {
        const VpCount *c = VP[k];
        if (c->draws)
            rt_log("vk exec: %llu draws in %llu frames (frames %llu to %llu) had a viewport past the device's limits, "
                   "%s (vk-caps.md#viewport-limits)", (unsigned long long)c->draws, (unsigned long long)c->frames,
                   (unsigned long long)c->first, (unsigned long long)c->last, VP_WHAT[k]);
    }
    for (int i = 0; i < NVN_ID_COUNT; i++)
        if (g_unimpl[i]) rt_log("vk exec: not implemented: %s (%u times)", nvn_cmd_name(i), g_unimpl[i]);
    vk_light_finish();
}

void vk_exec_destroy(void) {
    vk_blit_destroy();
    vk_buf_free(&g_default_attr);
    g_ready = 0;
}
