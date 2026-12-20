// The block-linear order of NVN textures on the CPU: a GOB is 64 bytes x 8 rows (512 bytes); GOBs stack into blocks
// of 2^tile_h GOBs down and 2^tile_d GOBs deep; blocks fill a row, then rows a slice. Inside a GOB the 16-byte pieces
// come in one of two orders: the Tegra X1's (x5 y2 y1 x4 y0) when the device was made with flag 0x10000, else the
// Switch 2's own (x5 y2 x4 y1 y0: offset bits 5 and 6 exchanged). MTF's device has flags 0 (docs/dev/game/rendering.md):
// the Switch 2 order. Facts from nxnative docs/reference/nvn-objects.md "The Switch 2's order inside a GOB" (MIT, facts
// only); the code is written here. doc: docs/dev/reference/vk-formats.md#block-linear-order
#include <string.h>

#include "vk_int.h"

static inline uint32_t gob_off(uint32_t x, uint32_t y, int x1) {   // x: byte column 0-63, y: row 0-7, x 16-aligned
    if (x1) return (x >> 5 & 1) * 256 + (y >> 1 & 3) * 64 + (x >> 4 & 1) * 32 + (y & 1) * 16;
    return (x >> 5 & 1) * 256 + (y >> 2 & 1) * 128 + (x >> 4 & 1) * 64 + (y >> 1 & 1) * 32 + (y & 1) * 16;
}

typedef struct { uint64_t row, slice, block; uint32_t gx, bh, bd; } Geo;

static Geo geo(const VkSwz *s) {
    uint64_t width = (uint64_t)s->w * s->bpb;
    uint32_t gx = (uint32_t)((width + 63) / 64), gy = (s->h + 7) / 8;
    uint32_t bh = 1u << s->tile_h, bd = 1u << s->tile_d;
    uint32_t by = (gy + bh - 1) / bh;
    Geo g = {0, 0, 512ull << (s->tile_h + s->tile_d), gx, bh, bd};
    g.row = g.block * gx;
    g.slice = g.row * by;
    return g;
}

uint64_t vk_swz_level_bytes(const VkSwz *s) {
    Geo g = geo(s);
    return g.slice * ((s->d + g.bd - 1) / g.bd);
}

static inline uint64_t addr(const Geo *g, uint32_t x, uint32_t y, uint32_t z, int x1) {
    uint32_t gy = y >> 3;
    return (uint64_t)(z / g->bd) * g->slice + (uint64_t)(gy / g->bh) * g->row + (uint64_t)(x >> 6) * g->block +
           (uint64_t)((z % g->bd) * g->bh + gy % g->bh) * 512 + gob_off(x & 63, y & 7, x1);
}

// Switch 2 stores four successive rows of each 16-byte piece in one cache line. Read the line
// together before moving to the next block, which may be many KiB away on large textures.
// doc: docs/dev/reference/vk-formats.md#block-linear-order
static void unpack_four(const Geo *g, const uint8_t *src, uint8_t *dst, uint64_t row) {
    for (uint32_t x = 0; x < g->gx; x++) {
        const uint8_t *p = src + x * g->block;
        uint8_t *d = dst + x * 64;
        for (unsigned y = 0; y < 4; y++) {
            memcpy(d + row * y, p + y * 16, 16);
            memcpy(d + row * y + 16, p + y * 16 + 64, 16);
            memcpy(d + row * y + 32, p + y * 16 + 256, 16);
            memcpy(d + row * y + 48, p + y * 16 + 320, 16);
        }
    }
}

void vk_swz_unpack(const VkSwz *s, const uint8_t *src, uint64_t src_avail, uint8_t *dst, uint64_t row, uint64_t img) {
    Geo g = geo(s);
    uint32_t width = s->w * s->bpb;
    uint32_t bulk = 0;
    if (!s->x1_order && width && !(width & 63) && src_avail >= vk_swz_level_bytes(s)) {
        bulk = s->h & ~3u;
        for (uint32_t z = 0; z < s->d; z++)
            for (uint32_t y = 0; y < bulk; y += 4)
                unpack_four(&g, src + addr(&g, 0, y, z, 0), dst + z * img + y * row, row);
    }
    for (uint32_t z = 0; z < s->d; z++)
        for (uint32_t y = bulk; y < s->h; y++) {
            uint8_t *d = dst + z * img + y * row;
            uint32_t x = 0;
            uint64_t a = addr(&g, 0, y, z, s->x1_order);
            uint32_t second = s->x1_order ? 32 : 64;
            // A complete GOB row has four 16-byte pieces. Only the block address changes across the level.
            for (; width - x >= 64 && a <= src_avail && src_avail - a >= 256 + second + 16; x += 64, a += g.block) {
                memcpy(d + x, src + a, 16);
                memcpy(d + x + 16, src + a + second, 16);
                memcpy(d + x + 32, src + a + 256, 16);
                memcpy(d + x + 48, src + a + 256 + second, 16);
            }
            for (; x < width; x += 16) {
                uint64_t a = addr(&g, x, y, z, s->x1_order);
                uint32_t n = width - x < 16 ? width - x : 16;
                if (a + n <= src_avail) memcpy(d + x, src + a, n);
                else memset(d + x, 0, n);   // storage cut short: zeros, as unwritten memory reads
            }
        }
}

void vk_swz_pack(const VkSwz *s, uint8_t *dst, uint64_t dst_avail, const uint8_t *src, uint64_t row, uint64_t img) {
    Geo g = geo(s);
    uint32_t width = s->w * s->bpb;
    for (uint32_t z = 0; z < s->d; z++)
        for (uint32_t y = 0; y < s->h; y++) {
            const uint8_t *p = src + z * img + y * row;
            for (uint32_t x = 0; x < width; x += 16) {
                uint64_t a = addr(&g, x, y, z, s->x1_order);
                uint32_t n = width - x < 16 ? width - x : 16;
                if (a + n <= dst_avail) memcpy(dst + a, p + x, n);
            }
        }
}
