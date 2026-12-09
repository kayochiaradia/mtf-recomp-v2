// The replay of a submission: NVN commands in stream order into one Vulkan command buffer, on the replay thread.
// doc: docs/dev/reference/vk-backend.md#replay
//
// One handler per command (a table by procedure id); a command with no handler is logged once by name and has no
// effect. State commands write g_st (it persists across submissions, as the console's GPU state); a draw turns the
// state into a pipeline key, a descriptor set and dynamic state, opening a render pass on the current render targets
// when none is open. A pass closes when the render targets change, at a barrier, before a copy or clear outside it,
// and at the end of the submission, each time with a full memory barrier: coarse ordering that is always correct.
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "nvn/nvn.h"
#include "nvn/nvn_ids.h"
#include "vk_exec.h"

VkNvnState g_st;
int g_depth_minus_one = 0, g_lower_left = 0;
static VkBuf g_default_attr;     // (0, 0, 0, 1): what an attribute without a format reads
static int g_ready;               // init() ran for this back end (vk_exec_destroy: the next one runs it again)
static uint64_t g_draws, g_skipped, g_dispatches, g_passes, g_tess_draws;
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
    vkCmdEndRendering(r->cb);
    vk_exec_barrier(r->cb);
    r->rendering = 0;
}

// ---- render passes
static const VkTexView *target(uint32_t id, const char *what) { return id ? vk_tex_view(id, "target", what) : NULL; }

int vk_exec_begin_pass(VkRec *r) {
    if (r->rendering && !r->targets_dirty) return 1;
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
    if (vk_trace_active()) {
        char label[96];
        snprintf(label, sizeof label, "pass %llu: targets %u %u %u %u depth %u, %ux%u", (unsigned long long)g_passes,
                 g_st.nrt > 0 ? g_st.rt[0] : 0, g_st.nrt > 1 ? g_st.rt[1] : 0, g_st.nrt > 2 ? g_st.rt[2] : 0,
                 g_st.nrt > 3 ? g_st.rt[3] : 0, g_st.zt, w, h);
        vk_gputime_trace_mark(r->cb, label);
    }
    // doc: docs/dev/reference/vk-backend.md#render-targets: the targets' common layers (a geometry shader picks one)
    VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO, NULL, 0, {{0, 0}, {w, h}}, layers ? layers : 1, 0, ncolor, ca,
                          r->depth && r->depth->depth ? &za : NULL, r->depth && r->depth->stencil ? &sa : NULL};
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
static void handles(uint32_t *t, int cap, const uint64_t *w, int many) {
    int s = (int32_t)w[0], first = (int32_t)w[1], n = many ? (int32_t)w[2] : 1;
    (void)s;
    const uint64_t *h = many ? w + 3 : w + 2;
    for (int i = 0; i < n; i++)
        if (first + i >= 0 && first + i < cap) t[first + i] = (uint32_t)h[i];
}
H(h_bind_tex) { UNUSED; if (stage_ok((int32_t)w[0])) handles(g_st.tex[(int32_t)w[0]], 32, w, 0); }
H(h_bind_texs) { UNUSED; if (stage_ok((int32_t)w[0])) handles(g_st.tex[(int32_t)w[0]], 32, w, 1); }
H(h_bind_img) { UNUSED; if (stage_ok((int32_t)w[0])) handles(g_st.img[(int32_t)w[0]], 8, w, 0); }
H(h_bind_imgs) { UNUSED; if (stage_ok((int32_t)w[0])) handles(g_st.img[(int32_t)w[0]], 8, w, 1); }
H(h_bind_septex) { UNUSED; if (stage_ok((int32_t)w[0])) handles(g_st.sep_tex[(int32_t)w[0]], 128, w, 0); }
H(h_bind_septexs) { UNUSED; if (stage_ok((int32_t)w[0])) handles(g_st.sep_tex[(int32_t)w[0]], 128, w, 1); }
H(h_bind_sepsmp) { UNUSED; if (stage_ok((int32_t)w[0])) handles(g_st.sep_smp[(int32_t)w[0]], 32, w, 0); }
H(h_bind_sepsmps) { UNUSED; if (stage_ok((int32_t)w[0])) handles(g_st.sep_smp[(int32_t)w[0]], 32, w, 1); }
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
    k->patch_points = (uint8_t)(g_st.patch_size > 0 ? g_st.patch_size : 3);
    k->point_size = g_st.point_size;
    uint32_t af = vk_state_field(VKS_COLOR_ALPHA_FUNC, (const uint8_t *)&g_st.color);
    if (af != NVN_ALPHA_FUNC_ALWAYS && af)
        vk_exec_once("alpha test", "vk exec: the fixed alpha test (func %u, ref %g) is not drawn: no shader patch yet", af,
                     g_st.alpha_ref);
    return 1;
}

// doc: docs/dev/reference/vk-caps.md#viewport-limits
typedef struct { uint64_t draws, frames, first, last; } VpCount;   // draws whose viewport was past the limits
static VpCount g_vp_kept, g_vp_fixed;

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

// The draw's viewports as the device takes them (vk_viewport.c), with the window origin's flip. fix: the program
// fans out by its viewport mask and corrects each vertex itself (its viewport_fix binding, r->vp_k), so a viewport
// past the limits becomes the target's extent and keeps the game's projection; any other is kept inside them, logged
// once per program (vs, gs: its keys) so the programs a correction would need are named.
static void viewports(VkRec *r, int fix, const char *vs, const char *gs) {
    static int on = -1;   // --vk-viewport-fix 0: every viewport kept inside the limits, as before 2026-12-08
    if (on < 0) on = (int)cfg_int("vk-viewport-fix");
    const VkPhysicalDeviceLimits *l = &g_vk.caps.limits;
    VkVpLimits lim = {(float)l->maxViewportDimensions[0], (float)l->maxViewportDimensions[1], l->viewportBoundsRange[0],
                      l->viewportBoundsRange[1]};
    uint32_t nvp = g_st.nvp ? (uint32_t)g_st.nvp : 1, nsc = g_st.nsc ? (uint32_t)g_st.nsc : 1;
    if (!g_vk.caps.feat.multiViewport) nvp = nsc = 1;
    if (nvp < nsc) nvp = nsc;
    int kept = 0, fixed = 0;
    for (uint32_t i = 0; i < 16; i++) r->vp_k[i][0] = r->vp_k[i][1] = 1, r->vp_k[i][2] = r->vp_k[i][3] = 0;
    for (uint32_t i = 0; i < nvp; i++) {
        VkViewport *v = &r->vp[i];
        *v = g_st.nvp ? g_st.vp[i] : (VkViewport){0, 0, (float)r->width, (float)r->height, 0, 1};
        float n = g_st.depth[i][0], f = g_st.depth[i][1];   // Vulkan's range is 0..1 (no depth_range_unrestricted)
        v->minDepth = n < 0 ? 0 : n > 1 ? 1 : n;
        v->maxDepth = f < 0 ? 0 : f > 1 ? 1 : f;
        // doc: docs/dev/reference/vk-backend.md#window-origin
        if (!g_lower_left) v->y += v->height, v->height = -v->height;   // upper left: NDC +1 on row y
        if (v->width <= 0) v->width = 1;
        VkViewport game = *v;
        int corrected = fix && on && vk_viewport_correct(v, r->vp_k[i], &lim, (float)r->width, (float)r->height);
        if (corrected) fixed = 1;
        else if (vk_viewport_clamp(v, &lim)) kept = 1;
        else continue;
        char what[24];
        snprintf(what, sizeof what, "vp %.8s %.8s", vs, gs);
        vk_exec_once(corrected ? "viewport fix" : what, "vk exec: viewport %u (%g,%g %gx%g) past this device's limits "
                     "(%gx%g, bounds %g..%g): %s (vs %.12s gs %.12s; docs/dev/reference/vk-caps.md#viewport-limits)", i,
                     game.x, game.y, game.width, game.height, lim.max_w, lim.max_h, lim.lo, lim.hi, corrected ? "corrected "
                     "in the program that fans out by its viewport mask" : "kept inside them, that pass's projection "
                     "changes", vs, gs);
    }
    r->nvp = nvp;
    if (fixed) vp_note(&g_vp_fixed);
    if (kept) vp_note(&g_vp_kept);
}

// ---- the graphics state sent at a draw (--vk-dyn-diff)
// doc: docs/dev/reference/vk-backend.md#state-sent-when-changed
// dynamic_state, bind_vertex_buffers and the pipeline bind make their calls through a Sink. 0 makes them on the command
// buffer at every draw, as before 2026-12-08. 1 records them in the draw's VkCbState without making them, then
// send_changed makes only those whose value the command buffer does not hold (r->held: every graphics pipeline has the
// same dynamic states, vk_pipe.c, so a pipeline bind keeps them, and only this file sets them). 2 (check) makes them as
// 0, decides and records as 1 without making them, and compares what 1 would leave with the draw's state.
static int g_diff;
static uint64_t g_calls, g_avoided, g_mismatch;   // the full path's calls; those 1 does not make; the check's differences

typedef struct { VkCommandBuffer cb; VkCbState *st; } Sink;   // calls made on cb (NULL: not), recorded in st (NULL: not)

static void c_viewports(const Sink *s, uint32_t n, const VkViewport *v) {
    if (s->cb) vkCmdSetViewportWithCount(s->cb, n, v);
    if (s->st) s->st->vp.n = n, memcpy(s->st->vp.v, v, n * sizeof *v), s->st->set |= 1u << DS_VP;
}

static void c_scissors(const Sink *s, uint32_t n, const VkRect2D *r) {
    if (s->cb) vkCmdSetScissorWithCount(s->cb, n, r);
    if (s->st) s->st->sc.n = n, memcpy(s->st->sc.r, r, n * sizeof *r), s->st->set |= 1u << DS_SC;
}

static void c_one(const Sink *s, int b, uint32_t v) {   // the calls with one value: DS_CULL .. DS_RESTART
    if (s->cb) switch (b) {
        case DS_CULL: vkCmdSetCullMode(s->cb, v); break;
        case DS_FRONT: vkCmdSetFrontFace(s->cb, (VkFrontFace)v); break;
        case DS_TOPO: vkCmdSetPrimitiveTopology(s->cb, (VkPrimitiveTopology)v); break;
        case DS_DEPTH_TEST: vkCmdSetDepthTestEnable(s->cb, v); break;
        case DS_DEPTH_WRITE: vkCmdSetDepthWriteEnable(s->cb, v); break;
        case DS_DEPTH_OP: vkCmdSetDepthCompareOp(s->cb, (VkCompareOp)v); break;
        case DS_BOUNDS_TEST: vkCmdSetDepthBoundsTestEnable(s->cb, v); break;
        case DS_STENCIL_TEST: vkCmdSetStencilTestEnable(s->cb, v); break;
        case DS_DISCARD: vkCmdSetRasterizerDiscardEnable(s->cb, v); break;
        case DS_BIAS_ON: vkCmdSetDepthBiasEnable(s->cb, v); break;
        default: vkCmdSetPrimitiveRestartEnable(s->cb, v); break;
        }
    if (s->st) s->st->one[b - DS_CULL] = v, s->st->set |= 1u << b;
}

static const VkStencilFaceFlags FACE[2] = {VK_STENCIL_FACE_FRONT_BIT, VK_STENCIL_FACE_BACK_BIT};

static void c_stencil_op(const Sink *s, int f, VkStencilOp fail, VkStencilOp pass, VkStencilOp dfail, VkCompareOp op) {
    if (s->cb) vkCmdSetStencilOp(s->cb, FACE[f], fail, pass, dfail, op);
    if (s->st) {
        uint32_t *o = s->st->stencil_op[f];
        o[0] = fail, o[1] = pass, o[2] = dfail, o[3] = op, s->st->set |= 1u << (DS_STENCIL_OP + f);
    }
}

static void c_stencil(const Sink *s, int b, int f, uint32_t v) {   // b: DS_STENCIL_REF, _WRITE or _COMPARE; f: face
    if (s->cb) switch (b) {
        case DS_STENCIL_REF: vkCmdSetStencilReference(s->cb, FACE[f], v); break;
        case DS_STENCIL_WRITE: vkCmdSetStencilWriteMask(s->cb, FACE[f], v); break;
        default: vkCmdSetStencilCompareMask(s->cb, FACE[f], v); break;
        }
    if (s->st) s->st->stencil[(b - DS_STENCIL_REF) / 2][f] = v, s->st->set |= 1u << (b + f);
}

static void c_bounds(const Sink *s, float lo, float hi) {
    if (s->cb) vkCmdSetDepthBounds(s->cb, lo, hi);
    if (s->st) s->st->bounds[0] = lo, s->st->bounds[1] = hi, s->st->set |= 1u << DS_BOUNDS;
}

static void c_bias(const Sink *s, float constant, float clamp, float slope) {
    if (s->cb) vkCmdSetDepthBias(s->cb, constant, clamp, slope);
    if (s->st) s->st->bias[0] = constant, s->st->bias[1] = clamp, s->st->bias[2] = slope, s->st->set |= 1u << DS_BIAS;
}

static void c_blend(const Sink *s, const float c[4]) {
    if (s->cb) vkCmdSetBlendConstants(s->cb, c);
    if (s->st) memcpy(s->st->blend, c, sizeof s->st->blend), s->st->set |= 1u << DS_BLEND;
}

static void c_line_width(const Sink *s, float w) {
    if (s->cb) vkCmdSetLineWidth(s->cb, w);
    if (s->st) s->st->line_width = w, s->st->set |= 1u << DS_LINE_WIDTH;
}

static void c_pipeline(const Sink *s, VkPipeline p) {
    if (s->cb) vkCmdBindPipeline(s->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    if (s->st) s->st->pipe = p, s->st->set |= 1u << DS_PIPE;
}

static void c_vb(const Sink *s, uint32_t i, VkBuffer b, VkDeviceSize off, VkDeviceSize size, VkDeviceSize stride) {
    if (s->cb) vkCmdBindVertexBuffers2(s->cb, i, 1, &b, &off, &size, &stride);
    if (s->st) {
        VkCbState *t = s->st;
        t->vb[i] = b, t->voff[i] = off, t->vsize[i] = size, t->vstride[i] = stride, t->vb_set |= 1u << i;
    }
}

static void dynamic_state(VkRec *r, VkPrimitiveTopology topo, const Sink *sk) {
    VkRect2D sc[16];
    uint32_t nvp = r->nvp, nsc = g_st.nsc ? (uint32_t)g_st.nsc : 1;   // viewports(): nvp is at least nsc
    if (!g_vk.caps.feat.multiViewport) nsc = 1;
    if (nsc < nvp) nsc = nvp;
    for (uint32_t i = 0; i < nsc; i++) {
        VkRect2D s = g_st.nsc ? g_st.sc[i] : (VkRect2D){{0, 0}, {r->width, r->height}};
        if (s.offset.x < 0) s.extent.width = (uint32_t)((int32_t)s.extent.width + s.offset.x > 0 ? (int32_t)s.extent.width + s.offset.x : 0), s.offset.x = 0;
        if (s.offset.y < 0) s.extent.height = (uint32_t)((int32_t)s.extent.height + s.offset.y > 0 ? (int32_t)s.extent.height + s.offset.y : 0), s.offset.y = 0;
        sc[i] = s;
    }
    c_viewports(sk, nvp, r->vp);
    c_scissors(sk, nsc, sc);
    static const VkCullModeFlags CULL[4] = {VK_CULL_MODE_NONE, VK_CULL_MODE_FRONT_BIT, VK_CULL_MODE_BACK_BIT,
                                            VK_CULL_MODE_FRONT_AND_BACK};
    c_one(sk, DS_CULL, CULL[vk_state_field(VKS_POLY_CULL, (const uint8_t *)&g_st.poly) & 3]);
    c_one(sk, DS_FRONT, vk_state_field(VKS_POLY_FRONT_CCW, (const uint8_t *)&g_st.poly) ? VK_FRONT_FACE_COUNTER_CLOCKWISE
                                                                                       : VK_FRONT_FACE_CLOCKWISE);
    c_one(sk, DS_TOPO, topo);
    const uint8_t *ds = g_st.ds;
    c_one(sk, DS_DEPTH_TEST, vk_state_field(VKS_DS_DEPTH_TEST, ds));
    c_one(sk, DS_DEPTH_WRITE, vk_state_field(VKS_DS_DEPTH_WRITE, ds));
    c_one(sk, DS_DEPTH_OP, vk_state_compare((int)vk_state_field(VKS_DS_DEPTH_FUNC, ds)));
    c_one(sk, DS_BOUNDS_TEST, g_st.depth_bounds && g_vk.caps.depth_bounds);
    c_bounds(sk, g_st.bounds[0], g_st.bounds[1] < g_st.bounds[0] ? g_st.bounds[0] : g_st.bounds[1]);
    c_one(sk, DS_STENCIL_TEST, vk_state_field(VKS_DS_STENCIL_TEST, ds));
    c_stencil_op(sk, 0, vk_state_stencil_op((int)vk_state_field(VKS_DS_FRONT_FAIL, ds)),
                 vk_state_stencil_op((int)vk_state_field(VKS_DS_FRONT_PASS, ds)),
                 vk_state_stencil_op((int)vk_state_field(VKS_DS_FRONT_DFAIL, ds)),
                 vk_state_compare((int)vk_state_field(VKS_DS_FRONT_FUNC, ds)));
    c_stencil_op(sk, 1, vk_state_stencil_op((int)vk_state_field(VKS_DS_BACK_FAIL, ds)),
                 vk_state_stencil_op((int)vk_state_field(VKS_DS_BACK_PASS, ds)),
                 vk_state_stencil_op((int)vk_state_field(VKS_DS_BACK_DFAIL, ds)),
                 vk_state_compare((int)vk_state_field(VKS_DS_BACK_FUNC, ds)));
    c_stencil(sk, DS_STENCIL_REF, 0, g_st.stencil_ref[0]);
    c_stencil(sk, DS_STENCIL_REF, 1, g_st.stencil_ref[1]);
    c_stencil(sk, DS_STENCIL_WRITE, 0, g_st.stencil_mask[0]);
    c_stencil(sk, DS_STENCIL_WRITE, 1, g_st.stencil_mask[1]);
    c_stencil(sk, DS_STENCIL_COMPARE, 0, g_st.stencil_vmask[0]);
    c_stencil(sk, DS_STENCIL_COMPARE, 1, g_st.stencil_vmask[1]);
    c_one(sk, DS_DISCARD, g_st.discard);
    uint32_t pm = vk_state_field(VKS_POLY_MODE, (const uint8_t *)&g_st.poly) & 3;
    uint32_t offs = vk_state_field(VKS_POLY_OFFSET, (const uint8_t *)&g_st.poly);
    c_one(sk, DS_BIAS_ON, (offs >> (pm < 3 ? pm : 2) & 1) != 0);
    c_bias(sk, g_st.bias[1], g_st.bias[2], g_st.bias[0]);
    c_blend(sk, g_st.blend_color);
    float lw = g_st.line_width > 0 ? g_st.line_width : 1.0f;
    c_line_width(sk, g_vk.caps.wide_lines ? lw : 1.0f);
    int restart_ok;
    vk_state_topology(0, &restart_ok);
    c_one(sk, DS_RESTART, g_st.restart && (topo == VK_PRIMITIVE_TOPOLOGY_LINE_STRIP ||
                                          topo == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP ||
                                          topo == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN));
}

static void bind_vertex_buffers(const VkGfxKey *k, const Sink *sink) {
    VkBuffer b[17];
    VkDeviceSize off[17], size[17], stride[17];
    uint32_t used = 0;
    for (int loc = 0; loc < 16; loc++)
        if (k->vattr[loc] && vk_state_field(VKS_VATTR_FORMAT, (const uint8_t *)&k->vattr[loc]))
            used |= 1u << vk_state_field(VKS_VATTR_STREAM, (const uint8_t *)&k->vattr[loc]);
    for (uint32_t s = 0; s < 16; s++) {
        if (!(used >> s & 1)) continue;
        VkSpan sp;
        VkDeviceSize zn;
        stride[s] = vk_state_field(VKS_VSTREAM_STRIDE, (const uint8_t *)&g_st.vstream[s]);
        if (g_st.vb[s].addr && vk_pool_read(g_st.vb[s].addr, g_st.vb[s].size, &sp)) {
            b[s] = sp.buf, off[s] = sp.off, size[s] = g_st.vb[s].size < sp.avail ? g_st.vb[s].size : sp.avail;
        } else {
            b[s] = vk_pool_zero(&zn), off[s] = 0, size[s] = zn, stride[s] = 0;
            vk_exec_once("vertex buffer", "vk exec: vertex stream %u has no buffer in a memory pool: zeros", s);
        }
        c_vb(sink, s, b[s], off[s], size[s], stride[s]);
    }
    c_vb(sink, 16, g_default_attr.buf, 0, 16, 0);
}

// Where each recorded call's value is (DS_VP and DS_SC: their count, then that many entries).
#define AT(f) {(uint16_t)offsetof(VkCbState, f), (uint16_t)sizeof(((VkCbState *)0)->f)}
static const struct { uint16_t off, size; } FIELD[DS_COUNT] = {
    [DS_VP] = AT(vp.n), [DS_SC] = AT(sc.n), [DS_CULL] = AT(one[0]), [DS_FRONT] = AT(one[1]), [DS_TOPO] = AT(one[2]),
    [DS_DEPTH_TEST] = AT(one[3]), [DS_DEPTH_WRITE] = AT(one[4]), [DS_DEPTH_OP] = AT(one[5]),
    [DS_BOUNDS_TEST] = AT(one[6]), [DS_STENCIL_TEST] = AT(one[7]), [DS_DISCARD] = AT(one[8]), [DS_BIAS_ON] = AT(one[9]),
    [DS_RESTART] = AT(one[10]), [DS_STENCIL_OP] = AT(stencil_op[0]), [DS_STENCIL_OP + 1] = AT(stencil_op[1]),
    [DS_STENCIL_REF] = AT(stencil[0][0]), [DS_STENCIL_REF + 1] = AT(stencil[0][1]),
    [DS_STENCIL_WRITE] = AT(stencil[1][0]), [DS_STENCIL_WRITE + 1] = AT(stencil[1][1]),
    [DS_STENCIL_COMPARE] = AT(stencil[2][0]), [DS_STENCIL_COMPARE + 1] = AT(stencil[2][1]), [DS_BOUNDS] = AT(bounds),
    [DS_BIAS] = AT(bias), [DS_BLEND] = AT(blend), [DS_LINE_WIDTH] = AT(line_width), [DS_PIPE] = AT(pipe)};
#undef AT

// 1 when h does not hold w's value of call b.
static int differs(const VkCbState *h, const VkCbState *w, int b) {
    if (!(h->set >> b & 1)) return 1;
    size_t n = b == DS_VP   ? sizeof w->vp.n + w->vp.n * sizeof *w->vp.v
               : b == DS_SC ? sizeof w->sc.n + w->sc.n * sizeof *w->sc.r
                            : FIELD[b].size;
    return memcmp((const char *)h + FIELD[b].off, (const char *)w + FIELD[b].off, n) != 0;
}

static int vb_differs(const VkCbState *h, const VkCbState *w, uint32_t i) {
    return !(h->vb_set >> i & 1) || h->vb[i] != w->vb[i] || h->voff[i] != w->voff[i] || h->vsize[i] != w->vsize[i] ||
           h->vstride[i] != w->vstride[i];
}

// Call b with w's value.
static void c_call(const Sink *s, int b, const VkCbState *w) {
    if (b >= DS_CULL && b <= DS_RESTART) {
        c_one(s, b, w->one[b - DS_CULL]);
    } else if (b == DS_STENCIL_OP || b == DS_STENCIL_OP + 1) {
        const uint32_t *o = w->stencil_op[b - DS_STENCIL_OP];
        c_stencil_op(s, b - DS_STENCIL_OP, (VkStencilOp)o[0], (VkStencilOp)o[1], (VkStencilOp)o[2], (VkCompareOp)o[3]);
    } else if (b >= DS_STENCIL_REF && b <= DS_STENCIL_COMPARE + 1) {
        int k = (b - DS_STENCIL_REF) / 2, f = (b - DS_STENCIL_REF) % 2;
        c_stencil(s, DS_STENCIL_REF + 2 * k, f, w->stencil[k][f]);
    } else {
        switch (b) {
        case DS_VP: c_viewports(s, w->vp.n, w->vp.v); break;
        case DS_SC: c_scissors(s, w->sc.n, w->sc.r); break;
        case DS_BOUNDS: c_bounds(s, w->bounds[0], w->bounds[1]); break;
        case DS_BIAS: c_bias(s, w->bias[0], w->bias[1], w->bias[2]); break;
        case DS_BLEND: c_blend(s, w->blend); break;
        case DS_LINE_WIDTH: c_line_width(s, w->line_width); break;
        default: c_pipeline(s, w->pipe); break;
        }
    }
}

// --vk-dyn-diff 2: what part of the draw's state w the record h of the command buffer does not hold (-1: none), field by
// field, apart from FIELD and differs (which it checks): a call's number, DS_COUNT + a vertex binding.
static int held_wrong(const VkCbState *h, const VkCbState *w) {
    if ((h->set & w->set) != w->set) return DS_COUNT + 17;
    if (h->vp.n != w->vp.n || memcmp(h->vp.v, w->vp.v, w->vp.n * sizeof *w->vp.v)) return DS_VP;
    if (h->sc.n != w->sc.n || memcmp(h->sc.r, w->sc.r, w->sc.n * sizeof *w->sc.r)) return DS_SC;
    for (int i = 0; i <= DS_RESTART - DS_CULL; i++)
        if (h->one[i] != w->one[i]) return DS_CULL + i;
    if (memcmp(h->stencil_op, w->stencil_op, sizeof w->stencil_op)) return DS_STENCIL_OP;
    if (memcmp(h->stencil, w->stencil, sizeof w->stencil)) return DS_STENCIL_REF;
    if (memcmp(h->bounds, w->bounds, sizeof w->bounds)) return DS_BOUNDS;
    if (memcmp(h->bias, w->bias, sizeof w->bias)) return DS_BIAS;
    if (memcmp(h->blend, w->blend, sizeof w->blend)) return DS_BLEND;
    if (memcmp(&h->line_width, &w->line_width, sizeof w->line_width)) return DS_LINE_WIDTH;
    if (h->pipe != w->pipe) return DS_PIPE;
    for (uint32_t i = 0; i < 17; i++)
        if (w->vb_set >> i & 1 && (!(h->vb_set >> i & 1) || h->vb[i] != w->vb[i] || h->voff[i] != w->voff[i] ||
                                   h->vsize[i] != w->vsize[i] || h->vstride[i] != w->vstride[i]))
            return DS_COUNT + (int)i;
    return -1;
}

// --vk-dyn-diff 1 and 2: the draw's state w (every call the full path made, recorded) sent where the command buffer does
// not hold it; 2 makes no call and checks that r->held then holds w.
static void send_changed(VkRec *r, const VkCbState *w) {
    Sink s = {g_diff == 1 ? r->cb : VK_NULL_HANDLE, &r->held};
    for (int b = 0; b < DS_COUNT; b++) {
        if (!(w->set >> b & 1)) continue;
        g_calls++;
        if (differs(&r->held, w, b)) c_call(&s, b, w);
        else g_avoided++;
    }
    for (uint32_t i = 0; i < 17; i++) {
        if (!(w->vb_set >> i & 1)) continue;
        g_calls++;
        if (vb_differs(&r->held, w, i)) c_vb(&s, i, w->vb[i], w->voff[i], w->vsize[i], w->vstride[i]);
        else g_avoided++;
    }
    int bad = g_diff == 2 ? held_wrong(&r->held, w) : -1;
    if (bad < 0) return;
    g_mismatch++;
    vk_exec_once("dyn diff", "vk exec: --vk-dyn-diff 2: draw %llu: the command buffer would not hold the draw's %s %d "
                 "with 1 (a wrong picture: report it)", (unsigned long long)g_draws, bad < DS_COUNT ? "call" : "vertex "
                 "binding", bad < DS_COUNT ? bad : bad - DS_COUNT);
}

static int indices(VkRec *r, Draw *d, VkPrimitiveTopology *topo) {
    int quads = d->mode == NVN_DRAW_PRIMITIVE_QUADS;
    if (quads) *topo = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    if (!d->indexed && !quads) return 1;
    static const uint32_t SIZE[3] = {1, 2, 4};
    uint32_t isz = d->indexed ? SIZE[d->type < 3 && d->type >= 0 ? d->type : 2] : 4;
    VkSpan sp = {0};
    if (d->indexed && !vk_pool_read(d->index_addr, (uint64_t)d->count * isz, &sp)) {
        vk_exec_once("index buffer", "vk exec: an index buffer at %#llx is in no memory pool: draw skipped",
                     (unsigned long long)d->index_addr);
        return 0;
    }
    if (!quads && (isz != 1 || g_vk.caps.index_u8)) {
        if (sp.off % isz) return vk_exec_once("index align", "vk exec: an index buffer is not aligned to its index size: skipped"), 0;
        vkCmdBindIndexBuffer(r->cb, sp.buf, sp.off, isz == 1 ? VK_INDEX_TYPE_UINT8_EXT : isz == 2 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32);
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
    vkCmdBindIndexBuffer(r->cb, buf, off, VK_INDEX_TYPE_UINT32);
    d->count = n, d->first = 0, d->indexed = 1;
    return 1;
}

static void trace_draw(const VkRec *r, const Draw *d, const VkPipe *p, VkPrimitiveTopology topo) {
    const VkViewport *v = &g_st.vp[0];
    char extra[64] = "";   // the geometry and tessellation stages, when the program has them
    for (int i = 2, n = 0; i < 5; i++)
        if (p->stage[i]) n += snprintf(extra + n, sizeof extra - (size_t)n, " %s %.12s", i == 2 ? "gs" : i == 3 ? "tcs" : "tes",
                                       p->stage[i]->key);
    vk_trace_log("draw %u: mode %d topology %d, %u vertices x %u, first %u, base vertex %d; program %#llx vs %.12s fs %.12s%s; "
                 "targets %u %u %u %u depth %u (%ux%u); viewport %g,%g %gx%g depth %g..%g; blend %#x mask %#x; "
                 "a2c %u, depth test %u write %u func %u, stencil %u, cull %u",
                 (unsigned)g_draws, d->mode, (int)topo, d->count, d->instances, d->first, d->base_vertex,
                 (unsigned long long)g_st.program, p->stage[0] ? p->stage[0]->key : "-", p->stage[1] ? p->stage[1]->key : "-",
                 extra,
                 g_st.nrt > 0 ? g_st.rt[0] : 0, g_st.nrt > 1 ? g_st.rt[1] : 0, g_st.nrt > 2 ? g_st.rt[2] : 0,
                 g_st.nrt > 3 ? g_st.rt[3] : 0, g_st.zt, r->width, r->height, v->x, v->y, v->width, v->height,
                 g_st.depth[0][0], g_st.depth[0][1], vk_state_field(VKS_COLOR_BLEND_MASK, (const uint8_t *)&g_st.color),
                 g_st.channel_mask, vk_state_field(VKS_MS_A2C, g_st.ms), vk_state_field(VKS_DS_DEPTH_TEST, g_st.ds),
                 vk_state_field(VKS_DS_DEPTH_WRITE, g_st.ds), vk_state_field(VKS_DS_DEPTH_FUNC, g_st.ds),
                 vk_state_field(VKS_DS_STENCIL_TEST, g_st.ds), vk_state_field(VKS_POLY_CULL, (const uint8_t *)&g_st.poly));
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

// One draw in the order Vulkan needs it: targets, key and pipeline, viewports, bindings, state, the call. Over 80
// lines: each step that can fail skips the draw with its own reason and count, and the steps share the key and topology.
static void draw(VkRec *r, Draw *d) {
    if (d->mode == NVN_DRAW_PRIMITIVE_PATCHES) g_patch_draws++;
    if (!g_st.render_enable) {
        vk_trace_log("draw: rendering disabled (SetRenderEnable): not drawn");
        g_disabled++;
        return;
    }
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
    VkPipe *p = make_key(&k, r, topo, &vs) ? vk_pipe_graphics(&k) : NULL;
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
    viewports(r, has_viewport_fix(p->stage[2]), p->stage[0] ? p->stage[0]->key : "-",
              p->stage[2] ? p->stage[2]->key : "-");   // before binding: the fan-out program reads r->vp_k
    if (!vk_exec_bind(r, p, VK_PIPELINE_BIND_POINT_GRAPHICS, NULL, d->base_instance)) {
        vk_trace_log("draw of program %#llx: binding failed: skipped", (unsigned long long)g_st.program);
        g_skipped++;
        return;
    }
    if (!vk_exec_begin_pass(r)) {   // binding may have closed it to fill a texture
        vk_trace_log("draw: no render target after binding: skipped");
        g_skipped++;
        return;
    }
    VkCbState want;   // the draw's state, recorded for --vk-dyn-diff 1 and 2
    want.set = want.vb_set = 0;
    Sink full = {g_diff == 1 ? VK_NULL_HANDLE : r->cb, g_diff ? &want : NULL};
    c_pipeline(&full, p->pipe);
    if (!d->ind && !indices(r, d, &topo)) {   // an indirect draw binds its indices as it records
        vk_trace_log("draw of program %#llx: indices unusable: skipped", (unsigned long long)g_st.program);
        g_skipped++;
        return;
    }
    dynamic_state(r, topo, &full);
    bind_vertex_buffers(&k, &full);
    if (g_diff) send_changed(r, &want);
    uint32_t inst = d->instances ? d->instances : 1;
    if (vk_trace_active()) {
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
        vkCmdDrawIndexed(r->cb, d->count, inst, d->first, d->base_vertex, d->base_instance);
    } else {
        vkCmdDraw(r->cb, d->count, inst, d->first, d->base_instance);
    }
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
    uint32_t mask, g[3] = {(uint32_t)w[0], (uint32_t)w[1], (uint32_t)w[2]};
    uint64_t sh[8];
    if (!g[0] || !g[1] || !g[2] || !vk_program_get(g_st.program, &mask, sh) || !(mask & NVN_SHADER_STAGE_COMPUTE_BIT)) {
        if (g[0] && g[1] && g[2]) vk_exec_once("dispatch", "vk exec: a dispatch with no compute program bound: skipped");
        return;
    }
    VkShader *cs = vk_shader_get(sh[5]);
    VkPipe *p = cs && cs->module ? vk_pipe_compute(cs) : NULL;
    if (!p || !p->pipe) {
        g_skipped++;
        return;
    }
    vk_exec_end_pass(r);
    if (!vk_exec_bind(r, p, VK_PIPELINE_BIND_POINT_COMPUTE, g, 0)) {
        g_skipped++;
        return;
    }
    vkCmdBindPipeline(r->cb, VK_PIPELINE_BIND_POINT_COMPUTE, p->pipe);
    if (vk_trace_active()) {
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
    g_diff = (int)cfg_int("vk-dyn-diff");
    g_calls = g_avoided = g_mismatch = 0;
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
    r.targets_dirty = 1;
    g_nrecent = 0;
    vk_tex_frame(job->seq);
    vk_pool_sync(cb, job->arena);
    for (const uint8_t *p = job->ops, *end = job->ops + job->bytes; p < end;) {
        const NvnOp *op = (const NvnOp *)p;
        if (!op->words) break;
        Handler h = op->proc < NVN_ID_COUNT ? g_handlers[op->proc] : NULL;
        if (h) h(&r, op, NVN_OP_WORDS(op));
        else if (op->proc < NVN_ID_COUNT && !g_unimpl[op->proc]++)
            rt_log("vk exec: %s is not implemented in the Vulkan back end: it has no effect", nvn_cmd_name(op->proc));
        p += op->words * 8u;
    }
    vk_exec_end_pass(&r);
    // doc: docs/dev/reference/vk-backend.md#transfers-reports-and-events
    // The GPU's writes to the game's memory made visible to the CPU before the job's completion is signalled (the
    // guest reads them after its fence; Vulkan's host access rule).
    VkMemoryBarrier2 mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, NULL, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                           VK_ACCESS_2_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT};
    VkDependencyInfo di = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO, NULL, 0, 1, &mb};
    vkCmdPipelineBarrier2(cb, &di);
}

void vk_exec_diff_counts(uint64_t *calls, uint64_t *avoided, uint64_t *mismatch) {
    *calls = g_calls, *avoided = g_avoided, *mismatch = g_mismatch;
}

void vk_exec_stats_log(void) {
    rt_log("vk exec: %llu draws (%llu with tessellation stages), %llu dispatches, %llu skipped (logged above by "
           "reason), %llu render passes", (unsigned long long)g_draws, (unsigned long long)g_tess_draws,
           (unsigned long long)g_dispatches, (unsigned long long)g_skipped, (unsigned long long)g_passes);
    rt_log("vk exec: %llu draws under SetRenderEnable(false) (not drawn), %llu PATCHES draws, %llu binds of programs "
           "with tessellation stages", (unsigned long long)g_disabled, (unsigned long long)g_patch_draws,
           (unsigned long long)g_tess_binds);
    vk_indirect_stats_log();
    if (g_diff)
        rt_log("vk exec: --vk-dyn-diff %d: %llu state calls at draws, %llu of them not made (%.1f %%: the command "
               "buffer held their values)%s", g_diff, (unsigned long long)g_calls, (unsigned long long)g_avoided,
               g_calls ? 100.0 * (double)g_avoided / (double)g_calls : 0.0, g_diff == 2 ? (g_mismatch ? "; the "
               "check found draws whose state 1 would not have sent (logged above)" : "; the check found none "
               "that 1 would not have sent") : "");
    static const char *const VP_WHAT[2] = {"kept inside them (their projection changes)",
                                           "corrected in the program that fans out by its viewport mask"};
    for (int k = 0; k < 2; k++) {
        const VpCount *c = k ? &g_vp_fixed : &g_vp_kept;
        if (c->draws)
            rt_log("vk exec: %llu draws in %llu frames (frames %llu to %llu) had a viewport past the device's limits, "
                   "%s (vk-caps.md#viewport-limits)", (unsigned long long)c->draws, (unsigned long long)c->frames,
                   (unsigned long long)c->first, (unsigned long long)c->last, VP_WHAT[k]);
    }
    for (int i = 0; i < NVN_ID_COUNT; i++)
        if (g_unimpl[i]) rt_log("vk exec: not implemented: %s (%u times)", nvn_cmd_name(i), g_unimpl[i]);
}

void vk_exec_destroy(void) { vk_buf_free(&g_default_attr), g_ready = 0; }
