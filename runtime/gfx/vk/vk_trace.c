// The frame trace (--vk-trace=N): what the Vulkan back end did with each command of frame N, in the log, and every
// texture that frame used saved as a PNG when it is presented. doc: docs/dev/reference/vk-backend.md#the-frame-trace
//
// For a black or wrong picture: the log says, draw by draw, the program's shaders, the render targets, the viewport,
// the vertex count and which texture view each sampler binding read; the PNGs (<shot-dir>/<run>-trace-fN-vID.png,
// the texture as it is at the frame's present; its alpha as <...>-alpha.png) say which step lost the picture.
// Replay thread only.
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "base/log.h"
#include "base/png.h"
#include "vk_exec.h"
#include "vk_temporal.h"
#include "vk_int.h"

enum { MAX_NOTED = 1024 };   // a 3D scene uses ~100 views before the UI's
enum { MAX_PX = 8192, PX_SLOT = 32 };   // pixel history: one slot per draw (colour 16 bytes, depth 4)

typedef struct {
    uint64_t draw;
    char fs[13];
    uint32_t w, h;
    int color_fmt, has_color, has_depth;
    uint8_t banks[4], *words;   // a matching fragment shader's uniform banks (3 + slot): 512 bytes each, as the CPU
    int bank_slot;              // had them at record time (words) and as the GPU read them (bank_slot in g_pxbanks)
} PxMeta;

enum { PX_BANK_BYTES = 512, PX_BANK_SLOTS = 256 };
static VkBuf g_pxbanks;   // the GPU's copies of the matching draws' banks (PX_BANK_SLOTS draws x 4 banks)
static int g_nbank_slots;
static float g_fx = -1, g_fy = -1;
static char g_pxkey[65];   // the optional third field: a fragment shader key prefix whose banks are logged
static VkBuf g_pxbuf;
static PxMeta g_pxm[MAX_PX];
static uint32_t g_npx;

static uint64_t g_want, g_cur = 1;
static const char *g_shots;
static int g_shot_selected;
static uint32_t g_views[MAX_NOTED], g_nviews;
static char g_roles[MAX_NOTED][12];

void vk_trace_set(uint64_t frame) {
    g_want = frame;
    g_cur = 1;
    g_shots = cfg_bool("vk-trace-shots") ? g_vkcfg.shots : NULL;
    g_shot_selected = vk_shot_selected(g_shots, g_cur);
    g_pxkey[0] = 0;
    if (g_vkcfg.trace_pixel && sscanf(g_vkcfg.trace_pixel, "%f,%f,%64s", &g_fx, &g_fy, g_pxkey) < 2) g_fx = g_fy = -1;
}

// The uniform banks a matching fragment shader reads: their words as the CPU has them while the draw is recorded,
// and a GPU copy made right after the draw (what the draw read, updates from the command stream included).
static void pixel_banks(VkRec *r, PxMeta *m, const VkShader *fs) {
    m->bank_slot = -1;
    if (!g_pxkey[0] || !fs || strncmp(fs->key, g_pxkey, strlen(g_pxkey))) return;
    if (!g_pxbanks.buf && !vk_buf_make(&g_pxbanks, (VkDeviceSize)PX_BANK_SLOTS * 4 * PX_BANK_BYTES,
                                       VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                       VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                                       "trace pixel bank read-back"))
        return;
    uint8_t *w = calloc(4, PX_BANK_BYTES);
    if (!w) return;
    int n = 0, slot = g_nbank_slots < PX_BANK_SLOTS ? g_nbank_slots++ : -1;
    for (int i = 0; i < fs->nbind && n < 4; i++) {
        const VkBinding *b = &fs->bind[i];
        if (b->kind != VKB_UNIFORM_BANK || b->bank < 3 || b->bank >= 3 + 18) continue;
        VkRange g = g_st.ubo[1][b->bank - 3];
        VkSpan s;
        if (g.addr && vk_pool_span(g.addr, g.size, &s)) {
            VkDeviceSize n_bytes = s.avail < PX_BANK_BYTES ? s.avail : PX_BANK_BYTES;
            if (s.host) memcpy(w + n * PX_BANK_BYTES, s.host, n_bytes);
            if (slot >= 0) {
                VkBufferCopy c = {s.off, ((VkDeviceSize)slot * 4 + (VkDeviceSize)n) * PX_BANK_BYTES, n_bytes};
                vkCmdCopyBuffer(r->cb, s.buf, g_pxbanks.buf, 1, &c);
            }
        }
        m->banks[n++] = b->bank;
    }
    m->words = w, m->bank_slot = slot;
}

// The vertex program's banks of a traced pixel's draw, as the CPU holds them at record time (the first 512 bytes).
static void bank_log(const char *who, uint8_t bank, const uint8_t *bytes);
static void vertex_banks(const VkShader *vs, uint64_t draw) {
    for (int i = 0; vs && i < vs->nbind; i++) {
        const VkBinding *b = &vs->bind[i];
        if (b->kind != VKB_UNIFORM_BANK || b->bank < 3 || b->bank >= 3 + 18) continue;
        VkRange g = g_st.ubo[0][b->bank - 3];
        VkSpan s;
        if (!g.addr || !vk_pool_span(g.addr, g.size, &s) || !s.host) continue;
        uint8_t w[PX_BANK_BYTES] = {0};
        memcpy(w, s.host, s.avail < PX_BANK_BYTES ? s.avail : PX_BANK_BYTES);
        rt_log("vk trace pixel draw %llu vertex program %.12s:", (unsigned long long)draw, vs->key);
        bank_log("VS", b->bank, w);
    }
}

static void bank_log(const char *who, uint8_t bank, const uint8_t *bytes) {
    for (int row = 0; row < PX_BANK_BYTES / 64; row++) {
        const uint32_t *u = (const uint32_t *)(bytes + row * 64);
        rt_log("vk trace pixel   %s bank %u word %3d: %08x %08x %08x %08x  %08x %08x %08x %08x  %08x %08x %08x %08x  "
               "%08x %08x %08x %08x", who, bank, row * 16, u[0], u[1], u[2], u[3], u[4], u[5], u[6], u[7], u[8], u[9],
               u[10], u[11], u[12], u[13], u[14], u[15]);
    }
}

// Pixel history (--vk-trace-pixel): the open pass is closed after each draw of the traced frame and the pixel of its
// first colour target and of its depth target copied to a read-back buffer; the next draw opens the pass again (its
// contents kept). Read and logged at the frame's present, a line per draw that changed a value.
void vk_trace_pixel(VkRec *r, uint64_t draw, const VkShader *vs, const VkShader *fs) {
    if (!vk_trace_full() || g_fx < 0 || g_npx == MAX_PX || !r->rendering) return;
    if (!g_pxbuf.buf && !vk_buf_make(&g_pxbuf, (VkDeviceSize)MAX_PX * PX_SLOT, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                     VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                                     "trace pixel read-back"))
        return;
    vk_exec_end_pass(r);
    vk_exec_barrier(r->cb);
    PxMeta *m = &g_pxm[g_npx];
    *m = (PxMeta){draw, "", r->width, r->height, 0, 0, 0, {0}, NULL};
    snprintf(m->fs, sizeof m->fs, "%.12s", fs ? fs->key : "-");
    pixel_banks(r, m, fs);
    if (m->bank_slot >= 0) vertex_banks(vs, draw);
    int32_t x = (int32_t)(g_fx * (float)r->width), y = (int32_t)(g_fy * (float)r->height);
    VkDeviceSize at = (VkDeviceSize)g_npx * PX_SLOT;
    const VkTexView *c = r->color[0], *z = r->depth;
    if (c && c->aspect == VK_IMAGE_ASPECT_COLOR_BIT && c->samples <= 1) {
        VkBufferImageCopy bc = {at, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, c->base_level, c->base_layer, 1}, {x, y, 0}, {1, 1, 1}};
        vkCmdCopyImageToBuffer(r->cb, c->image, VK_IMAGE_LAYOUT_GENERAL, g_pxbuf.buf, 1, &bc);
        m->has_color = 1, m->color_fmt = (int)c->format;
    }
    if (z && z->depth && z->samples <= 1) {
        VkBufferImageCopy bz = {at + 16, 0, 0, {VK_IMAGE_ASPECT_DEPTH_BIT, z->base_level, z->base_layer, 1}, {x, y, 0},
                                {1, 1, 1}};
        vkCmdCopyImageToBuffer(r->cb, z->image, VK_IMAGE_LAYOUT_GENERAL, g_pxbuf.buf, 1, &bz);
        m->has_depth = 1;
    }
    vk_exec_barrier(r->cb);
    g_npx++;
}

static void pixel_log(void) {   // after the frame's dumps: its GPU work is done
    const uint8_t *b = g_pxbuf.a.map, *prev = NULL;
    for (uint32_t i = 0; i < g_npx; i++) {
        const PxMeta *m = &g_pxm[i];
        const uint8_t *s = b + (size_t)i * PX_SLOT;
        if (prev && !memcmp(prev, s, PX_SLOT)) continue;
        float d;
        memcpy(&d, s + 16, 4);
        uint32_t dw;
        memcpy(&dw, s + 16, 4);
        rt_log("vk trace pixel %.3f,%.3f after draw %llu (fs %s, %ux%u): colour VkFormat %d bytes %02x %02x %02x %02x %02x %02x "
               "%02x %02x; depth %s %#x (%g as float)", g_fx, g_fy, (unsigned long long)m->draw, m->fs, m->w, m->h,
               m->color_fmt, s[0], s[1], s[2], s[3], s[4], s[5], s[6], s[7], m->has_depth ? "" : "(none)", dw, (double)d);
        for (int k = 0; m->words && k < 4 && m->banks[k]; k++) {
            bank_log("CPU", m->banks[k], m->words + k * PX_BANK_BYTES);
            if (m->bank_slot >= 0)
                bank_log("GPU", m->banks[k], (const uint8_t *)g_pxbanks.a.map + ((size_t)m->bank_slot * 4 + k) * PX_BANK_BYTES);
        }
        prev = s;
    }
    for (uint32_t i = 0; i < g_npx; i++) free(g_pxm[i].words);
    g_npx = 0, g_nbank_slots = 0;
}

int vk_trace_full(void) { return g_want && g_cur == g_want; }
int vk_trace_active(void) { return g_shot_selected || vk_trace_full(); }
uint64_t vk_trace_frame(void) { return g_cur; }

void vk_trace_log(const char *fmt, ...) {
    if (!vk_trace_active()) return;
    char line[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    rt_log("vk trace f%llu: %s", (unsigned long long)g_cur, line);
}

void vk_trace_note(uint32_t view, const char *role) {
    if (!vk_trace_active() || !view) return;
    for (uint32_t i = 0; i < g_nviews; i++)
        if (g_views[i] == view) return;
    if (g_nviews == MAX_NOTED) return;
    snprintf(g_roles[g_nviews], sizeof g_roles[0], "%s", role);
    g_views[g_nviews++] = view;
}

// A depth view's depth, each of its first 4 layers read back as stored and written as a grey PNG stretched over the
// layer's own range (the range is logged): a shadow map to look at beside the lit picture.
static float depth_texel(VkFormat f, const uint8_t *p) {
    uint32_t u;
    float x;
    switch (f) {
    case VK_FORMAT_D16_UNORM: return (float)(p[0] | p[1] << 8) / 65535.0f;
    case VK_FORMAT_X8_D24_UNORM_PACK32:
    case VK_FORMAT_D24_UNORM_S8_UINT: memcpy(&u, p, 4); return (float)(u & 0xffffff) / 16777215.0f;
    default: memcpy(&x, p, 4); return x;   // D32_SFLOAT, D32_SFLOAT_S8_UINT (the depth aspect alone: 4 bytes)
    }
}

static void dump_depth(uint32_t id, const char *role, const VkTexView *v) {
    uint32_t w = v->width, h = v->height, nl = v->layers < 4 ? v->layers : 4;
    uint32_t bpt = v->format == VK_FORMAT_D16_UNORM ? 2 : 4;
    VkBuf b;
    if (!vk_buf_make(&b, (VkDeviceSize)w * h * bpt * nl, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                     VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, "trace depth read-back")) {
        rt_log("vk trace: no memory to save view %u", id);
        return;
    }
    VkCommandBuffer cb = vk_sync_one_shot_begin();
    vk_exec_barrier(cb);
    for (uint32_t l = 0; l < nl; l++) {
        VkBufferImageCopy c = {(VkDeviceSize)l * w * h * bpt, 0, 0,
                               {VK_IMAGE_ASPECT_DEPTH_BIT, v->base_level, v->base_layer + l, 1}, {0, 0, 0}, {w, h, 1}};
        vkCmdCopyImageToBuffer(cb, v->image, VK_IMAGE_LAYOUT_GENERAL, b.buf, 1, &c);
    }
    vk_exec_barrier(cb);
    vk_sync_one_shot_end(cb);
    uint8_t *grey = malloc((size_t)w * h * 3);
    for (uint32_t l = 0; grey && l < nl; l++) {
        const uint8_t *px = (const uint8_t *)b.a.map + (uint64_t)l * w * h * bpt;
        float lo = 1e30f, hi = -1e30f;
        uint64_t ones = 0;
        for (uint64_t i = 0; i < (uint64_t)w * h; i++) {
            float d = depth_texel(v->format, px + i * bpt);
            if (d >= 1.0f) ones++;
            else lo = d < lo ? d : lo, hi = d > hi ? d : hi;
        }
        for (uint64_t i = 0; i < (uint64_t)w * h; i++) {
            float d = depth_texel(v->format, px + i * bpt);
            uint8_t g = d >= 1.0f || hi <= lo ? 255 : (uint8_t)(254.0f * (d - lo) / (hi - lo));
            grey[3 * i] = grey[3 * i + 1] = grey[3 * i + 2] = g;
        }
        char path[1400];
        snprintf(path, sizeof path, "%s/%s-trace-f%05llu-v%u-%s-depth-l%u.png", g_vkcfg.shot_dir, g_vkcfg.shot_prefix,
                 (unsigned long long)g_want, id, role, v->base_layer + l);
        plat_mkdir_p(g_vkcfg.shot_dir);
        int ok = png_write_rgb(path, grey, w, h, (uint64_t)w * 3);
        rt_log("vk trace: view %u (%s), %ux%u depth layer %u format %d: %.1f %% at 1.0, the rest %.6f..%.6f (white 1.0, "
               "black the least): %s %s", id, role, w, h, v->base_layer + l, (int)v->format,
               100.0 * (double)ones / ((double)w * h), hi >= lo ? (double)lo : 0.0, hi >= lo ? (double)hi : 0.0,
               ok ? "saved" : "could not be written to", path);
    }
    free(grey);
    vk_buf_free(&b);
}

// One texture view, converted by a blit to 8-bit RGBA (sRGB kept as stored), read back and written as a PNG.
static void dump(uint32_t id, const char *role) {
    const VkTexView *v = vk_tex_view(id, NULL, "trace");
    if (!vk_trace_full()) {
        if (v) {
            char why[300] = "";
            if (v->tex) vk_tex_explain(v->tex, why, sizeof why);
            rt_log("vk trace: view %u (%s), %ux%u layer %u format %d (%s)", id, role, v->width, v->height,
                   v->base_layer, (int)v->format, why);
        }
        return;
    }
    if (v && v->depth && v->samples <= 1) return dump_depth(id, role, v);
    if (!v || v->aspect != VK_IMAGE_ASPECT_COLOR_BIT || v->integer || v->samples > 1) {
        rt_log("vk trace: view %u (%s): %s: not saved", id, role,
               !v ? "no image" : v->aspect != VK_IMAGE_ASPECT_COLOR_BIT ? "depth/stencil" : v->integer ? "integer format"
                                                                                                           : "multisampled");
        return;
    }
    VkFormatProperties fp;
    vkGetPhysicalDeviceFormatProperties(g_vk.pd, v->format, &fp);
    if (!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT)) {
        rt_log("vk trace: view %u (%s): format %d cannot be blitted: not saved", id, role, (int)v->format);
        return;
    }
    int srgb = v->format == VK_FORMAT_R8G8B8A8_SRGB || v->format == VK_FORMAT_B8G8R8A8_SRGB;
    VkFormat to = srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
    uint32_t w = v->width, h = v->height;
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL, 0, VK_IMAGE_TYPE_2D, to, {w, h, 1}, 1, 1,
                            VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_TILING_OPTIMAL,
                            VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT};
    VkImage img;
    VkAlloc a;
    VkMemoryRequirements r;
    VkBuf b;
    VK_CHECK(vkCreateImage(g_vk.dev, &ci, NULL, &img));
    vkGetImageMemoryRequirements(g_vk.dev, img, &r);
    if (!vk_mem_alloc(&r, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &a, "trace image") ||
        !vk_buf_make(&b, (VkDeviceSize)w * h * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                     VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, "trace read-back")) {
        rt_log("vk trace: no memory to save view %u", id);
        vkDestroyImage(g_vk.dev, img, NULL);
        return;
    }
    VK_CHECK(vkBindImageMemory(g_vk.dev, img, a.mem, a.off));
    VkCommandBuffer cb = vk_sync_one_shot_begin();
    vk_exec_barrier(cb);
    VkImageMemoryBarrier2 ib = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2, NULL, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0,
                                VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                                VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                                VK_IMAGE_LAYOUT_GENERAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, img,
                                {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    VkDependencyInfo di = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO, NULL, 0, 0, NULL, 0, NULL, 1, &ib};
    vkCmdPipelineBarrier2(cb, &di);
    VkImageBlit bl = {{VK_IMAGE_ASPECT_COLOR_BIT, v->base_level, v->base_layer, 1}, {{0, 0, 0}, {(int32_t)w, (int32_t)h, 1}},
                      {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{0, 0, 0}, {(int32_t)w, (int32_t)h, 1}}};
    VkImage from = vk_tex_blit_source(cb, v, bl.srcSubresource, bl.srcOffsets[0], (VkExtent3D){w, h, 1});
    vkCmdBlitImage(cb, from, VK_IMAGE_LAYOUT_GENERAL, img, VK_IMAGE_LAYOUT_GENERAL, 1, &bl, VK_FILTER_NEAREST);
    vk_exec_barrier(cb);
    VkBufferImageCopy c = {0, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {w, h, 1}};
    vkCmdCopyImageToBuffer(cb, img, VK_IMAGE_LAYOUT_GENERAL, b.buf, 1, &c);
    vk_exec_barrier(cb);
    vk_sync_one_shot_end(cb);
    uint8_t *rgb = malloc((size_t)w * h * 3), *alpha = malloc((size_t)w * h * 3);
    const uint8_t *px = b.a.map;
    uint64_t sum = 0, asum = 0;
    for (uint64_t i = 0; i < (uint64_t)w * h; i++) {
        for (int k = 0; k < 3; k++) rgb[3 * i + k] = px[4 * i + k], sum += px[4 * i + k], alpha[3 * i + k] = px[4 * i + 3];
        asum += px[4 * i + 3];
    }
    char path[1400], apath[1410];
    snprintf(path, sizeof path, "%s/%s-trace-f%05llu-v%u-%s.png", g_vkcfg.shot_dir, g_vkcfg.shot_prefix,
             (unsigned long long)g_want, id, role);
    snprintf(apath, sizeof apath, "%.*s-alpha.png", (int)strlen(path) - 4, path);
    plat_mkdir_p(g_vkcfg.shot_dir);
    int ok = png_write_rgb(path, rgb, w, h, (uint64_t)w * 3) && png_write_rgb(apath, alpha, w, h, (uint64_t)w * 3);
    char why[300] = "";
    if (v->tex) vk_tex_explain(v->tex, why, sizeof why);
    rt_log("vk trace: view %u (%s), %ux%u layer %u format %d, mean value %.1f, alpha %.1f (%s): %s %s", id, role, w, h,
           v->base_layer, (int)v->format, (double)sum / ((double)w * h * 3), (double)asum / ((double)w * h), why,
           ok ? "saved" : "could not be written to", path);
    free(rgb), free(alpha);
    vk_buf_free(&b);
    vkDestroyImage(g_vk.dev, img, NULL);
    vk_mem_free(&a);
}

void vk_trace_present(const GfxPresent *p) {
    if (vk_trace_active()) {
        vk_trace_log("present view %u, crop %d,%d %dx%d", p->texview, p->crop[0], p->crop[1], p->crop[2], p->crop[3]);
        vk_trace_note(p->texview, "presented");
        for (uint32_t i = 0; i < g_nviews; i++) dump(g_views[i], g_roles[i]);
        g_nviews = 0;
        if (g_npx) {   // the dumps waited for the GPU; one more wait in case none was saved
            VkCommandBuffer cb = vk_sync_one_shot_begin();
            vk_exec_barrier(cb);
            vk_sync_one_shot_end(cb);
            pixel_log();
        }
    }
    if (vk_temporal_first) vk_temporal_present(p);
    g_cur = p->frame + 1;
    g_shot_selected = g_shots && vk_shot_selected(g_shots, g_cur);
}
