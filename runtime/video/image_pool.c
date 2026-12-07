// Decoder image pools: the table, the pictures' storage and the reads. doc: docs/dev/reference/movies.md#image-pools
#include "image_pool.h"

#include <stdio.h>
#include <string.h>

#include "dispatch.h"
#include "platform/platform.h"

#define MAX_POOLS 256

static PlatMutex g_lock;
static VidPool g_pools[MAX_POOLS];
static uint8_t g_used[MAX_POOLS];
static uint32_t g_next_handle = 0x10000;   // native image handles: ours, from here up (never 0)

static uint64_t round_up(uint64_t v, uint64_t a) { return (v + a - 1) / a * a; }
static uint32_t nv12_pitch(uint32_t w) { return (w + 1) & ~1u; }   // Cb Cr pairs: an even number of bytes a row

uint64_t vpool_image_size(uint32_t w, uint32_t h, uint32_t format) {
    if (!w || !h) return 0;
    switch (format) {
    case VFMT_RGBA: return round_up((uint64_t)w * 4 * h, VPOOL_ALIGN);
    case VFMT_NV12:
    case VFMT_NV12_ALT: return round_up((uint64_t)nv12_pitch(w) * (h + (h + 1) / 2), VPOOL_ALIGN);
    default: return 0;
    }
}

int vpool_add(VidPool *p) {
    plat_mutex_lock(&g_lock);
    for (int i = 0; i < MAX_POOLS; i++)
        if (!g_used[i]) {
            p->image_handle = g_next_handle;
            g_next_handle += p->count ? p->count : 1;
            g_pools[i] = *p, g_used[i] = 1;
            plat_mutex_unlock(&g_lock);
            return 1;
        }
    plat_mutex_unlock(&g_lock);
    return 0;
}

void vpool_remove(uint32_t image_handle) {
    plat_mutex_lock(&g_lock);
    for (int i = 0; i < MAX_POOLS; i++)
        if (g_used[i] && g_pools[i].image_handle == image_handle) g_used[i] = 0;
    plat_mutex_unlock(&g_lock);
}

int vpool_find(uint32_t image_handle, VidPool *out, uint32_t *index) {
    plat_mutex_lock(&g_lock);
    for (int i = 0; i < MAX_POOLS; i++) {
        const VidPool *p = &g_pools[i];
        if (g_used[i] && image_handle >= p->image_handle && image_handle - p->image_handle < p->count) {
            *out = *p, *index = image_handle - p->image_handle;
            plat_mutex_unlock(&g_lock);
            return 1;
        }
    }
    plat_mutex_unlock(&g_lock);
    return 0;
}

int vpool_count(void) {
    int n = 0;
    plat_mutex_lock(&g_lock);
    for (int i = 0; i < MAX_POOLS; i++) n += g_used[i];
    plat_mutex_unlock(&g_lock);
    return n;
}

int vpool_matrix(const VdecPicture *pic) {
    switch (pic->colour) {
    case 1:
    case 3: return 601;            // VP9 CS_BT_601, CS_SMPTE_170
    case 2: return 709;            // CS_BT_709
    case 0: return pic->h >= 720 ? 709 : 601;
    default: return 0;
    }
}

static uint8_t clamp8(int v) { return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v); }

// Coefficients in 8.8 fixed point, from the standard matrices: limited range scales Y by 255/219 and the chroma by
// 255/224; BT.709 Kr 0.2126 Kb 0.0722, BT.601 Kr 0.299 Kb 0.114.
uint32_t vpool_yuv_to_rgba(int y, int cb, int cr, int matrix, int full_range) {
    static const int K[2][2][5] = {
        // {Y scale, Cr to R, Cb to G, Cr to G, Cb to B}
        {{298, 409, 100, 208, 516}, {256, 359, 88, 183, 454}},   // BT.601 limited, full
        {{298, 459, 55, 136, 541}, {256, 403, 48, 120, 475}},    // BT.709 limited, full
    };
    const int *k = K[matrix == 709][full_range != 0];
    int c = (full_range ? y : y - 16) * k[0], u = cb - 128, v = cr - 128;
    uint8_t r = clamp8((c + k[1] * v + 128) >> 8);
    uint8_t g = clamp8((c - k[2] * u - k[3] * v + 128) >> 8);
    uint8_t b = clamp8((c + k[4] * u + 128) >> 8);
    return r | (uint32_t)g << 8 | (uint32_t)b << 16 | 0xff000000u;
}

static uint8_t *image(const VidPool *p, uint32_t index) {
    return (uint8_t *)(uintptr_t)(p->mem + (uint64_t)index * p->image_size);
}

static void (*g_write_hook)(uint64_t addr, uint64_t size);
void vpool_set_write_hook(void (*fn)(uint64_t addr, uint64_t size)) { g_write_hook = fn; }

static void write_image(const VidPool *p, uint32_t index, const VdecPicture *pic);
void vpool_write(const VidPool *p, uint32_t index, const VdecPicture *pic) {
    write_image(p, index, pic);
    if (g_write_hook) g_write_hook((uint64_t)(uintptr_t)image(p, index), p->image_size);
}

static void write_image(const VidPool *p, uint32_t index, const VdecPicture *pic) {
    if (index >= p->count) rt_fatal("video: image %u of a pool of %u", index, p->count);
    if (pic->w > p->w || pic->h > p->h)
        rt_fatal("video: a %ux%u picture for a pool of %ux%u images (the console's answer is not known)", pic->w,
                 pic->h, p->w, p->h);
    uint8_t *o = image(p, index);
    uint32_t cw = (pic->w + 1) / 2, ch = (pic->h + 1) / 2;
    if (p->format == VFMT_RGBA) {
        int m = vpool_matrix(pic);
        if (!m) rt_fatal("video: VP9 colour space %d (not in the game's movies)", pic->colour);
        uint64_t pitch = (uint64_t)p->w * 4;
        for (uint32_t y = 0; y < pic->h; y++) {
            const uint8_t *ly = pic->plane[0] + (size_t)y * pic->stride[0];
            const uint8_t *u = pic->plane[1] + (size_t)(y / 2) * pic->stride[1];
            const uint8_t *v = pic->plane[2] + (size_t)(y / 2) * pic->stride[2];
            uint32_t *row = (uint32_t *)(void *)(o + y * pitch);
            for (uint32_t x = 0; x < pic->w; x++) row[x] = vpool_yuv_to_rgba(ly[x], u[x / 2], v[x / 2], m, pic->full_range);
        }
        return;
    }
    uint32_t pitch = nv12_pitch(p->w);
    for (uint32_t y = 0; y < pic->h; y++) memcpy(o + (size_t)y * pitch, pic->plane[0] + (size_t)y * pic->stride[0], pic->w);
    uint8_t *uv = o + (size_t)pitch * p->h;
    for (uint32_t y = 0; y < ch; y++) {
        const uint8_t *u = pic->plane[1] + (size_t)y * pic->stride[1], *v = pic->plane[2] + (size_t)y * pic->stride[2];
        uint8_t *row = uv + (size_t)y * pitch;
        for (uint32_t x = 0; x < cw; x++) row[2 * x] = u[x], row[2 * x + 1] = v[x];
    }
}

static int fits(const VidPool *p, uint32_t index, uint32_t x, uint32_t y, uint32_t w, uint32_t h, char *why, size_t cap) {
    if (index >= p->count) return snprintf(why, cap, "image %u of a pool of %u", index, p->count), 0;
    if ((uint64_t)x + w > p->w || (uint64_t)y + h > p->h)
        return snprintf(why, cap, "region %u,%u %ux%u outside a %ux%u image", x, y, w, h, p->w, p->h), 0;
    return 1;
}

int vpool_read_nv12(const VidPool *p, uint32_t index, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint8_t *luma,
                    uint64_t luma_pitch, uint64_t luma_size, uint8_t *chroma, uint64_t chroma_pitch,
                    uint64_t chroma_size, char *why, size_t cap) {
    if (!fits(p, index, x, y, w, h, why, cap)) return 0;
    if (p->format != VFMT_NV12 && p->format != VFMT_NV12_ALT)
        return snprintf(why, cap, "an NV12 read of a pool of output format %u", p->format), 0;
    if ((x | y) & 1) return snprintf(why, cap, "an NV12 region at an odd position %u,%u", x, y), 0;
    uint32_t ch = (h + 1) / 2, cwb = (w + 1) & ~1u;
    if (luma_pitch < w || chroma_pitch < cwb || (h && (luma_pitch * (h - 1) + w > luma_size ||
                                                        chroma_pitch * (ch - 1) + cwb > chroma_size)))
        return snprintf(why, cap, "planes too small: luma %llu (pitch %llu), chroma %llu (pitch %llu) for %ux%u",
                        (unsigned long long)luma_size, (unsigned long long)luma_pitch,
                        (unsigned long long)chroma_size, (unsigned long long)chroma_pitch, w, h), 0;
    const uint8_t *src = image(p, index);
    uint32_t pitch = nv12_pitch(p->w);
    for (uint32_t r = 0; r < h; r++) memcpy(luma + r * luma_pitch, src + (size_t)(y + r) * pitch + x, w);
    const uint8_t *uv = src + (size_t)pitch * p->h;
    for (uint32_t r = 0; r < ch; r++) memcpy(chroma + r * chroma_pitch, uv + (size_t)(y / 2 + r) * pitch + x, cwb);
    if (g_write_hook && h) {
        g_write_hook((uint64_t)(uintptr_t)luma, luma_pitch * (h - 1) + w);
        g_write_hook((uint64_t)(uintptr_t)chroma, chroma_pitch * (ch - 1) + cwb);
    }
    return 1;
}

int vpool_read_rgba(const VidPool *p, uint32_t index, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint8_t *dst,
                    uint64_t pitch, uint64_t size, char *why, size_t cap) {
    if (!fits(p, index, x, y, w, h, why, cap)) return 0;
    if (p->format != VFMT_RGBA) return snprintf(why, cap, "an RGBA read of a pool of output format %u", p->format), 0;
    if (pitch < (uint64_t)w * 4 || (h && pitch * (h - 1) + (uint64_t)w * 4 > size))
        return snprintf(why, cap, "buffer too small: %llu bytes (pitch %llu) for %ux%u", (unsigned long long)size,
                        (unsigned long long)pitch, w, h), 0;
    const uint8_t *src = image(p, index);
    for (uint32_t r = 0; r < h; r++) memcpy(dst + r * pitch, src + ((size_t)(y + r) * p->w + x) * 4, (size_t)w * 4);
    if (g_write_hook && h) g_write_hook((uint64_t)(uintptr_t)dst, pitch * (h - 1) + (uint64_t)w * 4);
    return 1;
}
