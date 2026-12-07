// Storage size, alignment and per-level offsets of NVN textures (block-linear layout: one GOB is 64 bytes x 8 rows).
// doc: docs/dev/reference/nvn-objects.md#texture-storage
//
// Ported from mkw-recomp runtime/gfx/nvn/tex/nvn_tex.c @ 6de36c19aea8e8818a0b20ae403e7e72a40a162a (MIT, Copyright (c)
// 2026 Adria), itself from MacNativeGames d2r_gfx gfx/nvn/nvn_tex.c @ b75be8cf (MIT, Copyright (c) 2026 jhaizhou),
// based on deko3d source/dk_image.cpp. Changes: our names; the MINIMAL_LAYOUT comparison is always on (mkw's default);
// the packaged layout comes from the driver's builder field. The deko3d notice, as the license asks:
//
// Copyright (C) 2018-2020 fincs
//
// This software is provided 'as-is', without any express or implied
// warranty.  In no event will the authors be held liable for any
// damages arising from the use of this software.
//
// Permission is granted to anyone to use this software for any
// purpose, including commercial applications, and to alter it and
// redistribute it freely, subject to the following restrictions:
//
// 1. The origin of this software must not be misrepresented; you
//    must not claim that you wrote the original software. If you use
//    this software in a product, an acknowledgment in the product
//    documentation would be appreciated but is not required.
// 2. Altered source versions must be plainly marked as such, and
//    must not be misrepresented as being the original software.
// 3. This notice may not be removed or altered from any source
//    distribution.
#include "nvn_layout.h"

typedef struct { uint8_t bpb, bw, bh; } Fmt;   // bytes per block, block width and height (1 x 1 when uncompressed)

// NVNformat -> block size. ASTC 0x79-0x94 (14 block sizes, linear and sRGB), BCn 0x41-0x50, the rest by ranges.
static const struct { uint8_t lo, hi, bpb; } RANGES[] = {
    {0x01, 0x04, 1}, {0x05, 0x09, 2}, {0x0A, 0x0C, 4}, {0x0D, 0x10, 2}, {0x11, 0x15, 4}, {0x16, 0x18, 8},
    {0x19, 0x1C, 3}, {0x1D, 0x21, 6}, {0x22, 0x24, 12}, {0x25, 0x28, 4}, {0x29, 0x2D, 8}, {0x2E, 0x30, 16},
    {0x31, 0x31, 1}, {0x32, 0x32, 2}, {0x33, 0x35, 4}, {0x36, 0x36, 8}, {0x37, 0x38, 4}, {0x39, 0x3C, 2},
    {0x3D, 0x40, 4}, {0x51, 0x52, 1}, {0x53, 0x54, 2}, {0x55, 0x56, 4}, {0x57, 0x58, 2}, {0x59, 0x5A, 4},
    {0x5B, 0x5C, 8}, {0x5D, 0x5E, 3}, {0x5F, 0x60, 6}, {0x61, 0x62, 12}, {0x63, 0x64, 4}, {0x65, 0x66, 8},
    {0x67, 0x68, 16}, {0x69, 0x6C, 4}, {0x6D, 0x70, 4}, {0x71, 0x75, 8}, {0x76, 0x78, 16}, {0x95, 0x98, 2},
    {0x99, 0x9C, 4},
};
static const uint8_t ASTC[14][2] = {{4, 4}, {5, 4}, {5, 5}, {6, 5}, {6, 6}, {8, 5}, {8, 6},
                                    {8, 8}, {10, 5}, {10, 6}, {10, 8}, {10, 10}, {12, 10}, {12, 12}};

static Fmt fmt_of(int f) {
    if (f >= 0x79 && f <= 0x94) {
        int k = (f - 0x79) % 14;
        return (Fmt){16, ASTC[k][0], ASTC[k][1]};
    }
    if (f >= 0x41 && f <= 0x50) {   // BC1-BC7: 4x4 blocks of 8 (BC1, BC4) or 16 bytes
        int b8 = f <= 0x42 || f == 0x45 || f == 0x46 || f == 0x49 || f == 0x4A;
        return (Fmt){b8 ? 8 : 16, 4, 4};
    }
    for (unsigned i = 0; i < sizeof RANGES / sizeof *RANGES; i++)
        if (f >= RANGES[i].lo && f <= RANGES[i].hi) return (Fmt){RANGES[i].bpb, 1, 1};
    return (Fmt){0, 1, 1};
}

int nvn_format_bpb(int f, int *bw, int *bh) {
    Fmt t = fmt_of(f);
    if (bw) *bw = t.bw;
    if (bh) *bh = t.bh;
    return t.bpb;
}

int nvn_layout_is_linear(const NvnTexDesc *d) { return (d->flags & (NVN_TEX_FLAG_LINEAR | NVN_TEX_FLAG_LINEAR_RT)) != 0; }

static uint32_t mip(uint32_t s, unsigned l) { return (s >> l) ? (s >> l) : 1; }
static uint32_t blk(uint32_t s, uint32_t b) { return (s + b - 1) / b; }
static unsigned pick_tile(uint32_t gobs) { return gobs >= 16 ? 4 : gobs >= 8 ? 3 : gobs >= 4 ? 2 : gobs >= 2 ? 1 : 0; }
static unsigned adj_tile(unsigned shift, uint32_t unit, uint32_t dim) {
    if (!shift) return 0;
    uint32_t x = unit << (shift - 1);
    if (x >= dim)
        while (--shift) {
            x >>= 1;
            if (x < dim) break;
        }
    return shift;
}

// Dimensions per NVNtextureTarget: 1D 0, 2D 1, 3D 2, 1D_ARRAY 3, 2D_ARRAY 4, MS 5, MS_ARRAY 6, RECTANGLE 7, CUBE 8,
// CUBE_ARRAY 9, BUFFER 10. dpl: dimensions per layer; a 1D array keeps its layer count in height.
static void shape(const NvnTexDesc *d, unsigned *dpl, int *layered, uint32_t *w, uint32_t *h, uint32_t *z) {
    *w = d->width, *h = d->height, *z = d->depth, *layered = 0;
    switch (d->target) {
    case 0: *dpl = 1, *h = 1, *z = 1; break;
    case 3: *dpl = 1, *z = d->height, *h = 1, *layered = 1; break;
    case 2: *dpl = 3; break;
    case 4: case 6: *dpl = 2, *layered = 1; break;
    case 8: *dpl = 2, *z = 6, *layered = 1; break;
    case 9: *dpl = 2, *layered = 1; break;
    default: *dpl = 2, *z = 1; break;
    }
    if (!*z) *z = 1;
}

static void samples_xy(int s, uint32_t *sx, uint32_t *sy) {
    *sx = s == 2 || s == 4 ? 2 : s == 8 ? 4 : 1;
    *sy = s == 4 || s == 8 ? 2 : 1;
}

typedef struct { unsigned dpl; int layered; uint32_t w, h, z; Fmt t; } Shape;

static Shape shape_of(const NvnTexDesc *d) {
    Shape s;
    shape(d, &s.dpl, &s.layered, &s.w, &s.h, &s.z);
    s.t = fmt_of(d->format);
    return s;
}

static uint64_t level_offset(const NvnTexDesc *d, const Shape *s, unsigned level, unsigned th0, unsigned td0) {
    uint32_t sx, sy;
    samples_xy(d->samples, &sx, &sy);
    uint64_t off = 0;
    for (unsigned i = 0; i < level; i++) {
        uint32_t lw = blk(mip(s->w * sx, i), s->t.bw);
        uint32_t lh = s->dpl >= 2 ? blk(mip(s->h * sy, i), s->t.bh) : 1;
        uint32_t ld = s->dpl >= 3 ? mip(s->z, i) : 1;
        unsigned th = adj_tile(th0, 8, lh), td = adj_tile(td0, 1, ld);
        uint32_t wg = (lw * s->t.bpb + 63) / 64, hg = (lh + 7) / 8;
        uint64_t ht = (hg + (1u << th) - 1) >> th, dt = (ld + (1u << td) - 1) >> td;
        off += (uint64_t)wg * ht * dt << (9 + th + td);
    }
    return off;
}

static uint64_t layer_bytes(const NvnTexDesc *d, const Shape *s, unsigned th, unsigned td) {
    uint64_t ls = level_offset(d, s, d->levels ? d->levels : 1, th, td);
    if (s->layered) {   // layers start at the block alignment of the first level
        uint32_t hh = blk(s->h, s->t.bh);
        while (th && hh <= (8u << (th - 1))) th--;
        while (td && s->z <= (1u << (td - 1))) td--;
        uint64_t a = 1ull << (th + td + 9);
        ls = (ls + a - 1) & ~(a - 1);
    }
    return ls;
}

// The block height/depth of level 0: the packaged layout's when the texture came packaged, else the driver's choice
// from 1.5 x the height in GOB rows (NVN truncates before choosing the power of two).
static void choose_tiles(const NvnTexDesc *d, const Shape *s, unsigned *th, unsigned *td) {
    uint32_t sx, sy;
    samples_xy(d->samples, &sx, &sy);
    *th = *td = 0;
    if (d->has_pkg) {
        if (s->dpl >= 2) *th = d->pkg_byte0 & 0xF;
        if (s->dpl == 3) *td = d->pkg_byte0 >> 4;
    } else if (s->dpl == 2) {
        uint32_t ah = blk(s->h * sy, s->t.bh);
        *th = pick_tile((ah + ah / 2) / 8);
    } else if (s->dpl == 3) {
        *td = pick_tile(s->z + s->z / 2);
    }
}

void nvn_layout(const NvnTexDesc *d, NvnLayout *o) {
    Shape s = shape_of(d);
    *o = (NvnLayout){.bpb = s.t.bpb, .layers = s.layered ? s.z : 1, .align = 512};
    if (!s.t.bpb) return;
    if (d->target == 10) {   // buffer texture
        o->layer_size = o->size = (uint64_t)s.t.bpb * d->width;
        o->align = s.t.bpb == 12 ? 4 : s.t.bpb;
        return;
    }
    if (nvn_layout_is_linear(d)) {   // pitch storage: rows of the given stride (pixel rows, also when compressed)
        o->linear = 1;
        o->align = (d->flags & NVN_TEX_FLAG_LINEAR_RT) ? 128 : 32;
        uint32_t stride = d->stride ? d->stride : (uint32_t)((blk(s.w, s.t.bw) * s.t.bpb + o->align - 1) & ~(o->align - 1));
        o->layer_size = o->size = (uint64_t)stride * s.h;
        return;
    }
    unsigned th, td;
    choose_tiles(d, &s, &th, &td);
    uint64_t ls = layer_bytes(d, &s, th, td);
    if ((d->flags & NVN_TEX_FLAG_MINIMAL_LAYOUT) && !d->has_pkg) {   // one-GOB blocks when they are smaller
        uint64_t minimal = layer_bytes(d, &s, 0, 0);
        if (minimal != ls) th = td = 0, ls = minimal;
    }
    o->tile_h = (uint8_t)th, o->tile_d = (uint8_t)td;
    o->layer_size = ls;
    o->size = s.layered ? ls * s.z : ls;
}

uint64_t nvn_layout_level_offset(const NvnTexDesc *d, unsigned level) {
    Shape s = shape_of(d);
    if (!s.t.bpb || nvn_layout_is_linear(d) || d->target == 10) return 0;
    NvnLayout L;
    nvn_layout(d, &L);
    return level_offset(d, &s, level, L.tile_h, L.tile_d);
}

void nvn_layout_level_tiles(const NvnTexDesc *d, unsigned level, unsigned *tile_h, unsigned *tile_d) {
    Shape s = shape_of(d);
    uint32_t sx, sy;
    samples_xy(d->samples, &sx, &sy);
    NvnLayout L;
    nvn_layout(d, &L);
    uint32_t lh = s.dpl >= 2 ? blk(mip(s.h * sy, level), s.t.bh) : 1;
    uint32_t ld = s.dpl >= 3 ? mip(s.z, level) : 1;
    *tile_h = adj_tile(L.tile_h, 8, lh);
    *tile_d = adj_tile(L.tile_d, 1, ld);
}
