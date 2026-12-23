// Thin, distant markings can fall between every pixel centre, even with all temporal effects off.
// Sample the two known kinds of geometry here, before lighting. Only the replay thread uses the snapshots.
// doc: docs/dev/reference/vk-backend.md#court-lines
#include <math.h>
#include <string.h>

#include "nvn/nvn.h"
#include "vk_court.h"
#include "vk_objects.h"

// Only these combinations in the shipped pipeline list. Exclude the RGB-only variants themselves. The game's depth is
// D24S8; a device without it holds it as D32F_S8 (vk_format_device, the capability table's d24s8 row), and the key
// carries the device's format.
int vk_court_program(const VkGfxKey *k, const VkShader *vs, const VkShader *fs) {
    static const uint32_t colors[8] = {VK_FORMAT_R8G8B8A8_SRGB, VK_FORMAT_R8G8B8A8_SNORM,
                                       VK_FORMAT_B10G11R11_UFLOAT_PACK32, VK_FORMAT_R8G8B8A8_UNORM};
    int substituted;
    VkFormat depth = vk_format_device(VK_FORMAT_D24_UNORM_S8_UINT, &substituted);
    if (!vs || !fs || k->shader[2] || k->shader[3] || k->shader[4] || fs->writes_depth || k->vp_fix ||
        k->samples != 1 || k->sample_mask != 1 || k->topology_class != VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST ||
        k->polygon_mode != NVN_POLYGON_MODE_FILL || k->blend_enable || k->logic_op != NVN_LOGIC_OP_COPY ||
        k->channel_mask != UINT32_MAX || k->a2c || k->color_int || k->depth_fmt != (uint32_t)depth ||
        k->stencil_fmt != k->depth_fmt || memcmp(k->color_fmt, colors, sizeof colors)) return 0;
    if (!strcmp(vs->key, "c56e6fdc940a2bee77ec92224883ad63c8db4a3a51d38e801fdba493e08a47fa")) {
        if (!strcmp(fs->key, "c3c90137250b3ba5092525b3e8f4d38c16e5d7adf771835c9bf6197f7cdc1dcb")) return COURT_STRIPE;
        if (!strcmp(fs->key, "8386419e0da0f4ec0b5635789e3b45bccac1c0a2f897be7e9d6e0090633fdcfe")) return COURT_TURF;
    }
    if (!strcmp(vs->key, "6c440039deeb6015b8428e5e5f9cccf8edcff7830dddb6a4298d1c5fce99a131") &&
        !strcmp(fs->key, "7565fbf7889ce9cdca677b3b75e0db625458c1244ebc96192d9e4e8b0136272f")) return COURT_PAINT;
    return 0;
}

int vk_court_mesh(int material, const Draw *d, const VkRecordedDepth *z) {
    if (!d->indexed || d->ind || d->mode != NVN_DRAW_PRIMITIVE_TRIANGLES || d->first || d->base_vertex ||
        d->base_instance || z->bounds_test || !vk_state_field(VKS_DS_DEPTH_TEST, z->ds) ||
        !vk_state_field(VKS_DS_DEPTH_WRITE, z->ds) ||
        vk_state_compare((int)vk_state_field(VKS_DS_DEPTH_FUNC, z->ds)) != VK_COMPARE_OP_LESS) return 0;
    return (material == COURT_STRIPE && d->count == 330 && d->instances == 4) ||
           (material == COURT_TURF && d->count == 396 && d->instances == 4) ||
           (material == COURT_PAINT && d->count == 378 && d->instances == 1);
}

// Both vertex programs read the same row-major 3x4 model transform at the start of c6. The
// player's court stays at the horizontal origin, independent of camera cuts, projection and AA.
int vk_court_neighbour(float xz[2]) {
    float m[12];
    uint8_t scratch[sizeof m];
    size_t n = sizeof m;
    const uint8_t *src = vk_scene_bank(6, 0, scratch, &n);
    if (!src || n != sizeof m) return 0;
    memcpy(m, src, sizeof m);
    if (!isfinite(m[3]) || !isfinite(m[11]) || (m[3] == 0 && m[11] == 0)) return 0;
    xz[0] = m[3], xz[1] = m[11];
    return 1;
}

// One centred, symmetric permutation of each axis. Keep fractional offsets in physical render pixels,
// relative to the existing viewport (including any camera jitter), irrespective of the sign of height.
VkViewport vk_court_sample(VkViewport vp, int sample, int paint) {
    const int half = COURT_SAMPLES / 2;
    const float step = (paint ? 0.8f : 1.2f) / COURT_SAMPLES;
    vp.x += (float)((sample * (paint ? 5 : 4) + half) % COURT_SAMPLES - half) * step;
    vp.y += (float)((sample + half) % COURT_SAMPLES - half) * step;
    return vp;
}

static int usable(const VkRec *r, const VkPipe *p, const Draw *d) {
    if (!r->rendering || r->layers != 1 || !r->depth || !r->color[0] || p->push || !r->nvp ||
        !r->scissor_count || r->recorded_raster.discard || !vk_court_mesh(p->court, d, &r->recorded_depth)) return 0;
    const VkViewport *v = r->vp;
    const VkPhysicalDeviceLimits *l = &g_vk.caps.limits;
    VkVpLimits inset = {(float)l->maxViewportDimensions[0], (float)l->maxViewportDimensions[1],
                        l->viewportBoundsRange[0] + 1, l->viewportBoundsRange[1] - 1};
    return v->minDepth == 0 && v->maxDepth == 1 && vk_viewport_fits(v, &inset);
}

static VkPipeline variant(const VkPipe *p, const VkGfxKey *key, int rgb) {
    VkGfxKey k = *key;
    if (rgb) {
        const uint8_t mix[] = {NVN_BLEND_FUNC_CONSTANT_COLOR, NVN_BLEND_FUNC_ONE_MINUS_CONSTANT_COLOR,
                               NVN_BLEND_FUNC_ONE, NVN_BLEND_FUNC_ZERO, NVN_BLEND_EQUATION_ADD, NVN_BLEND_EQUATION_ADD};
        k.channel_mask = 7;
        k.blend_enable = 1;
        memcpy(k.blend[0], mix, sizeof mix);
    } else k.channel_mask &= ~7u;
    const VkPipe *v = vk_pipe_graphics(&k);
    if (v && v->pipe && v->layout == p->layout) return v->pipe;
    vk_exec_once("court pipeline", "vk court: no compatible colour pipeline, retaining original markings");
    return VK_NULL_HANDLE;
}

// The ground and the stripe can differ in height by a small fraction of one pixel's slope.
// Never let a shifted sample change the surface used for lighting, motion, masks or subsequent depth tests.
// The constant -1 is one unit of the depth format: 2^-24 for D24, and for D32F (a device without D24S8) 2^-24 too at
// depths from 0.5 to 1, where the court lies with LESS and a far clear of 1; nearer it is half that or less, and the
// slope term carries the offset.
static void begin_samples(VkRec *r, float slope) {
    VkCommandBuffer cb = r->cb;
    vkCmdSetScissorWithCount(cb, 1, r->recorded_scissors);
    vkCmdSetDepthCompareOp(cb, VK_COMPARE_OP_LESS_OR_EQUAL);
    vkCmdSetDepthWriteEnable(cb, VK_FALSE);
    vkCmdSetStencilWriteMask(cb, VK_STENCIL_FACE_FRONT_AND_BACK, 0);
    vkCmdSetDepthBiasEnable(cb, VK_TRUE);
    vkCmdSetDepthBias(cb, -1, 0, slope);
    r->have_raster_state = r->have_depth_state = 0;
    r->scissor_count = r->viewport_count = 0;
}

static void weight(VkCommandBuffer cb, float a) {
    vkCmdSetBlendConstants(cb, (float[4]){a, a, a, a});
}

static void draw(VkCommandBuffer cb, const Draw *d) {
    vkCmdDrawIndexed(cb, d->count, d->instances, d->first, d->base_vertex, d->base_instance);
}

// doc: docs/dev/reference/vk-backend.md#court-lines
int vk_court_paint(VkRec *r, const VkPipe *p, const VkGfxKey *k, const Draw *d) {
    float xz[2];
    if (!usable(r, p, d) || !vk_court_neighbour(xz)) return 0;
    VkPipeline rgb = variant(p, k, 1), center = variant(p, k, 0);
    if (!rgb || !center) return 0;
    vk_exec_once("court paint", "vk court: painted markings, %u coverage samples", COURT_SAMPLES);
    begin_samples(r, -0.75f);
    vkCmdBindPipeline(r->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, rgb);
    // Only covered samples blend. A constant weight keeps a hit independent of its order.
    // Calibrated against mean moving-line contrast, see docs/tested/courts.md.
    weight(r->cb, 0.103f);
    for (int i = 0; i < COURT_SAMPLES; i++) {
        VkViewport vp = vk_court_sample(r->vp[0], i, 1);
        vkCmdSetViewportWithCount(r->cb, 1, &vp);
        draw(r->cb, d);
    }
    vkCmdBindPipeline(r->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, center);
    r->bound_graphics = center;
    return 1;
}

typedef struct {
    const VkPipe *pipe;
    float xz[2];
    VkGfxKey key;
    VkPipeline rgb;
    VkViewport vp;
    VkRect2D scissor;
    VkRecordedVertices vertices;
    uint32_t slots;
    VkBuffer index;
    VkDeviceSize offset;
    VkIndexType type;
    Draw draw;
    VkDescriptorSet set;
    uint32_t count;
    VkWriteDescriptorSet writes[2 * VK_STAGE_BINDINGS];
    union { VkDescriptorBufferInfo buffer; VkDescriptorImageInfo image; } info[2 * VK_STAGE_BINDINGS];
} Surface;

static Surface stripe, turf;

// Copy before differential binding compacts the list. The next draw can reuse all descriptors or overwrite
// the entire source array. The two snapshots belong to the current command buffer and open render pass only.
void vk_court_bind(int material, const VkWriteDescriptorSet *writes, uint32_t count) {
    Surface *s = material == COURT_STRIPE ? &stripe : &turf;
    s->count = 0;
    if (count > 2 * VK_STAGE_BINDINGS) return;
    for (uint32_t i = 0; i < count; i++) {
        VkWriteDescriptorSet *w = &s->writes[i];
        *w = writes[i];
        if (w->descriptorCount != 1 || w->pNext || w->pTexelBufferView) return;
        if (w->pBufferInfo) {
            s->info[i].buffer = *w->pBufferInfo;
            w->pBufferInfo = &s->info[i].buffer;
        } else if (w->pImageInfo) {
            s->info[i].image = *w->pImageInfo;
            w->pImageInfo = &s->info[i].image;
        } else return;
    }
    s->count = count;
}

static int remember(Surface *s, const VkRec *r, const VkPipe *p, const VkGfxKey *k, const Draw *d) {
    if (!vk_court_neighbour(s->xz) || !p->nwrites || r->descriptor_layout != p->layout ||
        (p->push_descriptors ? s->count != p->nwrites : !r->graphics_set)) return 0;
    s->pipe = p;
    s->key = *k;
    s->draw = *d;
    s->vp = r->vp[0];
    s->scissor = r->recorded_scissors[0];
    s->set = r->graphics_set;
    s->vertices = r->vertices;
    s->slots = vk_state_used_streams(k);
    uint32_t max = g_vk.caps.limits.maxVertexInputBindings, def = vk_state_default_binding(s->slots, max);
    if (def < max) s->slots |= 1u << def;
    s->index = r->index_buffer;
    s->offset = r->index_offset;
    s->type = r->index_type;
    return 1;
}

static void surface(VkRec *r, const Surface *s) {
    vk_exec_vertex_slots(r, vk_exec_restore_slots(&r->vertices, &s->vertices, s->slots));
    vk_exec_bind_index(r, s->index, s->offset, s->type);
    vkCmdBindPipeline(r->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, s->rgb);
    if (s->pipe->push_descriptors)
        vkCmdPushDescriptorSetKHR(r->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, s->pipe->layout, 0, s->count, s->writes);
    else
        vkCmdBindDescriptorSets(r->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, s->pipe->layout, 0, 1, &s->set, 0, NULL);
    draw(r->cb, &s->draw);
}

// doc: docs/dev/reference/vk-backend.md#court-lines
void vk_court_grass(VkRec *r, const VkPipe *p, const VkGfxKey *k, const Draw *d, uint64_t number) {
    uint64_t next = r->court_next;
    r->court_next = 0;
    if (!usable(r, p, d)) return;
    if (p->court == COURT_STRIPE) {
        if (remember(&stripe, r, p, k, d)) r->court_next = number + 1;
        return;
    }
    if (!next || number != next || !remember(&turf, r, p, k, d) ||
        stripe.xz[0] != turf.xz[0] || stripe.xz[1] != turf.xz[1] ||
        memcmp(&stripe.vp, &turf.vp, sizeof turf.vp) ||
        memcmp(&stripe.scissor, &turf.scissor, sizeof turf.scissor)) return;
    // One UV stream differs. The second snapshot contains the last value of every slot used by either draw.
    turf.slots |= stripe.slots;
    stripe.rgb = variant(stripe.pipe, &stripe.key, 1);
    turf.rgb = variant(p, k, 1);
    if (!stripe.rgb || !turf.rgb) return;
    vk_exec_once("court turf", "vk court: grass markings, %u coverage samples", COURT_SAMPLES);
    begin_samples(r, -2.0f);
    for (int i = 1; i < COURT_SAMPLES; i++) {
        VkViewport vp = vk_court_sample(turf.vp, i, 0);
        vkCmdSetViewportWithCount(r->cb, 1, &vp);
        weight(r->cb, 1.f / (float)(i + 1));   // running mean, the centre pair is sample zero
        surface(r, &stripe);
        surface(r, &turf);
    }
    // The turf descriptors and buffers are current again. Dynamic state is re-emitted on the next draw.
    r->bound_graphics = turf.rgb;
}
