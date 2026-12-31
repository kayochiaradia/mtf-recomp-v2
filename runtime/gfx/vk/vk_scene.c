// Recognises the 3D scene views of each frame on the replay thread (plano-28 lot B: sections 3.1, 3.2, 3.3 and 3.7).
// The previous frame's composite chain names the scene's depth (S) and colour (L) images; the view opens at the first
// depth-writing draw on S and ends before the first draw or dispatch without S that samples L (post-processing). The
// camera is the VS c5 block of the first draw on S whose position reads c5's view-projection rows, copied when the
// draw is recorded. GTAO can use this camera without enabling jitter or temporal reconstruction. Split screen draws its
// views one after another into the same images, each with its own post-processing and composite: each is one view here.
// doc: docs/dev/reference/vk-backend.md#the-scene-producer
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "base/log.h"
#include "base/step_rate.h"
#include "vk_position_inputs.h"
#include "vk_scene.h"
#include "vk_scale.h"
#include "vk_objects.h"
#include "vk_view_pass.h"

int vk_scene_on;
static int debug, track_camera;
int vk_scene_debug(void) { return debug; }

enum { SAMPLES = 32, WRITTEN = 512, READS = 6, FACTS = 256, VP_BYTES = 64, BLOCK_BYTES = 0x400, SCAN_BYTES = 0x400,
       HOLD_PRESENTS = 60 };
typedef struct { VkImage image, depth, reads[READS]; VkImageView view; VkFormat format; unsigned nreads; } Written;
typedef struct ShaderFacts { struct ShaderFacts *next; const VkShader *shader; VkPositionFacts facts; } ShaderFacts;

static SceneFrame fr;
static SceneCounts counts;
static uint64_t first_abandoned, last_abandoned;
// What a view keeps from one frame to the next. Views of one frame share nothing but the images they draw into.
typedef struct {
    int evaluated, has_camera;          // in the frame before (or before the menu: vk_scene_history_held)
    int now_evaluated, now_camera;      // in this frame
    int have_older;
    TemporalCamera older, camera;
    uint64_t step;                      // the game's step of camera (0: not known)
    ViewSurface color, depth;
    uint32_t phase;
    unsigned idle;                      // presents since it was last drawn; its GPU memory goes after a second
} ViewPast;
static ViewPast past[SCENE_VIEWS];
static int consumer;
static int closed;         // no more views in this frame
static int cleared_again;  // S was cleared after the last view ended: the next draw into S and L opens another
static float clear_again;
static int resolved;       // the last view was evaluated, and no other began
static int shown;          // the last present: every view of the frame was evaluated
static int hold_left;      // presents the history still survives without a view once the focus is back
static VkImage learned_depth, learned_color;   // from the previous frame's composite chain
static VkImage samples[SAMPLES];
static unsigned nsamples;
static uint32_t bound_banks;
static const uint8_t *bank_host[3 + 18];
static Written written[WRITTEN];               // the last writer of each colour image this frame (open addressing)
static VkImage chain_depth, chain_color;
static int chain_state;                        // 0 not seen, 1 one candidate, -1 none or several
static uint8_t scene_vp[VP_BYTES];             // the camera's view-projection rows, as the block holds them
static ShaderFacts *facts_cache[FACTS];
static int (*gpu)(VkRec *r, const SceneEval *e) = vk_scene_gpu_evaluate;

// A reduced view that a retired image ended between two jobs: its colour and depth go back to the game's images at the
// next draw or dispatch, the first point with a command buffer (vk_scene_retired). Replay thread only.
static int restore_due;

static void frame_reset(void) {
    restore_due = 0;
    fr = (SceneFrame){.camera_state = SCENE_NO_C5_WRITER};
    memset(written, 0, sizeof written);
    chain_state = 0, chain_depth = chain_color = VK_NULL_HANDLE;
    closed = cleared_again = resolved = 0;
}

// doc: docs/dev/reference/vk-backend.md#the-scene-producer
void vk_scene_start(void) {
    const char *s = cfg_str("temporal-inputs");
    debug = !strcmp(s, "vectors") ? 1 : !strcmp(s, "depth") ? 2 : !strcmp(s, "objects") ? 3 : !strcmp(s, "light") ? 4 : 0;
    consumer = vk_view_at_scene() || debug;
    track_camera = consumer || !strcmp(s, "camera");
    if (!track_camera && strcmp(s, "off")) rt_log("vk scene: unknown temporal-inputs '%s', off", s);
    vk_scene_on = track_camera || vk_scene_gtao();
    counts = (SceneCounts){0};
    first_abandoned = last_abandoned = 0;
    memset(past, 0, sizeof past);
    hold_left = shown = 0;
    learned_depth = learned_color = VK_NULL_HANDLE;
    frame_reset();
    vk_scene_bind();   // court markings can read a model bank even when the scene consumer is off
    if (!vk_scene_on) return;
    rt_log("vk scene: temporal inputs from the scene camera; consumer: %s", debug ? s : vk_view_at_scene() ? "the upscaler"
           : "none (recognition and checks only)");
}

int vk_scene_resolved(void) { return vk_scene_on && resolved; }
int vk_scene_present_resolved(void) { return vk_scene_on && shown; }
void vk_scene_test_consumer(int present) { consumer = present; }
void vk_scene_test_gpu(int (*fn)(VkRec *r, const SceneEval *e)) { gpu = fn ? fn : vk_scene_gpu_evaluate; }
const SceneFrame *vk_scene_frame(void) { return &fr; }

// Depth reconstruction in gtao.comp uses an infinite far plane and a centred camera with square pixels.
// The limit is in units of the near distance. Without a matching camera keep the screen-space estimate.
// doc: docs/dev/reference/vk-backend.md#optional-scene-quality
int vk_scene_ao_metrics(const SceneFrame *view, VkImage depth, uint32_t w, uint32_t h, float metrics[4]) {
    metrics[0] = 0, metrics[1] = h ? 1.f / h : 0, metrics[2] = (float)w, metrics[3] = (float)h;
    const TemporalCamera *c = &view->camera;
    if (!depth || view->camera_state != SCENE_CAMERA_OK || view->depth.image != depth ||
        view->depth.rect.offset.x || view->depth.rect.offset.y || view->depth.rect.extent.width != w ||
        view->depth.rect.extent.height != h || !c->near_at_zero || !isinf(c->far_plane) ||
        c->projection[0][2] || c->projection[1][2] || !(c->near_plane > 0)) return 0;
    double x = c->projection[0][0] * w, y = c->projection[1][1] * h;
    if (!(y > 0) || fabs(x - y) > 0.01 * y) return 0;
    // Bound distant horizons to 0.30 scene units. See the line and contact tests in docs/tested/courts.md.
    metrics[0] = (float)(0.30 / c->near_plane);
    metrics[1] = (float)(2.0 / y);
    return 1;
}
SceneCounts vk_scene_counts(void) { return counts; }

void vk_scene_bind(void) { nsamples = 0, bound_banks = 0; }

// doc: docs/dev/reference/vk-backend.md#object-history
// The descriptor has already translated this whole vertex bank. Its host pointer is valid for this
// draw only. Partial mappings still walk the pages and scaled private copies keep the guest projection.
void vk_scene_vertex_bank(unsigned bank, const VkSpan *span) {
    if (bank < 3 || bank >= 3 + 18) return;
    if (span->host && span->avail >= g_st.ubo[0][bank - 3].size) {
        bank_host[bank] = span->host;
        bound_banks |= 1u << bank;
    } else bound_banks &= ~(1u << bank);
}
void vk_scene_sample(const VkTexView *v) {
    if (v && v->image && nsamples < SAMPLES) samples[nsamples++] = v->image;
}

void vk_scene_clear(VkImage image, float depth) {
    if (!image || image != learned_depth) return;
    if (fr.phase == SCENE_IDLE) fr.clear = depth, fr.cleared = 1;
    else if (fr.phase == SCENE_ENDED) clear_again = depth, cleared_again = 1, resolved = 0;
}

static void abandon(const char *reason) {
    if (!counts.abandoned++) {
        first_abandoned = counts.frames + 1;
        rt_log("vk scene: first unfinished view at frame %llu (%s, camera %d, %ux%u, colour %d, scaled %d)",
               (unsigned long long)first_abandoned, reason, fr.camera_state, fr.depth.rect.extent.width,
               fr.depth.rect.extent.height, fr.color.format, fr.scaled);
    }
    last_abandoned = counts.frames + 1;
}

// Pool retirement can concern an unrelated texture, even during a continuous rally. Forget stale
// dependencies while preserving the probe chain of the open-addressed writer table.
// doc: docs/dev/reference/vk-backend.md#the-scene-producer
void vk_scene_retired(VkImage image) {
    if (!image) return;
    for (int i = 0; i < WRITTEN; i++) {
        Written *w = &written[i];
        if (!w->image) continue;
        if (w->image == image || w->depth == image) w->depth = VK_NULL_HANDLE, w->nreads = 0;
        for (unsigned j = 0; j < w->nreads; j++)
            if (w->reads[j] == image) w->reads[j] = VK_NULL_HANDLE;
    }
    if (image != learned_depth && image != learned_color && image != chain_depth && image != chain_color) return;
    if (fr.phase == SCENE_OPEN) abandon("retired");
    // A reduced view must not stay active with nothing to publish it: later draws on the scene depth would go on
    // into the reduced images and the composite read the game's, which hold only their clear. When the retired
    // image is one the view stands in for, there is nothing to restore into (it is being destroyed): the view just
    // stops; otherwise its pictures go back at the next draw or dispatch (review of 2026-12-20, finding 5).
    if (fr.phase == SCENE_OPEN && fr.scaled) {
        if (vk_scale_original(image)) vk_scale_present(), fr.scaled = 0;
        else restore_due = 1;
    }
    fr.phase = SCENE_ENDED, closed = 1;   // its images may be gone: nothing more in this frame
    chain_state = -1;
}

static int sampled(VkImage image) {
    for (unsigned i = 0; i < nsamples; i++)
        if (samples[i] == image) return 1;
    return 0;
}

// ---- the composite chain: composite <- T's last writer <- the one sampled image whose last writer had a depth
static Written *slot(VkImage image, int make) {
    unsigned h = (unsigned)(((uint64_t)image >> 4) ^ ((uint64_t)image >> 20)) % WRITTEN;
    for (unsigned n = 0; n < WRITTEN; n++, h = (h + 1) % WRITTEN) {
        if (written[h].image == image) return &written[h];
        if (!written[h].image) {
            if (!make) return NULL;
            written[h].image = image;
            return &written[h];
        }
    }
    return NULL;   // full: the chain of this frame is not learned
}

static void follow_chain(void) {
    VkImage depth = VK_NULL_HANDLE, color = VK_NULL_HANDLE;
    int found = 0;
    for (unsigned i = 0; i < nsamples; i++) {
        const Written *t = slot(samples[i], 0);
        for (unsigned j = 0; t && j < t->nreads; j++) {
            const Written *x = slot(t->reads[j], 0);
            if (!x || !x->depth || x->format != VK_FORMAT_B10G11R11_UFLOAT_PACK32) continue;
            if (found && x->image == color && x->depth == depth) continue;
            found++, depth = x->depth, color = x->image;
        }
    }
    chain_state = found == 1 ? 1 : -1;
    chain_depth = found == 1 ? depth : VK_NULL_HANDLE, chain_color = found == 1 ? color : VK_NULL_HANDLE;
}

// Some courts composite light into L after detaching S. The draw still uses the previous
// RGB as destination * source alpha. A copy, or a different view of the allocation, breaks the pair.
// doc: docs/dev/reference/vk-backend.md#the-scene-producer
static int light_overlay(const Written *w, const VkTexView *target, const VkGfxKey *k, int i) {
    if (!w->depth || w->view != target->view || w->format != VK_FORMAT_B10G11R11_UFLOAT_PACK32 ||
        w->format != target->format || !(k->blend_enable & (1u << i))) return 0;
    const uint8_t *b = k->blend[i];
    return vk_state_blend_op(b[4]) == VK_BLEND_OP_ADD && vk_state_blend_factor(b[0]) == VK_BLEND_FACTOR_ONE &&
           vk_state_blend_factor(b[1]) == VK_BLEND_FACTOR_SRC_ALPHA;
}

static void learn(const VkRec *r, const VkPipe *p, const VkGfxKey *k) {
    for (int i = 0; i < 8; i++) {
        if (!r->color[i]) continue;
        Written *w = slot(r->color[i]->image, 1);
        if (!w) { chain_state = -1; return; }
        if (r->depth) w->depth = r->depth->image;
        else if (!light_overlay(w, r->color[i], k, i)) w->depth = VK_NULL_HANDLE;
        w->view = r->color[i]->view;
        w->format = r->color[i]->format;
        w->nreads = 0;
        for (unsigned j = 0; j < nsamples && w->nreads < READS; j++) w->reads[w->nreads++] = samples[j];
    }
    // The tone mapper identifies its linear input even when a family omits the final FXAA composite.
    if (p->stage[1] && p->stage[1]->scene_post && r->post_input && sampled(r->post_input)) {
        Written *w = slot(r->post_input, 0);
        if (w && w->depth && w->format == VK_FORMAT_B10G11R11_UFLOAT_PACK32) {
            if (chain_state && (w->depth != chain_depth || w->image != chain_color)) chain_state = -1;
            else if (!chain_state) chain_state = 1, chain_depth = w->depth, chain_color = w->image;
        }
    }
    if (p->stage[1] && p->stage[1]->game_composite && !chain_state) follow_chain();
}

// ---- position facts of a vertex program, cached by shader
VkPositionFacts vk_scene_facts(const VkShader *s) {
    if (s->tr) s = s->tr;
    unsigned bucket = (unsigned)((uintptr_t)s >> 4) % FACTS;
    for (ShaderFacts *f = facts_cache[bucket]; f; f = f->next)
        if (f->shader == s) return f->facts;
    VkPositionFacts value = vk_position_inputs(s);
    ShaderFacts *f = malloc(sizeof *f);
    if (f) *f = (ShaderFacts){facts_cache[bucket], s, value}, facts_cache[bucket] = f;
    return value;
}

// doc: docs/dev/reference/vk-backend.md#object-history
const uint8_t *vk_scene_bank(unsigned bank, uint32_t at, uint8_t *scratch, size_t *n) {
    size_t size = *n;
    *n = 0;
    if (bank < 3 || bank >= 3 + 18 || !size) return NULL;
    VkRange g = g_st.ubo[0][bank - 3];
    if (!g.addr || g.size <= at) return NULL;
    if (size > g.size - at) size = (size_t)(g.size - at);
    if (bound_banks & (1u << bank)) {
        *n = size;
        return bank_host[bank] + at;
    }
    size_t done = 0;
    while (done < size) {
        uint64_t avail;
        const void *src = gfx_gpu_to_host(g.addr + at + done, &avail);
        if (!src || !avail) break;
        size_t take = avail < size - done ? (size_t)avail : size - done;
        memcpy(scratch + done, src, take);
        done += take;
    }
    *n = done;
    return done ? scratch : NULL;
}

// Row 3 of a view-projection (bytes 48..64) is (0, 0, 0, 1) for an orthographic or 2D transform.
static int perspective(const float m[16]) {
    for (int i = 0; i < 16; i++)
        if (!isfinite(m[i])) return 0;
    return m[12] != 0 || m[13] != 0 || m[14] != 0 || m[15] != 1;
}

// 1 when the position reads a projective matrix: a 64-byte window, on a 16-byte step inside a bank's read interval
// (the bound range's first 1 KiB for an indexed read), whose fourth row is not (0, 0, 0, 1). *scene: one equals the
// camera's view-projection (c5's, and the crowd's c13: docs/dev/game/rendering.md#court-camera-block). Banks 3 to 17:
// g_st.ubo holds up to 20, but no program of the game names a constant bank above 16 (census of the 35,045 translated
// static programs, every stage, 2026-12-20), so the scan stops where vk_motion.c's variants stop.
static int projected(const VkPositionFacts *f, int *scene) {
    static uint8_t scratch[SCAN_BYTES];
    int found = 0;
    for (unsigned b = 3; b < 18; b++) {
        if (!(f->may.banks >> b & 1)) continue;
        int whole = f->whole >> b & 1;
        uint32_t lo = whole ? 0 : f->first[b] & ~15u, hi = whole ? SCAN_BYTES : f->end[b];
        if (hi > lo + SCAN_BYTES) hi = lo + SCAN_BYTES;
        if (hi < lo + VP_BYTES) continue;
        size_t n = hi - lo;
        const uint8_t *bytes = vk_scene_bank(b, lo, scratch, &n);
        for (size_t at = 0; at + VP_BYTES <= n; at += 16) {
            float m[16];
            memcpy(m, bytes + at, VP_BYTES);
            if (!perspective(m)) continue;
            found = 1;
            if (fr.camera_state != SCENE_CAMERA_OK) return 1;
            if (!memcmp(m, scene_vp, VP_BYTES)) {
                *scene = 1;
                return 1;   // both questions answered, later banks cannot change the result
            }
        }
    }
    return found;
}

// Inside the view every draw on S is jittered but a screen-space one: a vertex program alone whose position reads no
// projective matrix and no resource (the lighting rectangles from c10, full-screen passes from the vertex index).
// doc: docs/dev/reference/vk-backend.md#scene-jitter
static SceneDraw jitter_class(const VkPipe *p) {
    if (!fr.jittered) return SCENE_NO_JITTER_FRAME;
    // a geometry or tessellation stage places the vertices: its position is not the vertex program's
    if (!p->stage[0] || p->stage[2] || p->stage[3] || p->stage[4]) return SCENE_JITTERED;
    VkPositionFacts f = vk_scene_facts(p->stage[0]);
    if (f.may.reason != POS_OK || f.resources) return SCENE_JITTERED;   // not known: jittered
    int scene = 0;
    if (!projected(&f, &scene)) return SCENE_SCREEN_SPACE;
    if (fr.camera_state == SCENE_CAMERA_OK && !scene) counts.vp_mismatch++;
    return SCENE_JITTERED;
}

// doc: docs/dev/reference/vk-backend.md#the-scene-camera
static void take_camera(const VkPipe *p, const VkGfxKey *k) {
    if (!p->stage[0] || p->stage[2] || p->stage[3] || p->stage[4]) return;
    VkPositionFacts f = vk_scene_facts(p->stage[0]);
    if (f.may.reason != POS_OK || !(f.may.banks >> 5 & 1) || f.first[5] != 0 || f.end[5] < VP_BYTES) return;
    // the first draw on S whose position reads c5's view-projection: its block is the frame's camera, or none
    static uint8_t scratch[BLOCK_BYTES];
    size_t n = sizeof scratch;
    const uint8_t *block = vk_scene_bank(5, 0, scratch, &n);
    fr.depth_state = (CameraDepth){(CameraCompare)vk_state_compare((int)vk_state_field(VKS_DS_DEPTH_FUNC, g_st.ds)),
                                   fr.clear, fr.viewport.minDepth, fr.viewport.maxDepth, k->depth_minus_one};
    if (!fr.cleared) fr.camera_state = SCENE_NO_CLEAR;
    else if (n < 0x170) fr.camera_state = SCENE_UNREADABLE_BLOCK;
    else if (!camera_decode(block, n, fr.depth_state, &fr.camera)) fr.camera_state = SCENE_NOT_PERSPECTIVE;
    else fr.camera_state = SCENE_CAMERA_OK, memcpy(scene_vp, block, VP_BYTES);
}

// The view's rectangle: device viewport 0 of its first draw, whole pixels inside the target, either height sign.
static int view_rect(const VkRec *r, VkRect2D *out) {
    const VkViewport *v = &r->vp[0];
    float y = v->height < 0 ? v->y + v->height : v->y, h = fabsf(v->height);
    if (!(v->x >= 0 && y >= 0 && v->width >= 1 && h >= 1 && v->x + v->width <= r->width && y + h <= r->height) ||
        v->x != floorf(v->x) || y != floorf(y) || v->width != floorf(v->width) || h != floorf(h))
        return 0;
    *out = (VkRect2D){{(int32_t)v->x, (int32_t)y}, {(uint32_t)v->width, (uint32_t)h}};
    return 1;
}

static void open_view(VkRec *r) {
    VkRect2D rect;
    ViewPast *was = &past[fr.index];
    fr.phase = SCENE_OPEN;
    was->idle = 0;
    counts.views++;
    if (!view_rect(r, &rect)) {   // no rectangle the vectors can cover: recognised, never evaluated
        fr.camera_state = SCENE_BAD_VIEWPORT;
        counts.camera[SCENE_BAD_VIEWPORT]++;
        fr.phase = SCENE_ENDED;   // never take a partial view or treat a later draw as its first
        return;
    }
    fr.viewport = r->vp[0];
    fr.depth = vk_view_surface(r->depth, rect);
    fr.depth_id = g_st.zt;
    fr.render = rect.extent;
    if (vk_view_at_scene() && !vk_view_scene_size(rect.extent, &fr.render)) fr.render = (VkExtent2D){0};
    fr.phase_index = was->phase;
    fr.phase_count = camera_phase_count(rect.extent.width, fr.render.width, 0);
    fr.jittered = consumer && was->evaluated && fr.cleared && fr.render.width && fr.render.height;
    if (!fr.jittered || !camera_jitter(was->phase, fr.phase_count, (int)fr.render.width,
                                       fr.viewport.height < 0 ? -(int)fr.render.height : (int)fr.render.height,
                                       &fr.jitter))
        fr.jitter = (CameraJitter){{0}}, fr.jittered = 0;
}

// Use the same pose history when selecting jitter and when supplying vectors to the provider.
// doc: docs/dev/reference/vk-backend.md#scene-cuts-and-history
// The steps of the game since the view's last camera (frame-pipeline.md#temporal-data-across-steps-without-a-picture): 1 to 4 when
// steps without a picture lie between; 1 otherwise (a longer gap is no picture interval, the strict limits apply).
static int scene_cut(const VkRec *r, int changed) {
    const ViewPast *was = &past[fr.index];
    uint64_t step = r->job ? r->job->step : 0, d = step && was->step ? step - was->step : 1;
    return camera_cut_steps(was->have_older ? &was->older : NULL, was->has_camera ? &was->camera : NULL, &fr.camera, changed,
                            d >= 1 && d <= 4 ? (int)d : 1);
}

// A draw with S bound inside the view: L's target view, the camera, and its jitter.
static void scene_draw(VkRec *r, const VkPipe *p, const VkGfxKey *k) {
    for (int i = 0; i < 8 && !fr.color.image && fr.depth.image; i++)
        if (r->color[i] && r->color[i]->image == learned_color) fr.color = vk_view_surface(r->color[i], fr.depth.rect);
    int writes = vk_state_field(VKS_DS_DEPTH_TEST, g_st.ds) && vk_state_field(VKS_DS_DEPTH_WRITE, g_st.ds);
    if (fr.camera_state == SCENE_NO_C5_WRITER && writes && fr.depth.image) take_camera(p, k);
    int first = !fr.draws[SCENE_JITTERED] && !fr.draws[SCENE_SCREEN_SPACE] && !fr.draws[SCENE_NO_JITTER_FRAME];
    if (first && fr.jittered && fr.camera_state != SCENE_NO_C5_WRITER) {
        // Only cancel before any scene geometry. A late camera must keep the same offset as its crowd.
        const ViewPast *was = &past[fr.index];
        int changed = fr.depth.image != was->depth.image || (fr.color.image && fr.color.image != was->color.image);
        if (fr.camera_state != SCENE_CAMERA_OK || scene_cut(r, changed))
            fr.jittered = 0, fr.jitter = (CameraJitter){0};
    }
    if (first && fr.render.width && memcmp(&fr.render, &fr.depth.rect.extent, sizeof fr.render)) {
        if (!vk_scale_compatible(r, &fr) || (fr.jittered && !(fr.scaled = vk_scale_begin(r, &fr)))) {
            // A warm-up frame may seed history at the requested size. A different layout must stay original.
            fr.jittered = 0, fr.jitter = (CameraJitter){0}, fr.render = (VkExtent2D){0};
            vk_exec_once("scale family", "vk scene: no matching reduced attachments for this view");
        }
    }
    if (fr.scaled) vk_scale_viewports(r);
    SceneDraw why = jitter_class(p);
    fr.draws[why]++, counts.draws[why]++;
    if (why != SCENE_JITTERED) return;
    // Without a geometry stage only viewport zero can be selected. Other slots can still hold the
    // last cascade's viewport, already clamped to the device boundary before this subpixel shift.
    uint32_t active = p->stage[2] ? r->nvp : (r->nvp != 0);
    for (uint32_t i = 0; i < active; i++)
        vk_viewport_jitter(&r->vp[i], fr.jitter.viewport, g_vk.caps.limits.viewportBoundsRange);
}

// 1: the reduced view ended by a retired image was restored now (the caller's bindings are gone).
static int restore(VkRec *r) {
    if (!restore_due) return 0;
    restore_due = 0;
    if (!fr.scaled) return 0;
    vk_scene_gpu_fallback(r, &fr);
    return 1;
}

// A step without a picture that is replayed whole draws the scene once more before the picture's own: it is not the
// picture's view. Recognising it would end the frame's view before the picture's step begins, and that step would then
// be shown without its reconstruction.
static int unpictured(const VkRec *r) { return r->job && r->job->no_picture; }

// Another view of split screen: the last one has ended, S was cleared again, and this draw goes into S and L at once.
// A portrait or a HUD element that reuses S after the composite draws into the window, never into L.
// doc: docs/dev/reference/vk-backend.md#split-screen
static int another_view(const VkRec *r) {
    if (fr.phase != SCENE_ENDED || closed || !cleared_again || fr.index + 1 >= SCENE_VIEWS) return 0;
    for (int i = 0; i < 8; i++)
        if (r->color[i] && r->color[i]->image == learned_color) return 1;
    return 0;
}

// doc: docs/dev/reference/vk-backend.md#the-scene-producer
int vk_scene_draw(VkRec *r, const VkPipe *p, const VkGfxKey *k) {
    if (restore(r)) return -1;   // the view has ended: this draw is not the scene's
    if (unpictured(r)) return 0;
    int on_depth = r->depth && learned_depth && r->depth->image == learned_depth, ends = 0;
    int writes = vk_state_field(VKS_DS_DEPTH_TEST, g_st.ds) && vk_state_field(VKS_DS_DEPTH_WRITE, g_st.ds);
    // Selection portraits and HUD elements can reuse the depth image after the background composite.
    // They never feed the current frame's tone mapper and must not open or jitter a court view.
    if (fr.phase == SCENE_IDLE && p->stage[1] && p->stage[1]->game_composite) fr.phase = SCENE_ENDED, closed = 1;
    else if (fr.phase == SCENE_IDLE && on_depth && writes) open_view(r);
    else if (on_depth && writes && another_view(r)) {
        fr = (SceneFrame){.camera_state = SCENE_NO_C5_WRITER, .index = fr.index + 1, .clear = clear_again, .cleared = 1};
        cleared_again = resolved = 0;
        open_view(r);
    }
    // The game's own copy of the unfinished colour, for effects that bend it: the view goes on after it.
    else if (fr.phase == SCENE_OPEN && !on_depth && sampled(learned_color)) ends = !(p->stage[1] && p->stage[1]->scene_copy);
    else if (fr.phase == SCENE_OPEN && p->stage[1] && p->stage[1]->game_composite) {
        abandon("early composite");
        if (fr.scaled) {
            vk_scene_gpu_fallback(r, &fr);
            ends = -1;   // fallback graphics work also clobbers the reader's bindings
        }
        fr.phase = SCENE_ENDED;
    }
    if (fr.phase == SCENE_OPEN && on_depth) scene_draw(r, p, k);
    learn(r, p, k);
    if (ends) fr.phase = SCENE_ENDED;
    return ends;
}

int vk_scene_dispatch(VkRec *r) {
    if (restore(r)) return -1;   // the view has ended: nothing to evaluate, the caller's bindings are gone
    if (unpictured(r) || fr.phase != SCENE_OPEN || !sampled(learned_color)) return 0;
    fr.phase = SCENE_ENDED;
    return 1;
}

static int same_surface(const ViewSurface *a, const ViewSurface *b) {
    return a->image == b->image && a->format == b->format && a->mip == b->mip && a->layer == b->layer &&
           !memcmp(&a->extent, &b->extent, sizeof a->extent) && !memcmp(&a->rect, &b->rect, sizeof a->rect);
}

// The camera token of a view: its family and its index in drawing order. Never an image address, so a history
// survives reused storage. A view that takes another's place is a camera cut like any other.
static uint64_t camera_token(ViewFamily family, unsigned index) { return ((uint64_t)family << 8 | index) + 1; }
unsigned vk_scene_view_index(uint64_t token) { return (unsigned)((token - 1) & 0xff); }

// doc: docs/dev/reference/vk-backend.md#scene-cuts-and-history
void vk_scene_evaluate(VkRec *r) {
    if (fr.camera_state == SCENE_CAMERA_OK && !fr.color.image) fr.camera_state = SCENE_NO_COLOR;
    counts.camera[fr.camera_state]++;
    if (fr.camera_state != SCENE_CAMERA_OK) {   // no camera: no vectors, no consumer, no jitter next frame
        vk_scene_gpu_fallback(r, &fr);          // a reduced view begun before the camera was known goes back
        return;
    }
    ViewPast *was = &past[fr.index];
    int changed = !same_surface(&was->color, &fr.color) || !same_surface(&was->depth, &fr.depth);
    // a camera cut: no previous camera, or a jump or new surfaces (the vectors are zero); a new history also when the
    // consumer did not take the frame before
    int jump = scene_cut(r, changed);
    int cut = jump || !was->evaluated;
    SceneEval e = {&fr, jump ? NULL : &was->camera, camera_token(VIEW_SCENE, fr.index), cut ? VIEW_FIRST_AFTER_CUT : VIEW_CONTINUOUS,
                   r->job ? r->job->seq : 0};
    int ok = gpu(r, &e);
    counts.cuts += jump && was->has_camera;
    counts.evaluated += ok != 0;
    resolved = ok != 0;
    was->now_camera = 1, was->now_evaluated = ok != 0;
    was->have_older = ok && was->evaluated && was->has_camera && !changed;
    if (was->have_older) was->older = was->camera;
    was->camera = fr.camera, was->color = fr.color, was->depth = fr.depth;
    was->step = r->job ? r->job->step : 0;
    was->has_camera = 1, was->evaluated = ok != 0;
    if (ok) was->phase = cut ? 0 : fr.phase_index + 1;   // the phase moves on only after a taken frame
}

// Out of focus (the settings menu, which stands for HOME) the game draws black and its match stands still: the picture
// it comes back to is the one it left. Its history is kept for as long as that lasts and for the few pictures the game
// still takes to draw the scene again; the first view after it passes the same tests against the last camera and
// surfaces as any other.
// doc: docs/dev/reference/vk-backend.md#the-history-behind-the-menu
int vk_scene_history_held(void) { return !step_rate_in_focus() || hold_left > 0; }

static void end_views(void) {
    unsigned drawn = fr.phase == SCENE_IDLE ? fr.index : fr.index + 1, taken = 0;
    for (unsigned i = 0; i < SCENE_VIEWS; i++) taken += past[i].now_evaluated != 0;
    shown = taken && taken == drawn;
    if (!step_rate_in_focus()) hold_left = HOLD_PRESENTS;
    else if (taken) hold_left = 0;
    else if (hold_left) hold_left--;
    int held = vk_scene_history_held();
    for (unsigned i = 0; i < SCENE_VIEWS; i++) {
        ViewPast *v = &past[i];
        if (!held) {
            if (!v->now_evaluated) v->evaluated = v->have_older = 0;
            if (!v->now_camera) v->has_camera = 0;
        }
        v->now_evaluated = v->now_camera = 0;
        // The first view's memory stays: every match comes back to it.
        if (i && !held && ++v->idle == VK_VIEW_KEEP_FRAMES) vk_scene_gpu_release(i), vk_objects_release(i);
    }
}

void vk_scene_present(void) {
    int next = track_camera || vk_scene_gtao();
    if (!vk_scene_on) {
        vk_scene_on = next;
        return;
    }
    counts.frames++;
    vk_scale_present();
    vk_objects_present();
    if (fr.phase == SCENE_OPEN) abandon("present");
    end_views();
    if (next && chain_state == 1) learned_depth = chain_depth, learned_color = chain_color;
    else {
        counts.unlearned += learned_depth != VK_NULL_HANDLE;
        learned_depth = learned_color = VK_NULL_HANDLE;
    }
    frame_reset();
    vk_scene_on = next;
}

void vk_scene_stop(void) {
    if (vk_scene_on || counts.frames) {
        SceneCounts c = counts;
        rt_log("vk scene: %llu frames, %llu views, %llu evaluated, %llu cuts, %llu abandoned, %llu frames lost the chain",
               (unsigned long long)c.frames, (unsigned long long)c.views, (unsigned long long)c.evaluated,
               (unsigned long long)c.cuts, (unsigned long long)c.abandoned, (unsigned long long)c.unlearned);
        if (c.abandoned)
            rt_log("vk scene: unfinished views from frame %llu to %llu", (unsigned long long)first_abandoned,
                   (unsigned long long)last_abandoned);
        static const char *const why[] = {"camera", "no c5 writer", "no depth clear", "unreadable c5 block",
                                          "not a perspective camera",
                                          "viewport not whole pixels inside the target", "scene colour never targeted"};
        for (int i = 1; i < SCENE_CAMERA_REASONS; i++)
            if (c.camera[i]) rt_log("vk scene: %llu views without a camera: %s", (unsigned long long)c.camera[i], why[i]);
        rt_log("vk scene: scene draws: %llu jittered, %llu screen-space (not jittered), %llu in frames without jitter; "
               "%llu camera-projected draws whose matrix differs from c5's", (unsigned long long)c.draws[SCENE_JITTERED],
               (unsigned long long)c.draws[SCENE_SCREEN_SPACE], (unsigned long long)c.draws[SCENE_NO_JITTER_FRAME],
               (unsigned long long)c.vp_mismatch);
    }
    vk_scale_stop();
    vk_objects_stop();
    vk_scene_gpu_stop();
    for (unsigned i = 0; i < FACTS; i++)
        while (facts_cache[i]) {
            ShaderFacts *f = facts_cache[i];
            facts_cache[i] = f->next;
            free(f);
        }
    vk_scene_on = debug = track_camera = 0;
}
