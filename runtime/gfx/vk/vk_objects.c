// Re-evaluate visible, moving solids at equal depth with the previous view's position banks. Queue each
// batch for the end of its source pass so guest buffers and job-local descriptors still have their original values.
// doc: docs/dev/reference/vk-backend.md#object-history
#include <stdlib.h>
#include <string.h>
#include "temporal/object_history.h"
#include "vk_motion.h"
#include "vk_objects.h"
#include "vk_post.h"
#include "vk_retire.h"
#include "vk_scene.h"
#include "vk_scale.h"
#include "vk_view_pass.h"

enum { MAX_SOLIDS = 1536, ORDINALS = 4096, BANK_LIMIT = 65536 };
typedef struct {
    const VkMotionProgram *variant;
    VkDescriptorSet set;
    VkRecordedVertices vertices;
    uint32_t slots;
    VkBuffer index;
    VkDeviceSize offset;
    VkIndexType type;
    VkViewport vp;
    VkRect2D sc;
    VkRecordedRaster raster;
    Draw draw;
} Solid;

static struct {
    ObjectHistory *history;
    int waiting;
    uint64_t pending;
    uint64_t pipelines, viewports, scissors, pushes, vertex_calls, vertex_runs;
    uint64_t frame, eligible, paired, moving, submitted, batches, unsupported, refused;
    size_t peak, peak_objects, budget;
    int open;
    VkPostImage pixels;
    VkExtent2D extent;
    uint64_t last_job;
    int valid;
    struct { ObjectKey key; unsigned count; } ordinal[ORDINALS];
    VkWriteDescriptorSet bindings[VK_STAGE_BINDINGS];
    const VkPipe *bound;
    Solid batch[MAX_SOLIDS];
    unsigned queued;
} objects;

static const VkWriteDescriptorSet *source(unsigned binding) {
    return &objects.bindings[binding];
}

// The pointed-to descriptors belong to the current draw. Copy the writes before the push-descriptor
// differential compacts them. The descriptor set made in vk_objects_draw is then independent of the next draw.
void vk_objects_bind(const VkPipe *p, const VkWriteDescriptorSet *bindings, unsigned count) {
    objects.bound = NULL;
    const VkShader *vs = p->stage[0];
    if ((!vk_view_at_scene() && !vk_scene_debug()) || !vs || vs->nbind < 1 || vs->nbind > VK_STAGE_BINDINGS ||
        (unsigned)vs->nbind > count || !vk_state_field(VKS_DS_DEPTH_WRITE, g_st.ds)) return;
    for (int i = 0; i < vs->nbind; i++) {
        unsigned id = bindings[i].dstBinding;
        if (id >= VK_STAGE_BINDINGS || id != vs->bind[i].binding) return;
        objects.bindings[id] = bindings[i];
    }
    objects.bound = p;
}

static uint64_t mix(uint64_t x, uint64_t y) { return (x ^ y) * UINT64_C(1099511628211); }

static int identify(const VkGfxKey *k, const Draw *d, uint32_t streams, ObjectKey *key) {
    uint64_t pass = k->depth_fmt;
    for (int i = 0; i < 8; i++) pass = mix(pass, k->color_fmt[i]);
    pass = mix(pass, ((uint64_t)d->first << 32) | (uint32_t)d->base_vertex);
    *key = (ObjectKey){.streams = streams, .program = g_st.program, .index = d->index_addr,
        .family = mix(pass, d->base_instance), .count = d->count, .instances = d->instances, .mode = d->mode};
    uint64_t h = mix(key->index, key->program);
    for (int i = 0; i < 16; i++)
        if ((key->streams >> i) & 1) {
            key->vertex[i] = g_st.vb[i].addr;
            h = mix(h, key->vertex[i]);
        }
    unsigned slot = (unsigned)(h ^ (h >> 17)) % ORDINALS;
    for (unsigned n = 0; n < ORDINALS; n++, slot = (slot + 1) % ORDINALS) {
        if (!objects.ordinal[slot].count) objects.ordinal[slot].key = *key;
        else if (memcmp(key, &objects.ordinal[slot].key, sizeof *key)) continue;
        key->ordinal = objects.ordinal[slot].count++;
        return 1;
    }
    return 0;
}

typedef struct { uint32_t first, end; const uint8_t *previous; } Interval;

// doc: docs/dev/reference/vk-backend.md#object-history
static int snapshot(const VkMotionProgram *v, const ObjectKey *key, Interval ranges[32]) {
    static uint8_t scratch[BANK_LIMIT];
    unsigned banks = v->banks;
    const VkPositionFacts *f = &v->facts;
    while (banks) {
        unsigned b = (unsigned)__builtin_ctz(banks);
        banks &= banks - 1;
        VkRange r = g_st.ubo[0][b - 3];
        int whole = (f->whole >> b) & 1;
        uint64_t lo = whole ? 0 : f->first[b], hi = whole ? r.size : f->end[b];
        if (hi > BANK_LIMIT || hi > r.size || lo >= hi) return 0;
        size_t n = (size_t)(hi - lo);
        const uint8_t *bytes = vk_scene_bank(b, (uint32_t)lo, scratch, &n);
        if (n != hi - lo ||
            object_history_put(objects.history, key, b, (uint32_t)lo, bytes, n) != OH_MATCH) return 0;
        ranges[b] = (Interval){(uint32_t)lo, (uint32_t)hi};
    }
    bool changed = false;
    banks = v->banks;
    while (banks) {
        unsigned b = (unsigned)__builtin_ctz(banks);
        banks &= banks - 1;
        Interval *s = &ranges[b];
        // Camera motion alone is reconstructed from depth. Compare object banks only until one moves.
        s->previous = object_history_previous(objects.history, key, b, b != 5 && !changed ? &changed : NULL);
        if (!s->previous) return 0;
    }
    objects.paired++;
    return changed;
}

static VkDescriptorSet descriptors(VkRec *r, const VkMotionProgram *v, const Interval ranges[32]) {
    VkDescriptorSet set = vk_job_descriptor_set(r->job, v->bindings);
    VkWriteDescriptorSet writes[2 * VK_STAGE_BINDINGS];
    VkDescriptorBufferInfo buffers[32] = {0};
    const VkShader *vs = v->vs;
    unsigned n = 0;
    for (int i = 0; i < vs->nbind; i++) {
        writes[n] = *source(vs->bind[i].binding);
        writes[n++].dstSet = set;
    }
    VkDeviceSize alignment = g_vk.props.limits.minUniformBufferOffsetAlignment;
    if (alignment < g_vk.props.limits.minStorageBufferOffsetAlignment)
        alignment = g_vk.props.limits.minStorageBufferOffsetAlignment;
    for (unsigned i = 0; i < v->count; i++) {
        const VkPreviousBinding *b = &v->previous[i];
        const Interval *s = &ranges[b->bank];
        VkDescriptorBufferInfo *info = &buffers[b->bank];
        if (!info->buffer) {
            info->range = (s->end + 15u) & ~15u;
            uint8_t *dst = vk_arena_get(r->job->arena, info->range, alignment, &info->buffer, &info->offset);
            memset(dst, 0, (size_t)info->range);
            memcpy(dst + s->first, s->previous, s->end - s->first);
        }
        writes[n] = *source(b->source_binding);
        writes[n].dstSet = set;
        writes[n].dstBinding = b->binding;
        writes[n++].pBufferInfo = info;
    }
    vkUpdateDescriptorSets(g_vk.dev, n, writes, 0, NULL);
    return set;
}

void vk_objects_draw(VkRec *r, VkPipe *p, const VkGfxKey *k, const Draw *d) {
    const SceneFrame *f = vk_scene_frame();
    if (p != objects.bound || f->phase != SCENE_OPEN || !f->render.width || !r->depth ||
        r->depth->image != f->depth.image || !vk_state_field(VKS_DS_DEPTH_TEST, g_st.ds) ||
        !vk_state_field(VKS_DS_DEPTH_WRITE, g_st.ds) || p->stage[2] || p->stage[3] || p->stage[4] ||
        d->ind || !d->count || k->vp_fix || k->samples > 1 || !r->nvp || r->layers != 1 ||
        g_st.discard || (p->stage[1] && p->stage[1]->writes_depth)) return;
    if (!objects.history) objects.history = object_history_create(OBJECT_HISTORY_BYTES);
    if (!objects.history) return;
    if (!objects.open) {
        objects.open = object_history_begin_frame(objects.history, objects.frame, !f->jittered);
        if (!objects.open) return;
        memset(objects.ordinal, 0, sizeof objects.ordinal);
    }
    objects.eligible++;
    const VkMotionProgram *v = vk_motion_for_draw(p, k, &objects.waiting);
    if (!v || !v->banks) return;
    ObjectKey key;
    Interval ranges[32];
    if (!identify(k, d, p->streams, &key) || !snapshot(v, &key, ranges) || !f->jittered) return;
    objects.moving++;
    if (objects.queued == MAX_SOLIDS) {
        objects.unsupported++;
        return;
    }
    Solid *solid = &objects.batch[objects.queued++];
    solid->variant = v;
    solid->set = descriptors(r, v, ranges);
    solid->vertices = r->vertices;
    solid->slots = key.streams;
    uint32_t def = vk_state_default_binding(key.streams, g_vk.caps.limits.maxVertexInputBindings);
    if (def < g_vk.caps.limits.maxVertexInputBindings) solid->slots |= 1u << def;
    solid->index = r->index_buffer, solid->type = r->index_type, solid->offset = r->index_offset;
    solid->vp = r->recorded_viewports[0], solid->sc = r->recorded_scissors[0];
    solid->raster = r->recorded_raster;
    solid->draw = *d;
}

static void release_pixels(void) {
    vk_retire_image(&objects.pixels, objects.last_job);   // destroyed once that job completed (vk_retire.c)
    objects.extent = (VkExtent2D){0};
    objects.last_job = 0;
    objects.valid = 0;
}

VkImageView vk_objects_vectors(VkRec *r, VkExtent2D extent, int *ready) {
    if (memcmp(&objects.extent, &extent, sizeof extent)) {
        if (objects.last_job && objects.last_job == r->job->seq) return VK_NULL_HANDLE;
        release_pixels();
        if (!vk_post_make(&objects.pixels, extent.width, extent.height, VK_FORMAT_R32G32_UINT,
                          VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)) {
            release_pixels();
            vk_exec_once("object vectors", "vk motion: cannot allocate the object vector target");
            return VK_NULL_HANDLE;
        }
        objects.extent = extent;
        vk_post_start(r->cb, objects.pixels.img, VK_IMAGE_ASPECT_COLOR_BIT);
    }
    objects.last_job = r->job->seq;
    *ready = objects.valid;
    return objects.pixels.view;
}

// Every variant uses dynamic viewport, scissor and vertex strides. No other commands can change them
// between solids. Start each batch with no inherited state and refresh the push on every layout change.
// doc: docs/dev/reference/vk-backend.md#previous-position-vertex-variant
static void record(VkRec *r, const Solid *s, const Solid *last) {
    const Draw *d = &s->draw;
    const VkMotionProgram *v = s->variant;
    const VkViewport *vp = &s->vp;
    VkCommandBuffer cb = r->cb;
    int pipeline = !last || last->variant != v;
    int viewport = !last || memcmp(&last->vp, vp, sizeof *vp);
    if (pipeline) {
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, v->pipeline);
        objects.pipelines++;
    }
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, v->layout, 0, 1, &s->set, 0, NULL);
    if (viewport) {
        vkCmdSetViewportWithCount(cb, 1, vp);
        objects.viewports++;
    }
    if (!last || memcmp(&last->sc, &s->sc, sizeof s->sc)) {
        vkCmdSetScissorWithCount(cb, 1, &s->sc);
        objects.scissors++;
    }
    if (pipeline || viewport) {
        float push[] = {vp->width * .5f, vp->height * .5f, vp->x + vp->width * .5f, vp->y + vp->height * .5f};
        vkCmdPushConstants(cb, v->layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof push, push);
        objects.pushes++;
    }
    vk_exec_raster(r, s->raster);
    objects.vertex_runs += (unsigned)__builtin_popcount(s->slots & ~(s->slots << 1));
    vk_exec_vertex_slots(r, vk_exec_restore_slots(&r->vertices, &s->vertices, s->slots));
    uint32_t instances = d->instances ? d->instances : 1;
    if (d->indexed) {
        vk_exec_bind_index(r, s->index, s->offset, s->type);
        vkCmdDrawIndexed(cb, d->count, instances, d->first, d->base_vertex, d->base_instance);
    } else vkCmdDraw(cb, d->count, instances, d->first, d->base_instance);
}

// doc: docs/dev/reference/vk-backend.md#previous-position-vertex-variant
void vk_objects_flush(VkRec *r) {
    unsigned n = objects.queued;
    if (!n) return;
    objects.queued = 0;
    const SceneFrame *f = vk_scene_frame();
    int ready;
    VkExtent2D extent = f->scaled ? f->render : f->depth.extent;
    VkImageView view = vk_objects_vectors(r, extent, &ready);
    if (!view || !r->depth || r->depth->image != f->depth.image) {
        objects.refused += n;
        return;
    }
    VkRenderingAttachmentInfo color = {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = view,
        .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = ready ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR,
        .storeOp = VK_ATTACHMENT_STORE_OP_STORE, .clearValue.color.uint32 = {0, UINT32_MAX}};
    VkRenderingAttachmentInfo depth = {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = vk_scale_depth(r->depth->view),
        .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
    VkRenderingInfo info = {.sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = f->depth.rect, .layerCount = 1,
        .colorAttachmentCount = 1, .pColorAttachments = &color, .pDepthAttachment = &depth,
        .pStencilAttachment = r->depth->stencil ? &depth : NULL};
    if (f->scaled) info.renderArea.extent = extent;
    VkCommandBuffer cb = r->cb;
    vkCmdBeginRendering(cb, &info);
    vkCmdSetDepthTestEnable(cb, VK_TRUE);
    vkCmdSetDepthWriteEnable(cb, VK_FALSE);
    vkCmdSetDepthCompareOp(cb, VK_COMPARE_OP_EQUAL);
    vkCmdSetDepthBoundsTestEnable(cb, VK_FALSE);
    vkCmdSetStencilTestEnable(cb, VK_FALSE);
    uint64_t requests = r->vertices.requests, calls = r->vertices.calls;
    memset(r->vertices.buffer, 0, sizeof r->vertices.buffer);
    for (unsigned i = 0; i < n; i++) record(r, &objects.batch[i], i ? &objects.batch[i - 1] : NULL);
    objects.vertex_calls += r->vertices.calls - calls;
    r->vertices.requests = requests, r->vertices.calls = calls;
    vkCmdEndRendering(cb);
    vk_exec_barrier(cb);
    vk_exec_invalidate_graphics(r);
    objects.valid = 1;
    objects.submitted += n;
    objects.batches++;
}

int vk_objects_waiting(void) { return objects.waiting; }

void vk_objects_present(void) {
    if (objects.waiting) objects.pending++;
    objects.waiting = 0;
    if (objects.open) {
        ObjectHistoryStats stats = object_history_stats(objects.history);
        if (objects.peak < stats.bytes) objects.peak = stats.bytes;
        if (objects.peak_objects < stats.objects) objects.peak_objects = stats.objects;
        objects.budget += stats.refused_budget;
        object_history_end_frame(objects.history);
    }
    objects.open = objects.valid = 0;
    objects.bound = NULL;
    objects.frame++;
}

void vk_objects_stop(void) {
    if (objects.history) {
        rt_log("vk motion: %llu solids, %llu paired, %llu moving, %llu drawn in %llu batches, %llu unavailable, "
               "%llu dropped, %zu peak bytes, %zu peak objects, %zu over budget", (unsigned long long)objects.eligible,
               (unsigned long long)objects.paired, (unsigned long long)objects.moving,
               (unsigned long long)objects.submitted, (unsigned long long)objects.batches,
               (unsigned long long)objects.unsupported, (unsigned long long)objects.refused, objects.peak,
               objects.peak_objects, objects.budget);
        if (objects.pending) rt_log("vk motion: %llu frames with a pending variant", (unsigned long long)objects.pending);
        rt_log("vk motion: %llu pipeline binds, %llu viewports, %llu scissors, %llu pushes, "
               "%llu vertex binds for %llu original runs", (unsigned long long)objects.pipelines,
               (unsigned long long)objects.viewports, (unsigned long long)objects.scissors,
               (unsigned long long)objects.pushes, (unsigned long long)objects.vertex_calls,
               (unsigned long long)objects.vertex_runs);
        object_history_destroy(objects.history);
    }
    if (objects.pixels.img) release_pixels();
    memset(&objects, 0, sizeof objects);
}
