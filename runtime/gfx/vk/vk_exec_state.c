// A draw's dynamic state and its vertex and index bindings, as recorded into the command buffer: each emitted only when
// it differs from what this command buffer already has (VkRec's recorded_* fields; a new one emits all at its first
// draw). Replay thread only. doc: docs/dev/reference/vk-backend.md#replay
#include <string.h>

#include "vk_exec.h"

static VkBuf g_default_attr;     // (0, 0, 0, 1): what an attribute without a format reads

void vk_exec_state_init(void) {
    if (!vk_buf_make(&g_default_attr, 16, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                     VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, "default attribute"))
        rt_fatal("vk: no memory for the default vertex attribute");
    static const float ONE[4] = {0, 0, 0, 1};
    memcpy(g_default_attr.a.map, ONE, 16);
}

void vk_exec_state_destroy(void) { vk_buf_free(&g_default_attr); }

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

void vk_exec_dynamic_state(VkRec *r, VkPrimitiveTopology topo) {
    VkCommandBuffer cb = r->cb;
    VkRect2D sc[16];
    uint32_t nvp = r->nvp, nsc = g_st.nsc ? (uint32_t)g_st.nsc : 1;   // the draw's viewports: nvp is at least nsc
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
    // doc: docs/dev/reference/vk-backend.md#kept-between-draws
    // Not after another pass recorded a raster state of its own (vk_exec_raster) or a pipeline without these states.
    VkKeep *keep = &g_keep[KEEP_RASTER];
    int found = keep->mode && r->raster_change == g_changes.raster && r->have_depth_state && r->have_raster_state &&
                r->recorded_raster.topology == topo;
    if (keep->mode && vk_exec_keep(KEEP_RASTER, found)) return;
    VkRecordedDepth depth_was;
    VkRecordedRaster raster_was;
    if (found) depth_was = r->recorded_depth, raster_was = r->recorded_raster;
    depth_state(r);
    // All game pipelines declare these fields dynamic. A new VkRec emits them on its first draw.
    VkRecordedRaster raster = {.poly = g_st.poly, .topology = topo, .discard = g_st.discard,
                               .restart = g_st.restart, .line_width = g_st.line_width};
    memcpy(raster.bias, g_st.bias, sizeof raster.bias);
    memcpy(raster.blend_color, g_st.blend_color, sizeof raster.blend_color);
    vk_exec_raster(r, raster);
    r->raster_change = g_changes.raster;
    if (found && (memcmp(&depth_was, &r->recorded_depth, sizeof depth_was) ||
                  memcmp(&raster_was, &r->recorded_raster, sizeof raster_was))) vk_exec_keep_wrong(KEEP_RASTER);
}

void vk_exec_raster(VkRec *r, VkRecordedRaster raster) {
    r->raster_change = 0;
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

void vk_exec_bind_vertices(VkRec *r, uint32_t used) {
    VkRecordedVertices *v = &r->vertices;
    uint32_t changed = 0;
    for (uint32_t slots = used; slots; slots &= slots - 1) {
        unsigned s = (unsigned)__builtin_ctz(slots);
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
