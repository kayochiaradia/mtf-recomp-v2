// Recognise only an unambiguous writer -> sampled post pass -> FXAA -> present chain.
#include <string.h>

#include "base/cfg.h"
#include "vk_exec.h"
#include "vk_dlss.h"
#include "vk_fsr.h"
#include "vk_scene.h"
#include "vk_xess.h"
#include "vk_view_pass.h"

typedef struct {
    ViewSurface target, depth, sampled;
    VkCompareOp compare;
    float near_depth, far_depth;
    int depth_write, minus_one, composite;
} ViewDraw;

static void observe_draw(const ViewDraw *d);

typedef struct {
    const char *name;
    const ViewProvider *provider;
    int at_scene;
    void (*start)(void);
    void (*collect)(uint64_t completed);
    void (*join)(void);
    const char *(*status)(void);
    int (*ready)(void);
    void (*hint)(VkExtent2D output);
} ProviderEntry;

static const ProviderEntry providers[] = {
    {"copy", &vk_view_copy, 0},
    {"dlss", &vk_view_dlss, 1, vk_dlss_start, vk_dlss_collect, vk_dlss_join, vk_dlss_status, vk_dlss_ready,
     vk_dlss_output_hint},
    {"fsr", &vk_view_fsr, 1, vk_fsr_start, vk_fsr_collect, vk_fsr_join, vk_fsr_status, vk_fsr_ready},
    {"xess", &vk_view_xess, 1, vk_xess_start, vk_xess_collect, vk_xess_join, vk_xess_status, vk_xess_ready},
};
static const ProviderEntry *entry;
static const ViewProvider *selected;
static int enabled, at_scene, keep_context, try_prepare;
static unsigned missing, observed_missing;
static uint64_t evaluations, last_size;
static int evaluated_frame;
static int supplied;
static ViewCounts counts;
static ViewRefusal refusal;
static enum { EMPTY, SCENE, POST, COMPOSITE } phase;
static ViewInput scene;
static ViewSurface post, composite;
static ViewSession session;
static ViewInput completed[VK_VIEW_LIMIT];
static unsigned nviews;
static ViewDraw insets[VK_VIEW_LIMIT];
static unsigned ninsets;
static ViewRefusal suffix;   // keep observing the window after a HUD draw or a read

int vk_view_observing(void) { return enabled; }
int vk_view_at_scene(void) { return enabled && at_scene; }

void vk_view_start(const char *setting) {
    __atomic_store_n(&entry, NULL, __ATOMIC_RELEASE);
    selected = NULL;
    at_scene = 0;
    for (unsigned i = 0; i < sizeof providers / sizeof *providers; i++) {
        if (strcmp(setting, providers[i].name)) continue;
        __atomic_store_n(&entry, &providers[i], __ATOMIC_RELEASE);
        selected = entry->provider;
        at_scene = providers[i].at_scene;
        if (providers[i].start) providers[i].start();
        break;
    }
    enabled = selected != NULL;
    keep_context = at_scene && cfg_bool("vk-prewarm") && !strcmp(cfg_str("scene-scale"), "100");
    try_prepare = keep_context && (entry->hint || selected->prepare);
    missing = observed_missing = 0;
    __atomic_store_n(&evaluations, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&last_size, 0, __ATOMIC_RELEASE);
    session = (ViewSession){0};
    supplied = evaluated_frame = 0;
    if (!enabled && strcmp(setting, "game") && strcmp(setting, "off")) rt_log("vk: unknown upscaler '%s', using game", setting);
    counts = (ViewCounts){0};
    phase = EMPTY, refusal = suffix = VIEW_OK, nviews = ninsets = 0;
}

void vk_view_refuse(ViewRefusal reason) {
    if (enabled && !refusal) refusal = reason;
}

// Restrict this first recogniser to a single integral viewport within the active scissor.
void vk_view_record_draw(const VkRec *r, const VkGfxKey *key, const VkPipe *pipe) {
    if (refusal) return;
    const VkViewport *v = &r->recorded_viewports[0];
    const VkRect2D *sc = &r->recorded_scissors[0];
    float y = v->height < 0 ? v->y + v->height : v->y;
    float height = v->height < 0 ? -v->height : v->height;
    if (r->nvp != 1 || r->layers != 1 || pipe->stage[2] || pipe->stage[3] || pipe->stage[4] ||
        !(v->x >= 0 && y >= 0 && v->width > 0 && height > 0 &&
          (double)v->x + v->width <= r->width && (double)y + height <= r->height) ||
        v->x >= 2147483648.f || y >= 2147483648.f)
        return vk_view_refuse(VIEW_ATTACHMENT);
    VkRect2D rect = {{(int32_t)v->x, (int32_t)y}, {(uint32_t)v->width, (uint32_t)height}};
    if ((float)rect.offset.x != v->x || (float)rect.offset.y != y || (float)rect.extent.width != v->width ||
        (float)rect.extent.height != height || sc->offset.x > rect.offset.x || sc->offset.y > rect.offset.y ||
        (int64_t)sc->offset.x + sc->extent.width < (int64_t)rect.offset.x + rect.extent.width ||
        (int64_t)sc->offset.y + sc->extent.height < (int64_t)rect.offset.y + rect.extent.height)
        return vk_view_refuse(VIEW_ATTACHMENT);
    for (int i = 1; i < g_st.nrt; i++)
        if (g_st.rt[i]) return vk_view_refuse(VIEW_ATTACHMENT);
    ViewDraw d = {.target = vk_view_surface(r->color[0], rect), .depth = vk_view_surface(r->depth, rect),
                  .sampled = vk_view_surface(r->view_sample, (VkRect2D){0}),
                  .compare = vk_state_compare((int)vk_state_field(VKS_DS_DEPTH_FUNC, g_st.ds)),
                  .near_depth = v->minDepth, .far_depth = v->maxDepth, .minus_one = key->depth_minus_one,
                  .depth_write = vk_state_field(VKS_DS_DEPTH_TEST, g_st.ds) && vk_state_field(VKS_DS_DEPTH_WRITE, g_st.ds),
                  .composite = pipe->stage[1] && pipe->stage[1]->game_composite};
    if ((r->view_sample && !d.sampled.image) ||
        (g_st.nrt && g_st.rt[0] && (!d.target.image || (key->channel_mask & 15) != 15 || !pipe->stage[1] ||
                                    (pipe->stage[1]->outputs_mask & 15) != 15)) ||
        (g_st.zt && (!d.depth.image || !r->depth->depth)) || g_st.discard ||
        vk_state_field(VKS_DS_STENCIL_TEST, g_st.ds))
        return vk_view_refuse(VIEW_ATTACHMENT);
    observe_draw(&d);
}

static int subresource(const ViewSurface *a, const ViewSurface *b) {
    return a->image && a->image == b->image && a->mip == b->mip && a->layer == b->layer;
}

static int same_rect(VkRect2D a, VkRect2D b) {
    return a.offset.x == b.offset.x && a.offset.y == b.offset.y &&
           a.extent.width == b.extent.width && a.extent.height == b.extent.height;
}

static int contains(VkRect2D a, VkRect2D b) {
    return b.offset.x >= a.offset.x && b.offset.y >= a.offset.y &&
           (int64_t)b.offset.x + b.extent.width <= (int64_t)a.offset.x + a.extent.width &&
           (int64_t)b.offset.y + b.extent.height <= (int64_t)a.offset.y + a.extent.height;
}

static int overlaps(VkRect2D a, VkRect2D b) {
    return (int64_t)a.offset.x + a.extent.width > b.offset.x && (int64_t)b.offset.x + b.extent.width > a.offset.x &&
           (int64_t)a.offset.y + a.extent.height > b.offset.y && (int64_t)b.offset.y + b.extent.height > a.offset.y;
}

static void note_inset(const ViewDraw *d) {
    for (unsigned i = 0; i < ninsets; i++)
        if (subresource(&insets[i].depth, &d->depth) && same_rect(insets[i].target.rect, d->target.rect)) return;
    if (ninsets == VK_VIEW_LIMIT) return vk_view_refuse(VIEW_SEQUENCE);
    insets[ninsets++] = *d;
}

static void after_composite(const ViewDraw *d) {
    if (subresource(&d->sampled, &composite)) {
        if (!suffix) suffix = VIEW_WINDOW_READ;
    } else if (subresource(&d->target, &composite) && !d->composite) {
        if (!suffix) suffix = VIEW_LATER_WRITE;
        if (d->depth.image && d->depth_write) {
            for (unsigned i = 0; i < nviews; i++)
                if (contains(completed[i].color.rect, d->target.rect) && !same_rect(completed[i].color.rect, d->target.rect))
                    return note_inset(d);
        }
    } else vk_view_refuse(VIEW_SEQUENCE);
}

// doc: docs/dev/reference/vk-backend.md#recognising-a-view
static void observe_draw(const ViewDraw *d) {
    if (!enabled || refusal) return;
    if (!d->target.image && d->depth.image && d->depth_write && phase == EMPTY && !subresource(&d->sampled, &d->depth)) return;
    if (!d->target.image) return vk_view_refuse(VIEW_ATTACHMENT);
    if (phase == COMPOSITE) {
        if (subresource(&d->target, &composite) || subresource(&d->sampled, &composite) || suffix) {
            after_composite(d);
            return;
        }
        phase = EMPTY;   // another scene chain; its composite must tile the same presented window
    }
    if (nviews && subresource(&d->target, &composite)) {
        if (phase != POST || !d->composite) return vk_view_refuse(VIEW_SEQUENCE);
    }
    if (d->depth_write && d->depth.image && !d->composite && !subresource(&d->target, &d->sampled) &&
        !subresource(&d->depth, &d->sampled)) {
        if (phase == SCENE && subresource(&scene.color, &d->target) && subresource(&scene.depth, &d->depth) &&
            same_rect(scene.color.rect, d->target.rect) && scene.depth_compare == d->compare &&
            scene.min_depth == d->near_depth && scene.max_depth == d->far_depth && scene.clip_minus_one == d->minus_one)
            return;
        if (phase != EMPTY) return vk_view_refuse(VIEW_SEQUENCE);
        for (unsigned i = 0; i < nviews; i++)
            if (subresource(&completed[i].depth, &d->depth) && overlaps(completed[i].depth.rect, d->depth.rect))
                return vk_view_refuse(VIEW_ATTACHMENT);
        scene = (ViewInput){.color = d->target, .depth = d->depth, .depth_compare = d->compare,
                            .min_depth = d->near_depth, .max_depth = d->far_depth, .clip_minus_one = d->minus_one};
        phase = SCENE;
        return;
    }
    if (d->depth.image || !d->sampled.image || subresource(&d->sampled, &d->target))
        return vk_view_refuse(VIEW_ATTACHMENT);
    if (phase == SCENE && !d->composite && subresource(&scene.color, &d->sampled) &&
        same_rect(scene.color.rect, d->target.rect)) {
        // The observed writer has a depth attachment but no verified temporal producer yet.
        if (at_scene && !supplied) observed_missing |= vk_view_missing(selected, &scene);
        post = d->target;
        phase = POST;
    } else if (phase == POST && d->composite && subresource(&post, &d->sampled) &&
               post.rect.extent.width == d->target.rect.extent.width &&
               post.rect.extent.height == d->target.rect.extent.height) {
        if (nviews == VK_VIEW_LIMIT || (nviews && !subresource(&composite, &d->target)))
            return vk_view_refuse(VIEW_SEQUENCE);
        composite = d->target;
        scene.domain = VIEW_AFTER_TONE_MAP;
        scene.color = composite;
        completed[nviews++] = scene;
        phase = COMPOSITE;
    } else vk_view_refuse(VIEW_SEQUENCE);
}

static ViewRefusal prepare_output(ViewSurface window, ViewSurface dst) {
    if (phase != COMPOSITE || !nviews) return VIEW_SEQUENCE;
    if (!subresource(&window, &composite)) return VIEW_CROP;
    counts.scene += nviews;
    counts.inset += ninsets;
    if (suffix) return suffix;
    uint64_t covered = 0;
    for (unsigned i = 0; i < nviews; i++) {
        ViewInput *v = &completed[i];
        VkRect2D rect = v->color.rect;
        if (!contains(window.rect, rect)) return VIEW_CROP;
        for (unsigned j = 0; j < i; j++)
            if (overlaps(completed[j].color.rect, rect)) return VIEW_CROP;
        covered += (uint64_t)rect.extent.width * rect.extent.height;
        v->color = window;
        v->color.rect = rect;
        v->output = dst;
        v->output.rect = (VkRect2D){{rect.offset.x - window.rect.offset.x, rect.offset.y - window.rect.offset.y},
                                    rect.extent};
        if (!vk_view_supported(selected, v)) return VIEW_FORMAT;
    }
    return covered == (uint64_t)window.rect.extent.width * window.rect.extent.height ? VIEW_OK : VIEW_CROP;
}

// doc: docs/dev/reference/vk-backend.md#temporal-inputs
VkFormat vk_view_scene_format(void) {
    return at_scene && selected->output_format ? selected->output_format() : VK_FORMAT_R16G16B16A16_SFLOAT;
}

int vk_view_scene_size(VkExtent2D output, VkExtent2D *render) {
    return at_scene && selected->render_size && selected->render_size(output, render);
}

// The producer submits a complete scene before its next reader and consumes output only on success.
// doc: docs/dev/reference/vk-backend.md#temporal-inputs
int vk_view_scene(VkCommandBuffer cb, const ViewInput *v) {
    if (!at_scene) return 0;
    supplied = 1;
    try_prepare = 0;
    missing |= vk_view_missing(selected, v);
    if (keep_context) session.completed = vk_sync_completed();
    if (!vk_view_evaluate(&session, selected, cb, v)) return 0;
    __atomic_add_fetch(&evaluations, 1, __ATOMIC_RELEASE);
    // A single snapshot for the menu and monitor. All supported extents, including 8K, fit in 16 bits.
    VkExtent2D r = v->color.rect.extent, o = v->output.rect.extent;
    uint64_t size = (uint64_t)r.width << 48 | (uint64_t)r.height << 32 | (uint64_t)o.width << 16 | o.height;
    __atomic_store_n(&last_size, size, __ATOMIC_RELEASE);
    evaluated_frame = 1;
    return 1;
}

// doc: docs/dev/reference/vk-backend.md#the-upscaler-row
int vk_view_last_size(const char *name, VkExtent2D *render, VkExtent2D *output) {
    const ProviderEntry *e = __atomic_load_n(&entry, __ATOMIC_ACQUIRE);
    uint64_t size = __atomic_load_n(&last_size, __ATOMIC_ACQUIRE);
    if (!e || strcmp(e->name, name) || !size) return 0;
    *render = (VkExtent2D){(uint16_t)(size >> 48), (uint16_t)(size >> 32)};
    *output = (VkExtent2D){(uint16_t)(size >> 16), (uint16_t)size};
    return 1;
}

int vk_view_present(VkCommandBuffer cb, uint64_t submission, ViewSurface window, ViewSurface dst) {
    if (!enabled) return 0;
    if (at_scene) {
        if (keep_context && window.rect.extent.width) session.window = window.rect.extent;
        if (try_prepare && window.rect.extent.width && window.rect.extent.height && (entry->hint || entry->ready())) {
            try_prepare = 0;
            if (entry->hint) entry->hint(window.rect.extent);
            else if (vk_view_prepare(&session, selected, window.rect.extent))
                rt_log("%s: preparing first scene for %ux%u", entry->name, window.rect.extent.width, window.rect.extent.height);
        }
        if (!evaluated_frame) __atomic_store_n(&last_size, 0, __ATOMIC_RELEASE);
        evaluated_frame = 0;
        session.held = vk_scene_history_held();
        vk_view_end_frame(&session);
        if (entry->collect) entry->collect(vk_sync_completed());
        phase = EMPTY, refusal = suffix = VIEW_OK, nviews = ninsets = 0;
        return 0;
    }
    if (!refusal) refusal = prepare_output(window, dst);
    int copied = refusal == VIEW_OK;
    if (copied) {
        for (unsigned i = 0; i < nviews; i++) {
            completed[i].submission = submission;
            // Copy has no fallible work after prepare_output validated every region.
            if (!vk_view_evaluate(&session, selected, cb, &completed[i])) rt_fatal("vk views: invalid copy plan");
            counts.copies++;
        }
    } else counts.untouched[refusal]++;
    vk_view_end_frame(&session);
    phase = EMPTY, refusal = suffix = VIEW_OK, nviews = ninsets = 0;
    return copied;
}

ViewCounts vk_view_counts(void) { return counts; }

void vk_view_stop(void) {
    if (!enabled) return;
    if (at_scene) {
        if (entry->join) entry->join();
        const char *status = entry->status ? entry->status() : "ready";
        if (!supplied) missing = observed_missing ? observed_missing : vk_view_missing(selected, &(ViewInput){0});
        if (entry->ready() && !evaluations &&
            (missing & (VIEW_NEEDS_MOTION | VIEW_NEEDS_JITTER)) == (VIEW_NEEDS_MOTION | VIEW_NEEDS_JITTER))
            rt_log("%s: %s, no supported 3D scene with motion and jitter", entry->name, status);
        else rt_log("%s: %s, evaluated %llu views", entry->name, status, (unsigned long long)evaluations);
        if (session.reused)
            rt_log("%s: reused the full-size context %llu times with a reset", entry->name,
                   (unsigned long long)session.reused);
        if (session.pending)
            rt_log("%s: %llu views kept original during camera initialisation", entry->name,
                   (unsigned long long)session.pending);
        if (entry->ready()) {
            static const char *const fields[] = {"motion-vector image", "jitter in pixels", "depth convention",
                "exposure or auto-exposure", "camera identity", "cut/reset flag", "accepted colour domain", "storage output",
                "sampled scene colour", "sampled depth", "motion-vector scale", "motion-vector convention", "pre-exposure",
                "camera projection and world scale", "frame interval (ms)", "whole per-view images"};
            for (unsigned i = 0; i < sizeof fields / sizeof *fields; i++)
                if (missing & (1u << i)) rt_log("%s: missing %s", entry->name, fields[i]);
        }
        vk_view_close(&session);
        __atomic_store_n(&last_size, 0, __ATOMIC_RELEASE);
        at_scene = enabled = 0;
        selected = NULL;
        return;
    }
    static const char *const reasons[] = {"ok", "attachment", "sequence", "later-window-write", "window-reader",
                                          "present-crop", "transfer-or-dispatch", "retired-image", "copy-format"};
    uint64_t untouched = 0;
    for (int i = 1; i < VIEW_REASON_COUNT; i++) untouched += counts.untouched[i];
    rt_log("vk views: scene composite %llu, late inset %llu, copies %llu, untouched frames %llu, provider GPU bytes 0",
           (unsigned long long)counts.scene, (unsigned long long)counts.inset, (unsigned long long)counts.copies,
           (unsigned long long)untouched);
    for (int i = 1; i < VIEW_REASON_COUNT; i++)
        if (counts.untouched[i]) rt_log("vk views: untouched %s %llu", reasons[i], (unsigned long long)counts.untouched[i]);
    vk_view_close(&session);
    enabled = 0;
}
