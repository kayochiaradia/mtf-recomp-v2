// The replay thread records a submission's NVN commands in stream order, in one part or several.
// doc: docs/dev/reference/vk-backend.md#replay
//
// One handler per command (a table by procedure id); a command with no handler is logged once by name and has no
// effect. State commands write g_st (it persists across submissions, as the console's GPU state); a draw
// (vk_exec_draw.c) turns the state into a pipeline key, a descriptor set and dynamic state, opening a render pass on
// the current render targets when none is open. A pass closes when the render targets change, at a barrier, before a
// copy or clear outside it, and at the end of the submission, each time with a full memory barrier: coarse ordering
// that is always correct. Here: the stream, the state commands, render passes, dispatches and the end's counts.
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "base/cfg.h"
#include "nvn/nvn.h"
#include "nvn/nvn_ids.h"
#include "vk_exec.h"
#include "vk_hold.h"
#include "vk_light.h"
#include "vk_pass_stats.h"
#include "vk_scene.h"
#include "vk_scale.h"
#include "vk_objects.h"
#include "vk_view_pass.h"
#include "vk_tex_prefetch.h"

VkNvnState g_st;
VkChanges g_changes;
int g_depth_minus_one = 0, g_lower_left = 0;
static int g_ready;               // init() ran for this back end (vk_exec_destroy: the next one runs it again)
static uint64_t g_compute_skipped, g_compute_shader_skipped;
static uint64_t g_dispatches, g_passes;
static uint64_t g_graphics_writes, g_saved_writes, g_reused_sets;
static uint64_t g_vertex_requests, g_vertex_calls, g_bank_requests, g_bank_hits, g_bank_bytes_saved;
static uint64_t g_index_requests, g_index_repeated;
static uint64_t g_tess_binds;     // binds of programs with tessellation stages
static uint32_t g_unimpl[NVN_ID_COUNT];   // uses of each procedure this back end does not implement (logged at the first)

static VkExecHandler g_handlers[NVN_ID_COUNT];
static uint8_t g_order[NVN_ID_COUNT];     // VkOpOrder

// --vk-barrier-skip. doc: docs/dev/reference/vk-backend.md#barriers
static int g_skip;
static VkBarrierCounts g_barriers;
static VkCommandBuffer g_barrier_cb;      // where the last vk_exec_barrier outside vk_exec_end_pass went

// doc: docs/dev/reference/vk-backend.md#kept-between-draws
VkKeep g_keep[KEEP_N];
static uint64_t g_recordings;

void vk_exec_keep_wrong(int what) {
    static const char *const WHAT[KEEP_N] = {"pipeline", "viewports", "depth or raster state", "texture view"};
    if (!g_keep[what].wrong++) rt_log("vk exec: the %s kept for a draw is not what the draw needs (first of these)", WHAT[what]);
}

uint64_t vk_exec_passes(void) { return g_passes; }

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
    __atomic_fetch_add(&g_barriers.written, 1, __ATOMIC_RELAXED);
    __atomic_store_n(&g_barrier_cb, cb, __ATOMIC_RELAXED);
}

static void order(VkRec *r) {
    vk_exec_barrier(r->cb);
    r->ordered = 1;
}

// The object draws flushed here end with a full barrier too. Without draws the flush records at most the first layout
// change of its own target, which orders itself: what follows is ordered either way.
void vk_exec_end_pass(VkRec *r) {
    if (!r->rendering) return;
    r->court_next = 0;
    vkCmdEndRendering(r->cb);
    order(r);
    r->rendering = 0;
    if (vk_scene_on) vk_objects_flush(r);
    if (vk_pass_stats_on) vk_pass_close(r);
    __atomic_store_n(&g_barrier_cb, VK_NULL_HANDLE, __ATOMIC_RELAXED);
}

void vk_exec_barrier_counts(VkBarrierCounts *out) {
    out->written = __atomic_load_n(&g_barriers.written, __ATOMIC_RELAXED);
    out->repeated = __atomic_load_n(&g_barriers.repeated, __ATOMIC_RELAXED);
}

// ---- render passes
static const VkTexView *target(uint32_t id, const char *what) { return id ? vk_tex_view(id, "target", what) : NULL; }

int vk_exec_open_pass(VkRec *r) {
    vk_exec_end_pass(r);
    r->ordered = 0;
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
    if (vk_pass_stats_on) vk_pass_open(r, w, h, layers ? layers : 1);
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

// n bytes of g_st set, counted when they change something
static inline void put(void *to, const void *from, size_t n, uint64_t *changes) {
    if (!memcmp(to, from, n)) return;
    memcpy(to, from, n);
    ++*changes;
}
#define PUT(field, value, what)                                                                                        \
    do {                                                                                                               \
        typeof(field) new_ = (value);                                                                                  \
        put(&(field), &new_, sizeof new_, &g_changes.what);                                                            \
    } while (0)

H(h_bind_program) {
    UNUSED;
    PUT(g_st.program, w[0], key);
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
    uint32_t v[16] = {0};
    for (int i = 0; i < n && i < 16; i++) memcpy(&v[i], a + 4 * i, 4);
    put(g_st.vattr, v, sizeof v, &g_changes.key);
}
H(h_vstream) {
    UNUSED;
    int n = (int32_t)w[0];
    uint64_t v[16] = {0};
    for (int i = 0; i < n && i < 16; i++) v[i] = w[1 + i];
    put(g_st.vstream, v, sizeof v, &g_changes.key);
}
H(h_blend) {
    UNUSED;
    uint32_t t = vk_state_field(VKS_BLEND_TARGET, (const uint8_t *)w);
    put(g_st.blend[t & 7], w, 8, &g_changes.key);
}
H(h_color) { UNUSED; put(&g_st.color, w, 4, &g_changes.key); }
H(h_channel) { UNUSED; put(&g_st.channel_mask, w, 4, &g_changes.key); }
H(h_ds) { UNUSED; put(g_st.ds, w, 8, &g_changes.raster); }
H(h_ms) { UNUSED; put(g_st.ms, w, 24, &g_changes.key); }
H(h_poly) {
    UNUSED;
    uint64_t before = g_changes.key;
    put(&g_st.poly, w, 4, &g_changes.key);
    g_changes.raster += g_changes.key != before;
}
H(h_targets) {
    UNUSED;
    int n = (int32_t)w[0];
    g_st.nrt = n < 0 ? 0 : n > 8 ? 8 : n;
    for (int i = 0; i < 8; i++) g_st.rt[i] = i < g_st.nrt ? (uint32_t)w[1 + i] : 0;
    g_st.zt = n >= 0 && n <= 8 ? (uint32_t)w[1 + n] : 0;
    r->targets_dirty = 1;
    r->settled++;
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
        if (first + i >= 0 && first + i < 16)
            PUT(g_st.vp[first + i], ((VkViewport){f[4 * i], f[4 * i + 1], f[4 * i + 2], f[4 * i + 3], 0, 1}), view);
    if (first + n > g_st.nvp) PUT(g_st.nvp, first + n > 16 ? 16 : first + n, view);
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
    PUT(g_st.vp[0], ((VkViewport){(float)(int32_t)w[0], (float)(int32_t)w[1], (float)(int32_t)w[2], (float)(int32_t)w[3],
                                  0, 1}), view);
    if (!g_st.nvp) PUT(g_st.nvp, 1, view);
}
H(h_scissors) {
    UNUSED;
    int first = (int32_t)w[0], n = (int32_t)w[1];
    const int32_t *s = (const int32_t *)(w + 2);
    for (int i = 0; i < n; i++)
        if (first + i >= 0 && first + i < 16)
            g_st.sc[first + i] = (VkRect2D){{s[4 * i], s[4 * i + 1]}, {(uint32_t)s[4 * i + 2], (uint32_t)s[4 * i + 3]}};
    if (first + n > g_st.nsc) PUT(g_st.nsc, first + n > 16 ? 16 : first + n, view);   // a draw has at least as many viewports
}
H(h_scissor) {
    UNUSED;
    g_st.sc[0] = (VkRect2D){{(int32_t)w[0], (int32_t)w[1]}, {(uint32_t)w[2], (uint32_t)w[3]}};
    if (!g_st.nsc) PUT(g_st.nsc, 1, view);
}
H(h_depth_range) {
    UNUSED;
    float d[16][2];
    for (int i = 0; i < 16; i++) d[i][0] = f32w(w[0]), d[i][1] = f32w(w[1]);
    put(g_st.depth, d, sizeof d, &g_changes.view);
}
H(h_depth_ranges) {   // first, count, then (near, far) pairs
    UNUSED;
    int first = (int32_t)w[0], n = (int32_t)w[1];
    const float *f = (const float *)(w + 2);
    for (int i = 0; i < n; i++)
        if (first + i >= 0 && first + i < 16) put(g_st.depth[first + i], f + 2 * i, 8, &g_changes.view);
}
H(h_blend_color) { UNUSED; put(g_st.blend_color, w, 16, &g_changes.raster); }
static void per_face(uint32_t *v, uint64_t face, uint64_t value) {
    if (face & NVN_FACE_FRONT) PUT(v[0], (uint32_t)value, raster);
    if (face & NVN_FACE_BACK) PUT(v[1], (uint32_t)value, raster);
}
H(h_stencil_ref) { UNUSED; per_face(g_st.stencil_ref, w[0], w[1]); }
H(h_stencil_mask) { UNUSED; per_face(g_st.stencil_mask, w[0], w[1]); }
H(h_stencil_vmask) { UNUSED; per_face(g_st.stencil_vmask, w[0], w[1]); }
H(h_depth_bounds) {
    UNUSED;
    float v[2] = {f32w(w[1]), f32w(w[2])};
    PUT(g_st.depth_bounds, (int)(w[0] & 1), raster);
    put(g_st.bounds, v, sizeof v, &g_changes.raster);
}
H(h_poly_offset) {
    UNUSED;
    float v[3] = {f32w(w[0]), f32w(w[1]), f32w(w[2])};
    put(g_st.bias, v, sizeof v, &g_changes.raster);
}
H(h_depth_clamp) { UNUSED; PUT(g_st.depth_clamp, (int)(w[0] & 1), key); }
H(h_discard) { UNUSED; PUT(g_st.discard, (int)(w[0] & 1), raster); }
H(h_sample_mask) { UNUSED; PUT(g_st.sample_mask, (uint32_t)w[0], key); }
H(h_point_size) { UNUSED; PUT(g_st.point_size, f32w(w[0]), key); }
H(h_line_width) { UNUSED; PUT(g_st.line_width, f32w(w[0]), raster); }
H(h_alpha_ref) { UNUSED; g_st.alpha_ref = f32w(w[0]); }
H(h_restart) { UNUSED; PUT(g_st.restart, (int)(w[0] & 1), raster); g_st.restart_index = (uint32_t)w[1]; }
H(h_patch) { UNUSED; PUT(g_st.patch_size, (int32_t)w[0], key); }
H(h_render_enable) { UNUSED; g_st.render_enable = (int)(w[0] & 1); }
H(h_tex_pool) { UNUSED; g_st.tex_pool = w[0], g_st.tex_count = w[1]; }
H(h_smp_pool) { UNUSED; g_st.smp_pool = w[0], g_st.smp_count = w[1]; }
H(h_copy_row) { UNUSED; g_st.copy_row = w[0]; }
H(h_copy_img) { UNUSED; g_st.copy_img = w[0]; }
// The game's own barrier, whatever its bits: a full one. Closing a pass wrote the same one already.
// doc: docs/dev/reference/vk-backend.md#barriers
H(h_barrier) {
    (void)op, (void)w;
    vk_trace_log("Barrier %#llx", (unsigned long long)w[0]);
    r->settled++;
    vk_exec_end_pass(r);
    if (r->skip && r->ordered) __atomic_fetch_add(&g_barriers.repeated, 1, __ATOMIC_RELAXED);
    else order(r);
}
H(h_nothing) { UNUSED; }   // debug markers, syncs (one queue, in order), tiled-cache hints, scratch memory
H(h_conservative) {
    UNUSED;
    if (w[0] & 1) vk_exec_once("conservative", "vk exec: conservative rasterization asked for: drawn without it");
}
H(h_xfer) { r->settled++, vk_exec_xfer(r, op); (void)w; }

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
    r->ordered = 0;   // the bind can fill a texture, and the scene's view can end here
    r->light_stale = 0, r->light_nout = 0, r->light_why = NULL;   // vk_light_bound fills them during the bind
    if (!vk_exec_bind(r, p, VK_PIPELINE_BIND_POINT_COMPUTE, g, 0)) {
        g_compute_skipped++;
        return;
    }
    if (vk_light_dispatch(r)) return;   // a step without a picture, a binding stale (frame-pipeline.md#light-replay)
    int scene_end = vk_scene_on ? vk_scene_dispatch(r) : 0;
    if (scene_end) {   // the view ends before this dispatch (> 0), or one ended earlier was restored (< 0)
        if (scene_end > 0) vk_scene_evaluate(r);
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
    order(r);
    g_dispatches++;
    vk_exec_note_recent(0, cs->key, NULL, NULL);
    vk_trace_log("dispatch %ux%ux%u: cs %.12s", g[0], g[1], g[2], cs->key);
}

// ---- the table
static void table(void) {
    static const struct { int id; VkExecHandler h; } T[] = {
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
        E(DiscardColor, h_nothing), E(DiscardDepthStencil, h_nothing), E(DispatchCompute, h_dispatch), E(ClearBuffer, h_xfer), E(ClearTexture, h_xfer), E(ClearTexturei, h_xfer),
        E(ClearTextureui, h_xfer), E(ClearDepthStencil, h_xfer), E(ClearColor, h_xfer), E(ClearColori, h_xfer),
        E(ClearColorui, h_xfer), E(CopyBufferToBuffer, h_xfer), E(CopyBufferToTexture, h_xfer),
        E(CopyTextureToBuffer, h_xfer), E(CopyTextureToTexture, h_xfer), E(UpdateUniformBuffer, h_xfer),
        E(ReportCounter, h_xfer), E(ReportValue, h_xfer), E(SignalEvent, h_xfer), E(WaitEvent, h_xfer),
#undef E
    };
    for (size_t i = 0; i < sizeof T / sizeof *T; i++) {
        VkExecHandler h = T[i].h;
        g_handlers[T[i].id] = h;
        g_order[T[i].id] = h == h_barrier || h == h_dispatch ? OP_ORDERS : h == h_xfer ? OP_TRANSFER : OP_STATE;
    }
    vk_exec_draw_handlers(g_handlers);   // their order stays OP_OTHER
}

VkOpOrder vk_exec_op_order(uint32_t proc) {
    if (!g_handlers[NVN_ID_nvnCommandBufferBarrier]) table();
    return proc < NVN_ID_COUNT ? (VkOpOrder)g_order[proc] : OP_OTHER;
}

static void init(void) {
    table();
    g_skip = cfg_bool("vk-barrier-skip");
    memset(&g_barriers, 0, sizeof g_barriers);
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
    static const char *const KEEP[KEEP_N] = {"vk-keep-pipeline", "vk-keep-state", "vk-keep-state", "vk-keep-textures"};
    for (int i = 0; i < KEEP_N; i++) g_keep[i] = (VkKeep){.mode = (int)cfg_int(KEEP[i])};
    // Nothing kept holds past this: g_st was written without its counts, and the last start's pipelines are gone.
    g_changes.key++, g_changes.view++, g_changes.raster++;
    vk_exec_state_init();
}

static uint64_t draws_skipped(void) {
    VkExecDrawCounts c;
    vk_exec_draw_counts(&c);
    return c.skipped;
}

void vk_exec_record(VkJob *job, VkCommandBuffer cb) {
    if (!g_ready) init(), g_ready = 1;
    VkRec r = {.job = job, .cb = cb, .serial = ++g_recordings};
    vk_light_job(&r);
    r.skip = g_skip && !vk_trace_active();
    uint32_t every = g_vkcfg.submit_draws, sent = 0;   // draws of the parts already submitted
    if (vk_pass_stats_on) vk_pass_job(plat_now_ns());
    r.targets_dirty = 1;
    r.observe_views = vk_view_observing();
    r.scene_effects = vk_quality_effects();
    uint64_t skipped_before = draws_skipped();
    vk_exec_recent_reset();
    vk_tex_frame(job->seq);
    vk_pool_sync(cb, job->arena);
    vk_tex_prefetch_job(cb, job->arena, job->seq);   // images of textures prepared ahead, within the present's budget
    for (const uint8_t *p = job->ops, *end = job->ops + job->bytes; p < end;) {
        const NvnOp *op = (const NvnOp *)p;
        if (!op->words) {
            if (r.observe_views) vk_view_refuse(VIEW_SEQUENCE);
            break;
        }
        VkExecHandler h = op->proc < NVN_ID_COUNT ? g_handlers[op->proc] : NULL;
        if (!h && r.observe_views) vk_view_refuse(VIEW_SEQUENCE);
        if (vk_light_census) vk_light_op(&r, op, NVN_OP_WORDS(op));
        VkOpOrder kind = op->proc < NVN_ID_COUNT ? (VkOpOrder)g_order[op->proc] : OP_OTHER;
        if (kind == OP_TRANSFER) __atomic_store_n(&g_barrier_cb, VK_NULL_HANDLE, __ATOMIC_RELAXED);
        g_hold_cmd = op->proc;
        if (h) h(&r, op, NVN_OP_WORDS(op));
        else if (op->proc < NVN_ID_COUNT && !g_unimpl[op->proc]++)
            rt_log("vk exec: %s is not implemented in the Vulkan back end: it has no effect", nvn_cmd_name(op->proc));
        // a transfer's own barrier is the last thing it records
        if (kind == OP_TRANSFER)
            r.ordered = !r.rendering && __atomic_load_n(&g_barrier_cb, __ATOMIC_RELAXED) == r.cb;
        else if (kind == OP_OTHER) r.ordered = 0;
        p += op->words * 8u;
        // Only between guest operations, after a closed pass and all of its motion draws.
        // doc: docs/dev/reference/vk-backend.md#early-submission
        if (every && r.draws - sent >= every && !r.rendering && p < end) {
            sent = r.draws;
            VkCommandBuffer next = vk_sync_submit_prefix(job);
            if (next) {
                cb = r.cb = next;
                r.ordered = 0;
                vk_exec_invalidate_graphics(&r);
                r.index_buffer = VK_NULL_HANDLE;
            }
        }
    }
    if (r.observe_views && draws_skipped() != skipped_before) vk_view_refuse(VIEW_SEQUENCE);
    vk_exec_end_pass(&r);
    if (vk_pass_stats_on) vk_pass_job(0);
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
    VkExecDrawCounts c;
    vk_exec_draw_counts(&c);
    *draws = c.draws, *dispatches = __atomic_load_n(&g_dispatches, __ATOMIC_RELAXED);
    *compute_skipped = __atomic_load_n(&g_compute_skipped, __ATOMIC_RELAXED);
    *passes = __atomic_load_n(&g_passes, __ATOMIC_RELAXED), *skipped = c.skipped;
}

void vk_exec_stats_log(void) {
    VkExecDrawCounts c;
    vk_exec_draw_counts(&c);
    rt_log("vk exec: %llu draws (%llu with tessellation stages), %llu dispatches, %llu skipped (logged above by "
           "reason), %llu render passes", (unsigned long long)c.draws, (unsigned long long)c.tess_draws,
           (unsigned long long)g_dispatches, (unsigned long long)(c.skipped + g_compute_skipped), (unsigned long long)g_passes);
    rt_log("vk exec: skipped %llu graphics draws and %llu compute dispatches (%llu without a usable compute shader)",
           (unsigned long long)c.skipped, (unsigned long long)g_compute_skipped, (unsigned long long)g_compute_shader_skipped);
    rt_log("vk exec: %llu draws under SetRenderEnable(false) (not drawn), %llu PATCHES draws, %llu binds of programs "
           "with tessellation stages", (unsigned long long)c.disabled, (unsigned long long)c.patch_draws,
           (unsigned long long)g_tess_binds);
    vk_indirect_stats_log();
    VkBarrierCounts b;
    vk_exec_barrier_counts(&b);
    rt_log("vk exec: full barriers: %llu written, %llu left out as repeats (vk-barrier-skip %d)",
           (unsigned long long)b.written, (unsigned long long)b.repeated, g_skip);
    static const char *const KEEP[KEEP_N] = {"pipelines (vk-keep-pipeline", "viewports (vk-keep-state",
                                             "depth and raster states (vk-keep-state", "texture views (vk-keep-textures"};
    for (int i = 0; i < KEEP_N; i++)
        if (g_keep[i].asked)
            rt_log("vk exec: kept between draws: %s %d): %llu of %llu%s", KEEP[i], g_keep[i].mode,
                   (unsigned long long)g_keep[i].kept, (unsigned long long)g_keep[i].asked,
                   g_keep[i].mode != KEEP_CHECK ? "" : g_keep[i].wrong ? ", SOME WRONG (first logged above)" : ", none wrong");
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
    vk_exec_viewport_log();
    for (int i = 0; i < NVN_ID_COUNT; i++)
        if (g_unimpl[i]) rt_log("vk exec: not implemented: %s (%u times)", nvn_cmd_name(i), g_unimpl[i]);
    vk_light_finish();
}

void vk_exec_destroy(void) {
    vk_blit_destroy();
    vk_stencil_clear_destroy();
    vk_feedback_destroy();
    vk_exec_state_destroy();
    g_ready = 0;
}
