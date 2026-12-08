// The CPU's drawing of an overlay list (see ui_raster.h). doc: docs/dev/reference/ui.md#the-cpu-rasteriser
#include "ui_raster.h"

#include <math.h>

typedef struct {
    float x, y, u, v, c[4];
} V;

static V vertex(const OvVertex *o) {
    V r = {o->x, o->y, o->u, o->v, {0}};
    for (int k = 0; k < 4; k++) r.c[k] = (float)((o->rgba >> (8 * k)) & 0xff) / 255.0f;
    return r;
}

// Texture t at (u, v), filtered as the GPU's linear sampler with clamp-to-edge does: out = RGBA 0..1.
static void sample(const OvTexture *t, float u, float v, float out[4]) {
    if (!t || !t->pixels) {
        out[0] = out[1] = out[2] = out[3] = 1;
        return;
    }
    float x = u * (float)t->w - 0.5f, y = v * (float)t->h - 0.5f;
    int x0 = (int)floorf(x), y0 = (int)floorf(y);
    float fx = x - (float)x0, fy = y - (float)y0;
    float acc[4] = {0};
    for (int j = 0; j < 2; j++)
        for (int i = 0; i < 2; i++) {
            int xi = x0 + i, yi = y0 + j;
            xi = xi < 0 ? 0 : xi >= (int)t->w ? (int)t->w - 1 : xi;
            yi = yi < 0 ? 0 : yi >= (int)t->h ? (int)t->h - 1 : yi;
            float k = (i ? fx : 1 - fx) * (j ? fy : 1 - fy);
            const uint8_t *p = t->pixels + ((uint64_t)yi * t->w + (uint64_t)xi) * t->bpp;
            for (int c = 0; c < 4; c++) acc[c] += k * (float)p[t->bpp == 1 ? 0 : c] / 255.0f;
        }
    for (int c = 0; c < 4; c++) out[c] = acc[c];
}

static float edge(const V *a, const V *b, float x, float y) { return (b->x - a->x) * (y - a->y) - (b->y - a->y) * (x - a->x); }

// The top-left rule for clockwise triangles in y-down pixels: a pixel centre exactly on an edge belongs to the
// triangle only when the edge is a top edge (horizontal, going right) or a left edge (going up).
static int owns(const V *a, const V *b) { return (a->y == b->y && b->x > a->x) || b->y < a->y; }

static void triangle(const V *a, const V *b, const V *c, const OvTexture *tex, int coverage, const int32_t clip[4],
                     uint8_t *rgb, uint64_t stride) {
    float area = edge(a, b, c->x, c->y);
    if (area == 0) return;
    if (area < 0) {   // made clockwise (positive area in y-down pixels)
        const V *t = b;
        b = c, c = t, area = -area;
    }
    float fx0 = fminf(a->x, fminf(b->x, c->x)), fx1 = fmaxf(a->x, fmaxf(b->x, c->x));
    float fy0 = fminf(a->y, fminf(b->y, c->y)), fy1 = fmaxf(a->y, fmaxf(b->y, c->y));
    int x0 = (int)floorf(fx0), x1 = (int)ceilf(fx1), y0 = (int)floorf(fy0), y1 = (int)ceilf(fy1);
    x0 = x0 < clip[0] ? clip[0] : x0, y0 = y0 < clip[1] ? clip[1] : y0;
    x1 = x1 > clip[2] ? clip[2] : x1, y1 = y1 > clip[3] ? clip[3] : y1;
    int o0 = owns(b, c), o1 = owns(c, a), o2 = owns(a, b);
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++) {
            float px = (float)x + 0.5f, py = (float)y + 0.5f;
            float w0 = edge(b, c, px, py), w1 = edge(c, a, px, py), w2 = edge(a, b, px, py);
            if (w0 < 0 || w1 < 0 || w2 < 0 || (w0 == 0 && !o0) || (w1 == 0 && !o1) || (w2 == 0 && !o2)) continue;
            w0 /= area, w1 /= area, w2 /= area;
            float col[4], t[4];
            for (int k = 0; k < 4; k++) col[k] = a->c[k] * w0 + b->c[k] * w1 + c->c[k] * w2;
            sample(tex, a->u * w0 + b->u * w1 + c->u * w2, a->v * w0 + b->v * w1 + c->v * w2, t);
            float alpha = coverage ? col[3] * t[0] : col[3] * t[3];
            uint8_t *d = rgb + (uint64_t)y * stride + (uint64_t)x * 3;
            for (int k = 0; k < 3; k++) {
                float s = coverage ? col[k] : col[k] * t[k];
                float v = s * alpha + (float)d[k] / 255.0f * (1 - alpha);
                d[k] = (uint8_t)(v <= 0 ? 0 : v >= 1 ? 255 : v * 255.0f + 0.5f);
            }
        }
}

void ui_raster(const OvList *l, uint8_t *rgb, uint32_t w, uint32_t h, uint64_t stride) {
    float sx = (float)w / (float)(l->w ? l->w : 1), sy = (float)h / (float)(l->h ? l->h : 1);
    for (uint32_t ci = 0; ci < l->ncmd; ci++) {
        const OvCmd *cmd = &l->cmd[ci];
        int32_t clip[4] = {(int32_t)floorf((float)cmd->clip[0] * sx), (int32_t)floorf((float)cmd->clip[1] * sy),
                           (int32_t)ceilf((float)cmd->clip[2] * sx), (int32_t)ceilf((float)cmd->clip[3] * sy)};
        clip[0] = clip[0] < 0 ? 0 : clip[0], clip[1] = clip[1] < 0 ? 0 : clip[1];
        clip[2] = clip[2] > (int32_t)w ? (int32_t)w : clip[2], clip[3] = clip[3] > (int32_t)h ? (int32_t)h : clip[3];
        const OvTexture *tex = cmd->tex < OV_TEXTURES ? l->tex[cmd->tex] : NULL;
        for (uint32_t i = 0; i + 2 < cmd->count + 0u && cmd->first + i + 2 < l->ni; i += 3) {
            V v[3];
            for (int k = 0; k < 3; k++) {
                v[k] = vertex(&l->v[l->idx[cmd->first + i + (uint32_t)k]]);
                v[k].x *= sx, v[k].y *= sy;
            }
            triangle(&v[0], &v[1], &v[2], tex, cmd->tex == OV_TEX_ATLAS, clip, rgb, stride);
        }
    }
}
