// Copies, clears, fills, uniform updates, reports and events of a replayed submission.
// doc: docs/dev/reference/vk-backend.md#transfers-reports-and-events
//
// Transfers run outside a render pass (the open one is closed), each followed by a full memory barrier. A texture a
// transfer writes is filled from memory first when it must be (a partial write keeps the rest) and is GPU-written
// from then on. Clears of the current render targets (ClearColor, ClearDepthStencil) stay inside the pass:
// vkCmdClearAttachments over the first scissor rectangle. Counter reports, ReportValue and SignalEvent are written by
// the completion thread once the GPU finished the submission (VkPost), as the console's GPU writes them when it gets
// there; the front end's syncs only signal after that.
#include <string.h>

#include "nvn/nvn.h"
#include "nvn/nvn_ids.h"
#include "vk_exec.h"
#include "vk_light.h"
#include "vk_pass_stats.h"
#include "vk_scene.h"
#include "vk_temporal.h"
#include "vk_view_pass.h"

typedef struct { int32_t x, y, z, w, h, d; } Region;   // NVNcopyRegion

static Region region(const uint64_t *w) {
    Region r;
    memcpy(&r, w, sizeof r);
    return r;
}

// A texture view for a transfer: filled from memory first when stale. NULL (logged once) when it cannot be used.
static const VkTexView *xfer_view(VkRec *r, uint32_t id, const char *what, const Region *clear) {
    const VkTexView *v = id ? vk_tex_view(id, NULL, what) : NULL;
    if (!v) {
        vk_exec_once(what, "vk exec: %s: texture view %u cannot be used: skipped", what, id);
        return NULL;
    }
    vk_exec_end_pass(r);
    if (vk_tex_stale(v->tex)) {
        int full = clear && !clear->x && !clear->y && !clear->z && clear->w == (int32_t)v->width &&
                   clear->h == (int32_t)v->height && clear->d > 0;
        if (!full || !vk_tex_first_clear(r->cb, v, (uint32_t)clear->d)) vk_tex_prepare(r->cb, v->tex, r->job->arena);
    }
    vk_trace_note(id, "copy");
    vk_trace_log("%s: view %u (%ux%u)", what, id, v->width, v->height);
    return v;
}

static const VkFmt *view_format(uint32_t id) {
    const NvnTexView *d = gfx_texview(id);
    return vk_format(d ? (d->format ? d->format : d->d.format) : 0);
}

static VkImageSubresourceLayers layers_of(const VkTexView *v, const Region *g, int is3d) {
    VkImageAspectFlags a = v->aspect;
    if (a == (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)) a = VK_IMAGE_ASPECT_DEPTH_BIT;
    uint32_t d = g->d > 0 ? (uint32_t)g->d : 1;
    return (VkImageSubresourceLayers){a, v->base_level, is3d ? 0 : v->base_layer + (uint32_t)g->z, is3d ? 1 : d};
}

// ---- buffer <-> texture, with the copy strides (0: rows packed)
static void texel_copy(VkRec *r, const NvnOp *op, const uint64_t *w, int to_texture) {
    uint64_t addr = to_texture ? w[0] : w[4];
    uint32_t id = (uint32_t)(to_texture ? w[1] : w[0]);
    Region g = region(to_texture ? w + 2 : w + 1);
    const char *what = to_texture ? "CopyBufferToTexture" : "CopyTextureToBuffer";
    const VkTexView *v = xfer_view(r, id, what, NULL);
    const NvnTexView *d = gfx_texview(id);
    if (!v || !d) return;
    const VkFmt *f = view_format(id);
    if (vk_tex_astc_decoded(d->format ? d->format : d->d.format)) {   // the image holds texels, not the blocks
        vk_exec_once("astc copy", "vk exec: %s with an ASTC texture this GPU stores decoded: skipped", what);
        return;
    }
    int three = d->d.target == NVN_TEXTURE_TARGET_3D;
    uint32_t wd = g.w > 0 ? (uint32_t)g.w : 1, ht = g.h > 0 ? (uint32_t)g.h : 1, dp = g.d > 0 ? (uint32_t)g.d : 1;
    uint32_t bw = (wd + f->bw - 1) / f->bw, bh = (ht + f->bh - 1) / f->bh;
    uint64_t row = g_st.copy_row ? g_st.copy_row : (uint64_t)bw * f->bpb;
    uint64_t img = g_st.copy_img ? g_st.copy_img : row * bh;
    uint64_t bytes = img * (dp - 1) + row * (bh - 1) + (uint64_t)bw * f->bpb;
    VkSpan s;
    if (!f->bpb || !(to_texture ? vk_pool_source(addr, bytes, &s) : vk_pool_span(addr, bytes, &s))) {
        vk_exec_once(what, "vk exec: %s: buffer %#llx (%llu bytes) is in no memory pool or the format has no size: "
                     "skipped", what, (unsigned long long)addr, (unsigned long long)bytes);
        return;
    }
    VkBufferImageCopy c = {s.off, 0, 0, layers_of(v, &g, three), {g.x, g.y, three ? g.z : 0}, {wd, ht, three ? dp : 1}};
    int direct = row % f->bpb == 0 && img % row == 0 && s.off % 4 == 0 && s.off % f->bpb == 0;
    if (direct) {
        c.bufferRowLength = (uint32_t)(row / f->bpb * f->bw), c.bufferImageHeight = (uint32_t)(img / row * f->bh);
    }
    if (to_texture) {
        if (!direct) {   // rows the copy engine cannot read in place: packed into the arena (read now)
            VkBuffer buf;
            VkDeviceSize off;
            uint64_t prow = (uint64_t)bw * f->bpb, pimg = prow * bh;
            uint8_t *p = vk_arena_get(r->job->arena, pimg * dp, 16, &buf, &off);
            for (uint32_t z = 0; z < dp; z++)
                for (uint32_t y = 0; y < bh; y++) memcpy(p + z * pimg + y * prow, s.host + z * img + y * row, prow);
            c.bufferOffset = off;
            vkCmdCopyBufferToImage(r->cb, buf, v->image, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
        } else {
            vkCmdCopyBufferToImage(r->cb, s.buf, v->image, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
        }
        vk_tex_written(v->tex);
    } else {
        if (!direct) {
            vk_exec_once(what, "vk exec: CopyTextureToBuffer to %#llx with row stride %llu is not aligned for the copy "
                         "engine: skipped", (unsigned long long)addr, (unsigned long long)row);
            return;
        }
        vkCmdCopyImageToBuffer(r->cb, v->image, VK_IMAGE_LAYOUT_GENERAL, s.buf, 1, &c);
        vk_tex_buffer_written(addr, bytes, r->job->seq);
        vk_pool_wrote(addr, bytes);
    }
    vk_exec_barrier(r->cb);
    (void)op;
}

static void copy_tex_tex(VkRec *r, const uint64_t *w) {
    Region sg = region(w + 1), dg = region(w + 5);
    const VkTexView *src = xfer_view(r, (uint32_t)w[0], "CopyTextureToTexture source", NULL);
    const VkTexView *dst = xfer_view(r, (uint32_t)w[4], "CopyTextureToTexture destination", NULL);
    if (!src || !dst) return;
    uint32_t flags = (uint32_t)w[8];
    const NvnTexView *sd = gfx_texview((uint32_t)w[0]), *dd = gfx_texview((uint32_t)w[4]);
    int s3 = sd && sd->d.target == NVN_TEXTURE_TARGET_3D, d3 = dd && dd->d.target == NVN_TEXTURE_TARGET_3D;
    if (sg.w == dg.w && sg.h == dg.h && sg.d == dg.d && !(flags & (NVN_COPY_FLAGS_MIRROR_X_BIT | NVN_COPY_FLAGS_MIRROR_Y_BIT | NVN_COPY_FLAGS_MIRROR_Z_BIT)) &&
        src->format == dst->format) {
        VkImageCopy c = {layers_of(src, &sg, s3), {sg.x, sg.y, s3 ? sg.z : 0}, layers_of(dst, &dg, d3),
                         {dg.x, dg.y, d3 ? dg.z : 0},
                         {(uint32_t)sg.w, (uint32_t)sg.h, s3 ? (uint32_t)(sg.d > 0 ? sg.d : 1) : 1}};
        vkCmdCopyImage(r->cb, src->image, VK_IMAGE_LAYOUT_GENERAL, dst->image, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
    } else {
        int mx = (flags & NVN_COPY_FLAGS_MIRROR_X_BIT) != 0, my = (flags & NVN_COPY_FLAGS_MIRROR_Y_BIT) != 0;
        int sz = s3 ? sg.z : 0, dz = d3 ? dg.z : 0, end_z = d3 ? dg.z + dg.d : 1;
        int mz = d3 && (flags & NVN_COPY_FLAGS_MIRROR_Z_BIT);
        VkImageBlit b = {layers_of(src, &sg, s3), {{sg.x, sg.y, sz}, {sg.x + sg.w, sg.y + sg.h, s3 ? sz + sg.d : 1}},
                         layers_of(dst, &dg, d3), {{mx ? dg.x + dg.w : dg.x, my ? dg.y + dg.h : dg.y, mz ? end_z : dz},
                         {mx ? dg.x : dg.x + dg.w, my ? dg.y : dg.y + dg.h, mz ? dz : end_z}}};
        VkFilter filter = flags & NVN_COPY_FLAGS_LINEAR_FILTER_BIT && !src->depth ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
        if (dst->format == VK_FORMAT_B10G11R11_UFLOAT_PACK32 && !g_vk.caps.r11_blit_dst) {
            if (!vk_blit_r11(r, src, dst, &b, filter)) return;
        } else {
            VkExtent3D extent = {(uint32_t)sg.w, (uint32_t)sg.h, s3 ? (uint32_t)sg.d : 1};
            VkImage from = vk_tex_blit_source(r->cb, src, b.srcSubresource, b.srcOffsets[0], extent);
            VkImage to = vk_tex_blit_image(r->cb, dst);
            vkCmdBlitImage(r->cb, from, VK_IMAGE_LAYOUT_GENERAL, to, VK_IMAGE_LAYOUT_GENERAL, 1, &b, filter);
            if (to != dst->image) {
                vk_exec_barrier(r->cb);
                VkOffset3D at = {dg.x, dg.y, dz};
                VkImageCopy c = {b.dstSubresource, at, b.dstSubresource, at,
                                 {(uint32_t)dg.w, (uint32_t)dg.h, d3 ? (uint32_t)dg.d : 1}};
                vkCmdCopyImage(r->cb, to, VK_IMAGE_LAYOUT_GENERAL, dst->image, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
            }
        }
    }
    vk_tex_written(dst->tex);
    vk_exec_barrier(r->cb);
}

// ---- clears
static void clear_texture(VkRec *r, const uint64_t *w) {
    uint32_t id = (uint32_t)w[0];
    Region g = region(w + 1);
    uint32_t mask = (uint32_t)w[6];
    const VkTexView *v = xfer_view(r, id, "ClearTexture", (mask & 15) == 15 ? &g : NULL);
    if (!v) return;
    if (vk_light_clear(r, v)) return;   // a step without a picture (frame-pipeline.md#light-replay)
    if ((mask & 15) != 15) vk_exec_once("clear mask", "vk exec: ClearTexture with channel mask %#x clears all channels", mask);
    VkClearColorValue c;
    memcpy(&c, w + 4, 16);
    uint32_t layers = g.d > 0 ? (uint32_t)g.d : 1;
    int whole = g.x == 0 && g.y == 0 && (uint32_t)g.w >= v->width && (uint32_t)g.h >= v->height;
    if (whole || !(v->aspect & VK_IMAGE_ASPECT_COLOR_BIT)) {
        VkImageSubresourceRange sr = {v->aspect, v->base_level, 1, v->base_layer + (uint32_t)g.z, layers};
        if (v->aspect & VK_IMAGE_ASPECT_COLOR_BIT)
            vkCmdClearColorImage(r->cb, v->image, VK_IMAGE_LAYOUT_GENERAL, &c, 1, &sr);
        else {
            VkClearDepthStencilValue z = {c.float32[0], c.uint32[1]};
            if (vk_temporal_active && v->depth)
                vk_temporal_clear(id, (VkClearRect){{{0,0},{v->width,v->height}}, (uint32_t)g.z, layers}, z.depth);
            if (v->depth) {
                vk_quality_clear(v->image);
                if (vk_scene_on) vk_scene_clear(v->image, z.depth);
            }
            vkCmdClearDepthStencilImage(r->cb, v->image, VK_IMAGE_LAYOUT_GENERAL, &z, 1, &sr);
        }
        if (!whole) vk_exec_once("clear part", "vk exec: a partial ClearTexture of a depth texture clears it whole");
    } else {   // part of a level: a render pass on the view with a clear of the rectangle
        VkRenderingAttachmentInfo a = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, NULL, v->view, VK_IMAGE_LAYOUT_GENERAL};
        a.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, a.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO, NULL, 0, {{0, 0}, {v->width, v->height}}, 1, 0, 1, &a};
        vkCmdBeginRendering(r->cb, &ri);
        int32_t x0 = g.x < 0 ? 0 : g.x, y0 = g.y < 0 ? 0 : g.y;
        int32_t x1 = g.x + g.w > (int32_t)v->width ? (int32_t)v->width : g.x + g.w;
        int32_t y1 = g.y + g.h > (int32_t)v->height ? (int32_t)v->height : g.y + g.h;
        if (x1 > x0 && y1 > y0) {
            VkClearAttachment ca = {VK_IMAGE_ASPECT_COLOR_BIT, 0, {.color = c}};
            VkClearRect cr = {{{x0, y0}, {(uint32_t)(x1 - x0), (uint32_t)(y1 - y0)}}, 0, 1};
            vkCmdClearAttachments(r->cb, 1, &ca, 1, &cr);
        }
        vkCmdEndRendering(r->cb);
        if (g.z || layers > 1) vk_exec_once("clear layers", "vk exec: a partial ClearTexture of several layers clears the first");
    }
    vk_tex_written(v->tex);
    vk_exec_barrier(r->cb);
}

// The first scissor rectangle inside the open pass (what a clear of the render targets covers), on every layer of a
// layered target: the game clears its 4-layer shadow array once through a view of all layers and draws three of its
// cascades with LESS after that; a clear of layer 0 alone left them at 0 and their casters out (docs/dev/symptoms.md).
static VkClearRect clear_rect(VkRec *r) {
    int32_t x0 = 0, y0 = 0, x1 = (int32_t)r->width, y1 = (int32_t)r->height;
    if (g_st.nsc) {
        VkRect2D s = vk_exec_scissor(r, g_st.sc[0]);
        if (s.offset.x > x0) x0 = s.offset.x;
        if (s.offset.y > y0) y0 = s.offset.y;
        if (s.offset.x + (int32_t)s.extent.width < x1) x1 = s.offset.x + (int32_t)s.extent.width;
        if (s.offset.y + (int32_t)s.extent.height < y1) y1 = s.offset.y + (int32_t)s.extent.height;
    }
    if (x1 < x0) x1 = x0;
    if (y1 < y0) y1 = y0;
    return (VkClearRect){{{x0, y0}, {(uint32_t)(x1 - x0), (uint32_t)(y1 - y0)}}, 0, r->layers ? r->layers : 1};
}

static void clear_depth_stencil(VkRec *r, const uint64_t *w) {
    float depth;
    uint32_t u = (uint32_t)w[0];
    memcpy(&depth, &u, 4);
    int depth_mask = (int)(w[1] & 1);
    uint32_t stencil = (uint32_t)w[2], smask = (uint32_t)w[3] & 0xff;
    if (!vk_exec_begin_pass(r) || !r->depth) {
        vk_exec_once("clear ds", "vk exec: ClearDepthStencil with no depth target bound: skipped");
        return;
    }
    VkImageAspectFlags a = 0;
    if (depth_mask && r->depth->depth) a |= VK_IMAGE_ASPECT_DEPTH_BIT;
    if (smask && r->depth->stencil) a |= VK_IMAGE_ASPECT_STENCIL_BIT;
    VkClearRect cr = clear_rect(r);
    vk_trace_log("ClearDepthStencil %g (depth mask %d) stencil %u mask %#x: depth view %u, rect %d,%d %ux%u, %u layers",
                 depth, depth_mask, stencil, smask, g_st.zt, cr.rect.offset.x, cr.rect.offset.y, cr.rect.extent.width,
                 cr.rect.extent.height, cr.layerCount);
    if (!a || !cr.rect.extent.width || !cr.rect.extent.height) return;
    if (vk_light_clear(r, r->depth)) return;   // a step without a picture (frame-pipeline.md#light-replay)
    if (a & VK_IMAGE_ASPECT_STENCIL_BIT && smask != 0xff) {
        if (vk_stencil_clear(r, cr.rect, stencil & 0xff, smask)) {
            a &= ~(VkImageAspectFlags)VK_IMAGE_ASPECT_STENCIL_BIT;
            if (!a || !vk_exec_begin_pass(r)) return;
        } else vk_exec_once("stencil mask", "vk exec: a stencil clear with mask %#x of %u layers clears all bits", smask,
                            cr.layerCount);
    }
    VkClearAttachment ca = {a, 0, {.depthStencil = {depth < 0 ? 0 : depth > 1 ? 1 : depth, stencil}}};
    if (a & VK_IMAGE_ASPECT_DEPTH_BIT) {
        vk_quality_clear(r->depth->image);
        if (vk_scene_on) vk_scene_clear(r->depth->image, ca.clearValue.depthStencil.depth);
    }
    if (vk_temporal_active && (a & VK_IMAGE_ASPECT_DEPTH_BIT)) vk_temporal_clear(g_st.zt, cr, ca.clearValue.depthStencil.depth);
    vkCmdClearAttachments(r->cb, 1, &ca, 1, &cr);
}

static void clear_color(VkRec *r, const uint64_t *w) {
    uint32_t index = (uint32_t)w[0], mask = (uint32_t)w[3];
    if (!vk_exec_begin_pass(r) || index >= 8 || !r->color[index]) {
        vk_exec_once("clear color", "vk exec: ClearColor of target %u, which is not bound: skipped", index);
        return;
    }
    if ((mask & 15) != 15) vk_exec_once("clear color mask", "vk exec: ClearColor with channel mask %#x clears all channels", mask);
    VkClearRect cr = clear_rect(r);
    vk_trace_log("ClearColor target %u (view %u), rect %d,%d %ux%u", index, g_st.rt[index], cr.rect.offset.x,
                 cr.rect.offset.y, cr.rect.extent.width, cr.rect.extent.height);
    if (!cr.rect.extent.width || !cr.rect.extent.height) return;
    if (vk_light_clear(r, r->color[index])) return;   // a step without a picture (frame-pipeline.md#light-replay)
    VkClearAttachment ca = {VK_IMAGE_ASPECT_COLOR_BIT, index};
    memcpy(&ca.clearValue.color, w + 1, 16);
    vkCmdClearAttachments(r->cb, 1, &ca, 1, &cr);
}

// ---- buffers
static int span(uint64_t addr, uint64_t size, VkSpan *s, const char *what, int source) {
    if ((source ? vk_pool_source(addr, size, s) : vk_pool_span(addr, size, s)) && s->avail >= size) return 1;
    vk_exec_once(what, "vk exec: %s at GPU %#llx (%llu bytes) is not in one memory pool: skipped", what,
                 (unsigned long long)addr, (unsigned long long)size);
    return 0;
}

static void clear_buffer(VkRec *r, const uint64_t *w) {
    VkSpan s;
    if (!w[1] || !span(w[0], w[1], &s, "ClearBuffer", 0)) return;
    vk_exec_end_pass(r);
    if (s.off % 4 || w[1] % 4) {
        vk_exec_once("clear align", "vk exec: ClearBuffer not 4-byte aligned: skipped");
        return;
    }
    vkCmdFillBuffer(r->cb, s.buf, s.off, w[1], (uint32_t)w[2]);
    vk_exec_barrier(r->cb);
    vk_tex_buffer_written(w[0], w[1], r->job->seq);
    vk_pool_wrote(w[0], w[1]);
}

static void copy_buffer(VkRec *r, const uint64_t *w) {
    VkSpan a, b;
    if (!w[2] || !span(w[0], w[2], &a, "CopyBufferToBuffer source", 1) ||
        !span(w[1], w[2], &b, "CopyBufferToBuffer destination", 0))
        return;
    vk_exec_end_pass(r);
    VkBufferCopy c = {a.off, b.off, w[2]};
    vkCmdCopyBuffer(r->cb, a.buf, b.buf, 1, &c);
    vk_exec_barrier(r->cb);
    vk_tex_buffer_written(w[1], w[2], r->job->seq);
    vk_pool_wrote(w[1], w[2]);
}

// UpdateUniformBuffer(buffer, size, offset, data size, data): the data lands in memory in stream order.
static void update_ubo(VkRec *r, const uint64_t *w) {
    uint64_t n = w[3];
    VkSpan s;
    if (!n || !span(w[0] + w[2], n, &s, "UpdateUniformBuffer", 0)) return;
    vk_exec_end_pass(r);
    if (s.off % 4 || n % 4 || n > 65536) {   // a copy from the arena instead
        VkBuffer buf;
        VkDeviceSize off;
        void *p = vk_arena_get(r->job->arena, n, 16, &buf, &off);
        memcpy(p, w + 4, n);
        VkBufferCopy c = {off, s.off, n};
        vkCmdCopyBuffer(r->cb, buf, s.buf, 1, &c);
    } else {
        vkCmdUpdateBuffer(r->cb, s.buf, s.off, n, w + 4);
    }
    vk_exec_barrier(r->cb);
    vk_pool_wrote(w[0] + w[2], n);
}

// ---- reports and events (written by the completion thread)
static void reports(VkRec *r, const NvnOp *op, const uint64_t *w) {
    if (vk_pass_stats_on) vk_pass_report();
    if (op->proc == NVN_ID_nvnCommandBufferReportCounter) {
        int counter = (int32_t)w[0];
        if (counter != NVN_COUNTER_TYPE_TIMESTAMP && counter != NVN_COUNTER_TYPE_TIMESTAMP_TOP)
            vk_exec_once("counter", "vk exec: counter %d is reported as 0 (only timestamps are measured)", counter);
        vk_trace_log("ReportCounter %d to GPU %#llx", counter, (unsigned long long)w[1]);
        vk_job_post(r->job, VKP_TIMESTAMP, w[1], 16, 0);
    } else if (op->proc == NVN_ID_nvnCommandBufferReportValue) {
        vk_job_post(r->job, VKP_U32, w[1], 4, (uint32_t)w[0]);
    } else if (op->proc == NVN_ID_nvnCommandBufferSignalEvent) {
        int mode = (int32_t)w[2];
        vk_job_post(r->job, mode == NVN_EVENT_SIGNAL_MODE_ADD ? VKP_ADD32 : VKP_U32, w[0], 4, (uint32_t)w[5]);
    } else {   // WaitEvent: the GPU would wait for a CPU write; one queue in order has nothing to wait for from itself
        vk_exec_once("wait event", "vk exec: WaitEvent is not waited for on the GPU (events the CPU signals)");
    }
}

void vk_exec_xfer(VkRec *r, const NvnOp *op) {
    const uint64_t *w = NVN_OP_WORDS(op);
    switch (op->proc) {
    case NVN_ID_nvnCommandBufferClearTexture:
    case NVN_ID_nvnCommandBufferClearTexturei:
    case NVN_ID_nvnCommandBufferClearTextureui: clear_texture(r, w); break;
    case NVN_ID_nvnCommandBufferClearColor:
    case NVN_ID_nvnCommandBufferClearColori:
    case NVN_ID_nvnCommandBufferClearColorui: clear_color(r, w); break;
    case NVN_ID_nvnCommandBufferClearDepthStencil: clear_depth_stencil(r, w); break;
    case NVN_ID_nvnCommandBufferClearBuffer: clear_buffer(r, w); break;
    case NVN_ID_nvnCommandBufferCopyBufferToBuffer: copy_buffer(r, w); break;
    case NVN_ID_nvnCommandBufferCopyBufferToTexture: texel_copy(r, op, w, 1); break;
    case NVN_ID_nvnCommandBufferCopyTextureToBuffer: texel_copy(r, op, w, 0); break;
    case NVN_ID_nvnCommandBufferCopyTextureToTexture: copy_tex_tex(r, w); break;
    case NVN_ID_nvnCommandBufferUpdateUniformBuffer: update_ubo(r, w); break;
    default: reports(r, op, w); return;
    }
    if (r->observe_views) vk_view_refuse(VIEW_TRANSFER);
}
