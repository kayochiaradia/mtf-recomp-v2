// A draw of the replay: the state turned into a pipeline key, the device's viewports (with the correction of one past
// its limits), indices in a form the device takes, the draw command, and what observes it (the scene producer, motion,
// temporal facts, the view observer, the quality passes). Replay thread only. doc: docs/dev/reference/vk-backend.md#replay
#include <stdio.h>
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

static uint64_t g_draws, g_skipped, g_tess_draws;
static uint64_t g_disabled, g_patch_draws;   // draws under SetRenderEnable(false); PATCHES draws

void vk_exec_draw_counts(VkExecDrawCounts *out) {
    *out = (VkExecDrawCounts){__atomic_load_n(&g_draws, __ATOMIC_RELAXED), __atomic_load_n(&g_skipped, __ATOMIC_RELAXED),
                              __atomic_load_n(&g_disabled, __ATOMIC_RELAXED),
                              __atomic_load_n(&g_patch_draws, __ATOMIC_RELAXED),
                              __atomic_load_n(&g_tess_draws, __ATOMIC_RELAXED)};
}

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

// ---- viewports. doc: docs/dev/reference/vk-caps.md#viewport-limits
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

void vk_exec_viewport_log(void) {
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

// What viewports() worked out last and all it read. Its result in r->vp is changed by the scene's scale and jitter,
// so a draw that keeps it starts from this copy. doc: docs/dev/reference/vk-backend.md#kept-between-draws
static struct {
    uint64_t change;
    uint32_t width, height, fixn, used, nvp;
    int on, shadow_hd, lower_left, kept, fixed;
    const char *vs, *gs;           // read only where a viewport was kept inside the limits: the log line names them
    VkViewport vp[16];
    float vp_k[16][4];             // check mode only
} g_view;

static int same_view(const VkRec *r, uint32_t fixn, uint32_t used, int on, int shadow_hd, const char *vs, const char *gs) {
    return r->have_viewports && g_view.change == g_changes.view && g_view.width == r->width &&
           g_view.height == r->height && g_view.fixn == fixn && g_view.used == used && g_view.on == on &&
           g_view.shadow_hd == shadow_hd && g_view.lower_left == g_lower_left &&
           (!g_view.kept || (g_view.vs == vs && g_view.gs == gs));
}

static void note_view(int fixed, int kept, uint32_t fixn) {
    if (fixed) vp_note(fixn > 1 ? &g_vp_fanout : &g_vp_pushed);
    if (kept) vp_note(&g_vp_kept);
}

static void viewports(VkRec *r, uint32_t fixn, uint32_t used, const char *vs, const char *gs) {
    int on = vk_viewport_fix_set(-1), shadow_hd = r->depth && r->depth->shadow_hd, mode = g_keep[KEEP_VIEWPORTS].mode;
    int found = mode && same_view(r, fixn, used, on, shadow_hd, vs, gs);
    if (mode && vk_exec_keep(KEEP_VIEWPORTS, found)) {
        r->nvp = g_view.nvp;
        for (uint32_t i = 0; i < g_view.nvp; i++) r->vp[i] = g_view.vp[i];
        note_view(g_view.fixed, g_view.kept, fixn);
        return;
    }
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
        // Every draw of a shadow pass can come here: the text is made once for a pair of programs (their names live
        // as long as the shaders).
        static struct { const char *vs, *gs; int corrected; } said[64];
        unsigned slot = (unsigned)(((uintptr_t)vs >> 4) ^ ((uintptr_t)gs >> 9)) % 64;
        if (said[slot].vs == vs && said[slot].gs == gs && said[slot].corrected == corrected) continue;
        said[slot].vs = vs, said[slot].gs = gs, said[slot].corrected = corrected;
        char what[24];
        snprintf(what, sizeof what, "vp %.8s %.8s", vs, gs);
        vk_exec_once(corrected ? "viewport fix" : what, "vk exec: viewport %u (%g,%g %gx%g) past this device's limits "
                     "(%gx%g, bounds %g..%g): %s (vs %.12s gs %.12s; docs/dev/reference/vk-caps.md#viewport-limits)", i,
                     game.x, game.y, game.width, game.height, lim.max_w, lim.max_h, lim.lo, lim.hi, !corrected
                     ? "kept inside them, that pass's projection changes" : fixn > 1 ? "corrected in the program that "
                     "fans out by its viewport mask" : "corrected in the program's last stage, pushed", vs, gs);
    }
    r->nvp = nvp;
    note_view(fixed, kept, fixn);
    if (!mode) return;
    if (found && (g_view.nvp != nvp || g_view.fixed != fixed || g_view.kept != kept ||
                  memcmp(g_view.vp, r->vp, nvp * sizeof *r->vp) || memcmp(g_view.vp_k, r->vp_k, sizeof r->vp_k)))
        vk_exec_keep_wrong(KEEP_VIEWPORTS);
    g_view.change = g_changes.view, g_view.width = r->width, g_view.height = r->height;
    g_view.fixn = fixn, g_view.used = used, g_view.nvp = nvp;
    g_view.on = on, g_view.shadow_hd = shadow_hd, g_view.lower_left = g_lower_left;
    g_view.kept = kept, g_view.fixed = fixed, g_view.vs = vs, g_view.gs = gs;
    memcpy(g_view.vp, r->vp, nvp * sizeof *r->vp);
    if (mode == KEEP_CHECK) memcpy(g_view.vp_k, r->vp_k, sizeof r->vp_k);
    r->have_viewports = 1;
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

// The draw's pipeline and its key (*key, good until the next call). While no state in the key changed and the pass is
// the one the last draw was in, that draw's are used again; what is not guest state (the viewport correction, FXAA) is
// asked each time. doc: docs/dev/reference/vk-backend.md#kept-between-draws
static VkPipe *draw_pipeline(VkRec *r, VkPrimitiveTopology topo, const VkGfxKey **key) {
    static VkGfxKey k;
    static struct { VkPipe *p; uint64_t change, pass; VkPrimitiveTopology topo; int minus_one; } last;
    int mode = g_keep[KEEP_PIPELINE].mode;
    VkPipe *was = NULL;
    *key = &k;
    if (mode) {
        if (last.p && last.change == g_changes.key && last.pass == vk_exec_passes() && last.topo == topo &&
            last.minus_one == g_depth_minus_one && k.vp_fix == pushed_fix(&k, r) && k.fxaa_off == vk_fxaa_bypass(&k))
            was = last.p;
        if (vk_exec_keep(KEEP_PIPELINE, was != NULL)) return was;
    }
    VkGfxKey before;
    if (was) before = k;
    VkShader *vs = NULL;
    VkPipe *p = make_key(&k, r, topo, &vs) ? draw_pipe(&k, r) : NULL;
    if (was && (was != p || memcmp(&before, &k, sizeof k))) vk_exec_keep_wrong(KEEP_PIPELINE);
    last.p = p && p->pipe ? p : NULL;
    last.change = g_changes.key, last.pass = vk_exec_passes(), last.topo = topo, last.minus_one = g_depth_minus_one;
    return p;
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

// ---- the draw, in its steps
// Whether the draw is drawn at all, and the topology it takes (quads: a triangle list, their indices made later); the
// render targets opened first, their formats are in the pipeline's key. 0: not drawn (counted, said why).
static int draw_wanted(VkRec *r, const Draw *d, VkIndPlan *ind, VkPrimitiveTopology *topo) {
    if (d->mode == NVN_DRAW_PRIMITIVE_PATCHES) g_patch_draws++;
    if (!g_st.render_enable) {
        vk_trace_log("draw: rendering disabled (SetRenderEnable): not drawn");
        g_disabled++;
        return 0;
    }
    if (vk_light_draw(r)) return 0;   // a step without a picture: the next picture draws it again (frame-pipeline.md#light-replay)
    if (d->ind && !vk_indirect_check(d, ind)) {   // logged and counted there
        g_skipped += ind->records != 0;
        return 0;
    }
    int restart_ok;
    *topo = vk_state_topology(d->mode, &restart_ok);
    if ((int)*topo < 0 && d->mode != NVN_DRAW_PRIMITIVE_QUADS) {
        vk_exec_once("topology", "vk exec: primitive %d has no Vulkan topology (line loops, quad strips, polygons): "
                     "skipped", d->mode);
        g_skipped++;
        return 0;
    }
    if (d->mode == NVN_DRAW_PRIMITIVE_QUADS) *topo = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    if (!vk_exec_begin_pass(r)) {
        vk_exec_once("no target", "vk exec: a draw with no render target: skipped");
        g_skipped++;
        return 0;
    }
    return 1;
}

// What this back end does not draw as the game asked (logged once each), and the first tessellated draw.
static void draw_notes(const VkRec *r, const Draw *d, const VkPipe *p, const VkGfxKey *k) {
    for (int i = 0; i < (g_st.nvp ? g_st.nvp : 1); i++)
        if (g_st.vp_swizzle[i] != VP_SWIZZLE_IDENTITY) {
            vk_trace_log("  viewport %d swizzle %#x is not applied", i, g_st.vp_swizzle[i]);
            vk_exec_once("viewport swizzle", "vk exec: a draw under viewport swizzle %#x (viewport %d): not applied "
                         "(fs %.12s)", g_st.vp_swizzle[i], i, p->stage[1] ? p->stage[1]->key : "-");
        }
    if (p->stage[2] && p->stage[2]->layer_is_viewport && (uint32_t)g_st.nvp > r->layers)
        vk_exec_once("viewport layer", "vk exec: a viewport mask over %d viewports into %u layers (fs %.12s): copies past "
                     "the last layer are not defined in Vulkan", g_st.nvp, r->layers, p->stage[1] ? p->stage[1]->key : "-");
    if (k->shader[3] || k->shader[4]) {   // the stadium's grass, the sea of clouds (docs/dev/game/rendering.md)
        if (!g_tess_draws++)
            rt_log("vk exec: first draw with tessellation stages: program %#llx, primitive %d, patch size %d",
                   (unsigned long long)g_st.program, d->mode, k->patch_points);
    }
}

// The draw's viewports, its descriptors, the scene producer told, the quality pass's variant, the pipeline bound in
// an open pass. The pipeline to draw with; NULL: not drawn (counted).
static VkPipe *draw_bound(VkRec *r, VkPipe *p, const VkGfxKey *k, const Draw *d) {
    uint32_t fixn = has_viewport_fix(p->stage[2]) ? 16 : k->vp_fix ? 1 : 0, used = p->stage[2] ? 16 : 1;
    viewports(r, fixn, used, p->stage[0] ? p->stage[0]->key : "-",
              p->stage[2] ? p->stage[2]->key : "-");   // before binding: the fan-out program reads r->vp_k
    if (r->observe_views) r->view_sample = NULL;
    if (r->scene_effects || vk_scene_on) r->post_input = VK_NULL_HANDLE;
    if (!vk_exec_bind(r, p, VK_PIPELINE_BIND_POINT_GRAPHICS, NULL, d->base_instance)) {
        vk_trace_log("draw of program %#llx: binding failed: skipped", (unsigned long long)g_st.program);
        g_skipped++;
        return NULL;
    }
    // doc: docs/dev/reference/vk-backend.md#the-scene-producer
    int scene_end = vk_scene_on ? vk_scene_draw(r, p, k) : 0;
    if (scene_end) {
        if (scene_end > 0) vk_scene_evaluate(r);
        // A resolve can bind its own graphics or compute descriptors. Restore the reader's complete set.
        if (!vk_exec_bind(r, p, VK_PIPELINE_BIND_POINT_GRAPHICS, NULL, d->base_instance)) {
            g_skipped++;
            return NULL;
        }
    }
    if (p->roles && r->scene_effects) p = vk_quality_pass(r, p, k);
    if (!vk_exec_begin_pass(r)) {   // binding may have closed it to fill a texture
        vk_trace_log("draw: no render target after binding: skipped");
        g_skipped++;
        return NULL;
    }
    if (r->bound_graphics != p->pipe) {
        vkCmdBindPipeline(r->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p->pipe);
        r->bound_graphics = p->pipe;
    }
    if (p->push) vkCmdPushConstants(r->cb, p->layout, p->push, 0, VK_POSITION_FIX_BYTES, r->vp_k[0]);
    return p;
}

// The draw command (indirect, indexed or not), with the court's own passes around an indexed one. 0: not drawn.
static int draw_command(VkRec *r, const VkPipe *p, const VkGfxKey *k, const Draw *d, const VkIndPlan *ind, uint32_t inst,
                        VkPrimitiveTopology topo) {
    if (vk_trace_full()) {
        char label[96];
        snprintf(label, sizeof label, "draw %llu: vs %.8s fs %.8s, %u x %u%s", (unsigned long long)g_draws,
                 p->stage[0] ? p->stage[0]->key : "-", p->stage[1] ? p->stage[1]->key : "-", d->count, inst,
                 d->ind ? " indirect" : "");
        vk_gputime_trace_mark(r->cb, label);
    }
    if (d->ind) {
        if (!vk_indirect_record(r, d, ind)) {
            g_skipped++;
            return 0;
        }
    } else if (d->indexed) {
        if (p->court == COURT_PAINT && vk_court_paint(r, p, k, d)) vk_exec_dynamic_state(r, topo);
        vkCmdDrawIndexed(r->cb, d->count, inst, d->first, d->base_vertex, d->base_instance);
        if (p->court == COURT_STRIPE || p->court == COURT_TURF) vk_court_grass(r, p, k, d, g_draws);
    } else {
        vkCmdDraw(r->cb, d->count, inst, d->first, d->base_instance);
    }
    return 1;
}

// What follows a drawn draw: motion of the scene's objects, temporal facts, the view observer, the quality passes.
static void draw_observed(VkRec *r, VkPipe *p, const VkGfxKey *k, const Draw *d, uint32_t inst) {
    if (p->stage[1] && p->stage[1]->game_composite && !k->fxaa_off) vk_fxaa_note();
    if (vk_scene_on) vk_objects_draw(r, p, k, d);
    if (vk_temporal_active) vk_temporal_draw(r, p, k, d, vk_exec_passes());
    if (r->observe_views) vk_view_record_draw(r, k, p);
    if (r->scene_effects && p->stage[1] && p->stage[1]->scene_post && !p->stage[2] && !p->stage[3] &&
        !p->stage[4] && !d->ind && d->count == 3 && inst == 1)
        vk_quality_draw(r, 1);
    else if (r->scene_effects && r->depth && (r->color[2] || r->color[0]) &&
             vk_state_field(VKS_DS_DEPTH_TEST, g_st.ds) && vk_state_field(VKS_DS_DEPTH_WRITE, g_st.ds))
        vk_quality_draw(r, 0);
}

static void draw(VkRec *r, Draw *d) {
    VkIndPlan ind = {0};
    VkPrimitiveTopology topo;
    if (!draw_wanted(r, d, &ind, &topo)) return;
    const VkGfxKey *k;
    VkPipe *p = draw_pipeline(r, topo, &k);
    if (!p || !p->pipe || vk_exec_skipped_shader(p)) {
        vk_exec_trace_no_pipeline(p);
        g_skipped++;
        return;
    }
    draw_notes(r, d, p, k);
    if (!(p = draw_bound(r, p, k, d))) return;
    if (!d->ind && !indices(r, d, &topo)) {   // an indirect draw binds its indices as it records
        vk_trace_log("draw of program %#llx: indices unusable: skipped", (unsigned long long)g_st.program);
        g_skipped++;
        return;
    }
    vk_exec_dynamic_state(r, topo);
    vk_exec_bind_vertices(r, p->streams);
    uint32_t inst = d->instances ? d->instances : 1;
    if (!draw_command(r, p, k, d, &ind, inst, topo)) return;
    draw_observed(r, p, k, d, inst);
    g_draws++;
    r->draws++;   // completed draws in this job, used to choose the early submission boundary
    vk_exec_note_recent(g_st.program, p->stage[0] ? p->stage[0]->key : NULL, p->stage[1] ? p->stage[1]->key : NULL, k);
    if (vk_trace_active()) vk_exec_trace_draw(r, d, p, topo, g_draws), vk_trace_pixel(r, g_draws, p->stage[0], p->stage[1]);
}

// ---- the draw commands' handlers
#define H(name) static void name(VkRec *r, const NvnOp *op, const uint64_t *w)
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

void vk_exec_draw_handlers(VkExecHandler *t) {
#define E(n, h) t[NVN_ID_nvnCommandBuffer##n] = h
    E(DrawArrays, h_draw_arrays), E(DrawArraysInstanced, h_draw_arrays_inst), E(DrawElements, h_draw_elements);
    E(DrawElementsBaseVertex, h_draw_elements_bv), E(DrawElementsInstanced, h_draw_elements_inst);
    E(DrawArraysIndirect, h_draw_arrays_ind), E(DrawElementsIndirect, h_draw_elements_ind);
    E(MultiDrawArraysIndirectCount, h_multi_draw_arrays_ind);
    E(MultiDrawElementsIndirectCount, h_multi_draw_elements_ind);
#undef E
}
