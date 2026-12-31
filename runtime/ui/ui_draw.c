// The draw list (see ui_draw.h). doc: docs/dev/reference/ui.md#the-draw-list
//
// Shapes become triangles with per-vertex colours; solid ones sample the atlas's full-coverage corner, so one pipeline
// draws everything. Soft edges are a fringe of triangles whose outer vertices are transparent (anti-aliasing without
// multisampling, and glows with a wider fringe). A command starts where the texture or the clip rectangle changes.
#include "ui_draw.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define UI_PI 3.14159265358979f

uint32_t ui_alpha(uint32_t rgba, float k) {
    float a = (float)(rgba >> 24) * k;
    uint32_t ai = a <= 0 ? 0 : a >= 255 ? 255 : (uint32_t)(a + 0.5f);
    return (rgba & 0xffffffu) | ai << 24;
}

uint32_t ui_mix(uint32_t a, uint32_t b, float t) {
    uint32_t out = 0;
    for (int s = 0; s < 32; s += 8) {
        float x = (float)((a >> s) & 0xff), y = (float)((b >> s) & 0xff);
        out |= (uint32_t)(x + (y - x) * t + 0.5f) << s;
    }
    return out;
}

static int grow(void **p, uint32_t *cap, uint32_t n, size_t size, uint64_t *allocs) {
    if (n <= *cap) return 1;
    uint32_t c = *cap ? *cap : 1024;
    while (c < n) c *= 2;
    void *q = realloc(*p, (size_t)c * size);
    if (!q) return 0;
    *p = q, *cap = c, ++*allocs;
    return 1;
}

void ui_list_begin(UiList *l, uint32_t w, uint32_t h, float zoom) {
    l->nv = l->ni = l->ncmd = 0;
    l->w = w ? w : 1, l->h = h ? h : 1;
    float sx = (float)l->w / UI_VW, sy = (float)l->h / UI_VH;
    l->scale = (sx < sy ? sx : sy) * (zoom > 0 ? zoom : 1.0f);
    l->ox = ((float)l->w - UI_VW * l->scale) * 0.5f, l->oy = ((float)l->h - UI_VH * l->scale) * 0.5f;
    l->tex = OV_TEX_ATLAS;
    ui_clip_none(l);
}

OvList ui_list_view(const UiList *l) {
    OvList o = {l->w, l->h, l->v, l->idx, l->cmd, l->nv, l->ni, l->ncmd, {l->texture[0], l->texture[1]}};
    return o;
}

void ui_list_free(UiList *l) {
    free(l->v), free(l->idx), free(l->cmd);
    memset(l, 0, sizeof *l);
}

void ui_list_textures(UiList *l, const OvTexture *atlas, const OvTexture *image) {
    l->texture[OV_TEX_ATLAS] = atlas, l->texture[OV_TEX_IMAGE] = image;
}

float ui_px(const UiList *l, float v) { return v * l->scale; }
float ui_to_px_x(const UiList *l, float x) { return l->ox + x * l->scale; }
float ui_to_px_y(const UiList *l, float y) { return l->oy + y * l->scale; }
float ui_from_px_x(const UiList *l, float px) { return (px - l->ox) / l->scale; }
float ui_from_px_y(const UiList *l, float py) { return (py - l->oy) / l->scale; }

UiRect ui_screen(const UiList *l) {
    float x0 = ui_from_px_x(l, 0), y0 = ui_from_px_y(l, 0);
    return (UiRect){x0, y0, ui_from_px_x(l, (float)l->w) - x0, ui_from_px_y(l, (float)l->h) - y0};
}

void ui_clip(UiList *l, UiRect r) {
    int32_t x0 = (int32_t)floorf(ui_to_px_x(l, r.x)), y0 = (int32_t)floorf(ui_to_px_y(l, r.y));
    int32_t x1 = (int32_t)ceilf(ui_to_px_x(l, r.x + r.w)), y1 = (int32_t)ceilf(ui_to_px_y(l, r.y + r.h));
    l->clip[0] = x0 < 0 ? 0 : x0, l->clip[1] = y0 < 0 ? 0 : y0;
    l->clip[2] = x1 > (int32_t)l->w ? (int32_t)l->w : x1, l->clip[3] = y1 > (int32_t)l->h ? (int32_t)l->h : y1;
    if (l->clip[2] < l->clip[0]) l->clip[2] = l->clip[0];
    if (l->clip[3] < l->clip[1]) l->clip[3] = l->clip[1];
}

void ui_clip_none(UiList *l) {
    l->clip[0] = l->clip[1] = 0, l->clip[2] = (int32_t)l->w, l->clip[3] = (int32_t)l->h;
}

// Room for nv vertices and ni indices in a command of texture tex; the index of the first new vertex, or -1.
static int64_t reserve(UiList *l, uint32_t nv, uint32_t ni, uint32_t tex) {
    if (l->clip[2] <= l->clip[0] || l->clip[3] <= l->clip[1]) return -1;   // clipped away
    if (!grow((void **)&l->v, &l->cap_v, l->nv + nv, sizeof *l->v, &l->allocs) ||
        !grow((void **)&l->idx, &l->cap_i, l->ni + ni, sizeof *l->idx, &l->allocs))
        return -1;
    OvCmd *c = l->ncmd ? &l->cmd[l->ncmd - 1] : NULL;
    if (!c || c->tex != tex || memcmp(c->clip, l->clip, sizeof c->clip)) {
        if (!grow((void **)&l->cmd, &l->cap_c, l->ncmd + 1, sizeof *l->cmd, &l->allocs)) return -1;
        c = &l->cmd[l->ncmd++];
        c->first = l->ni, c->count = 0, c->tex = tex;
        memcpy(c->clip, l->clip, sizeof c->clip);
    }
    c->count += ni;
    return l->nv;
}

static void vtx(UiList *l, float x, float y, float u, float v, uint32_t rgba) {
    l->v[l->nv++] = (OvVertex){x, y, u, v, rgba};
}

static void tri(UiList *l, uint32_t a, uint32_t b, uint32_t c) {
    l->idx[l->ni++] = a, l->idx[l->ni++] = b, l->idx[l->ni++] = c;
}

// A quad of pixel corners with a colour per corner (top-left, top-right, bottom-right, bottom-left).
static void quad4(UiList *l, float x0, float y0, float x1, float y1, const uint32_t c[4]) {
    int64_t b = reserve(l, 4, 6, OV_TEX_ATLAS);
    if (b < 0) return;
    vtx(l, x0, y0, UI_WHITE_UV, UI_WHITE_UV, c[0]), vtx(l, x1, y0, UI_WHITE_UV, UI_WHITE_UV, c[1]);
    vtx(l, x1, y1, UI_WHITE_UV, UI_WHITE_UV, c[2]), vtx(l, x0, y1, UI_WHITE_UV, UI_WHITE_UV, c[3]);
    tri(l, (uint32_t)b, (uint32_t)b + 1, (uint32_t)b + 2), tri(l, (uint32_t)b, (uint32_t)b + 2, (uint32_t)b + 3);
}

// r in pixels, its edges snapped to whole pixels; 0 when nothing is left.
static int snap(const UiList *l, UiRect r, float out[4]) {
    if (r.w <= 0 || r.h <= 0) return 0;
    float x0 = roundf(ui_to_px_x(l, r.x)), x1 = roundf(ui_to_px_x(l, r.x + r.w));
    float y0 = roundf(ui_to_px_y(l, r.y)), y1 = roundf(ui_to_px_y(l, r.y + r.h));
    if (x1 <= x0) x1 = x0 + 1;
    if (y1 <= y0) y1 = y0 + 1;
    out[0] = x0, out[1] = y0, out[2] = x1, out[3] = y1;
    return 1;
}

void ui_rect(UiList *l, UiRect r, uint32_t rgba) {
    float p[4];
    if ((rgba >> 24) && snap(l, r, p)) quad4(l, p[0], p[1], p[2], p[3], (const uint32_t[4]){rgba, rgba, rgba, rgba});
}

void ui_rect_hgrad(UiList *l, UiRect r, uint32_t left, uint32_t right) {
    float p[4];
    if (snap(l, r, p)) quad4(l, p[0], p[1], p[2], p[3], (const uint32_t[4]){left, right, right, left});
}

void ui_rect_vgrad(UiList *l, UiRect r, uint32_t top, uint32_t bottom) {
    float p[4];
    if (snap(l, r, p)) quad4(l, p[0], p[1], p[2], p[3], (const uint32_t[4]){top, top, bottom, bottom});
}

void ui_quad_px(UiList *l, float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1,
                uint32_t rgba, uint32_t tex) {
    int64_t b = reserve(l, 4, 6, tex);
    if (b < 0) return;
    vtx(l, x0, y0, u0, v0, rgba), vtx(l, x1, y0, u1, v0, rgba), vtx(l, x1, y1, u1, v1, rgba);
    vtx(l, x0, y1, u0, v1, rgba);
    tri(l, (uint32_t)b, (uint32_t)b + 1, (uint32_t)b + 2), tri(l, (uint32_t)b, (uint32_t)b + 2, (uint32_t)b + 3);
}

enum { MAX_POINTS = 256 };

// A convex polygon of pixel points: the solid part, then a fringe `fringe` pixels wide fading to nothing. A fringe of
// one pixel or less straddles the edge (anti-aliasing); a wider one lies outside it (a glow).
static void convex_px(UiList *l, const float *points, int count, uint32_t rgba, float fringe) {
    if (count < 3 || count > MAX_POINTS) return;
    // a point on the one before it is dropped (two arcs that meet, in a bar with round ends): the edge between them has
    // no direction, and its corner would fold over the shape
    float p[2 * MAX_POINTS];
    int n = 0;
    for (int i = 0; i < count; i++) {
        const float *q = &points[2 * i], *was = n ? &p[2 * (n - 1)] : &points[2 * (count - 1)];
        if (fabsf(q[0] - was[0]) + fabsf(q[1] - was[1]) < 0.01f) continue;
        p[2 * n] = q[0], p[2 * n + 1] = q[1], n++;
    }
    if (n < 3) return;
    float area = 0;
    for (int i = 0; i < n; i++) {
        int j = (i + 1) % n;
        area += p[2 * i] * p[2 * j + 1] - p[2 * j] * p[2 * i + 1];
    }
    float side = area >= 0 ? 1.0f : -1.0f;   // the outward normal of an edge (dx, dy) is side * (dy, -dx)
    float nx[MAX_POINTS], ny[MAX_POINTS];
    for (int i = 0; i < n; i++) {
        int j = (i + 1) % n;
        float dx = p[2 * j] - p[2 * i], dy = p[2 * j + 1] - p[2 * i + 1], len = sqrtf(dx * dx + dy * dy);
        if (len > 0) dx /= len, dy /= len;
        nx[i] = side * dy, ny[i] = -side * dx;
    }
    float in = fringe <= 1 ? 0.5f * fringe : 0, out = fringe <= 1 ? 0.5f * fringe : fringe;
    int64_t b = reserve(l, (uint32_t)(2 * n), (uint32_t)(3 * (n - 2) + 6 * n), OV_TEX_ATLAS);
    if (b < 0) return;
    uint32_t clear = rgba & 0xffffffu;
    for (int i = 0; i < n; i++) {   // vertex i: the average of its two edges' normals, scaled to keep the width
        int h = (i + n - 1) % n;
        float mx = (nx[h] + nx[i]) * 0.5f, my = (ny[h] + ny[i]) * 0.5f, d2 = mx * mx + my * my;
        if (d2 > 1e-6f) {
            float k = 1.0f / d2;
            if (k > 100.0f) k = 100.0f;
            mx *= k, my *= k;
        }
        vtx(l, p[2 * i] - mx * in, p[2 * i + 1] - my * in, UI_WHITE_UV, UI_WHITE_UV, rgba);
        vtx(l, p[2 * i] + mx * out, p[2 * i + 1] + my * out, UI_WHITE_UV, UI_WHITE_UV, clear);
    }
    uint32_t s = (uint32_t)b;
    for (int i = 2; i < n; i++) tri(l, s, s + 2 * (uint32_t)(i - 1), s + 2 * (uint32_t)i);
    for (int i = 0; i < n; i++) {
        uint32_t a = s + 2 * (uint32_t)i, c = s + 2 * (uint32_t)((i + 1) % n);
        tri(l, a, c, c + 1), tri(l, a, c + 1, a + 1);
    }
}

void ui_convex(UiList *l, const float *xy, int n, uint32_t rgba, float fringe) {
    float p[2 * MAX_POINTS];
    if (n > MAX_POINTS) return;
    for (int i = 0; i < n; i++) p[2 * i] = ui_to_px_x(l, xy[2 * i]), p[2 * i + 1] = ui_to_px_y(l, xy[2 * i + 1]);
    convex_px(l, p, n, rgba, fringe);
}

// A contour of a rounded rectangle: its points (pixels, clockwise from the top-left arc) and the outward direction at
// each. Contours made with the same `steps` have their points in step, so two of them make a ring.
typedef struct {
    float p[2 * MAX_POINTS], dir[2 * MAX_POINTS];
    int n;
} Contour;

static int arc_steps(float rad) { return rad < 1 ? 1 : rad > 16 ? 8 : (int)(rad / 2) + 1; }

static void contour(Contour *c, float x0, float y0, float x1, float y1, const float radius[4], int steps) {
    float half = (x1 - x0 < y1 - y0 ? x1 - x0 : y1 - y0) * 0.5f;
    c->n = 0;
    for (int k = 0; k < 4; k++) {
        float rad = radius[k] > half ? half : radius[k];
        float cx = k == 0 || k == 3 ? x0 + rad : x1 - rad, cy = k < 2 ? y0 + rad : y1 - rad;
        for (int i = 0; i <= steps; i++, c->n++) {
            float a = UI_PI * (1.0f + 0.5f * (float)k + 0.5f * (float)i / (float)steps);
            float dx = cosf(a), dy = sinf(a);
            c->dir[2 * c->n] = dx, c->dir[2 * c->n + 1] = dy;
            c->p[2 * c->n] = cx + dx * rad, c->p[2 * c->n + 1] = cy + dy * rad;
        }
    }
}

// Joins rings of n vertices each, `rings` of them one after another from vertex `first`, into a closed strip.
static void stitch(UiList *l, uint32_t first, uint32_t n, uint32_t rings) {
    for (uint32_t r = 0; r + 1 < rings; r++)
        for (uint32_t i = 0; i < n; i++) {
            uint32_t j = (i + 1) % n, a = first + r * n + i, b = first + r * n + j;
            tri(l, a, b, b + n), tri(l, a, b + n, a + n);
        }
}

static void px_rect(const UiList *l, UiRect r, float out[4]) {
    out[0] = ui_to_px_x(l, r.x), out[1] = ui_to_px_y(l, r.y);
    out[2] = ui_to_px_x(l, r.x + r.w), out[3] = ui_to_px_y(l, r.y + r.h);
}

void ui_round_rect4(UiList *l, UiRect r, const float radius[4], uint32_t rgba) {
    float b[4], rad[4], most = 0;
    if (r.w <= 0 || r.h <= 0) return;
    px_rect(l, r, b);
    for (int k = 0; k < 4; k++) rad[k] = ui_px(l, radius[k]), most = rad[k] > most ? rad[k] : most;
    Contour c;
    contour(&c, b[0], b[1], b[2], b[3], rad, arc_steps(most));
    convex_px(l, c.p, c.n, rgba, 1.0f);
}

void ui_round_rect(UiList *l, UiRect r, float radius, uint32_t rgba) {
    ui_round_rect4(l, r, (const float[4]){radius, radius, radius, radius}, rgba);
}

void ui_round_border(UiList *l, UiRect r, float radius, float width, uint32_t rgba) {
    float b[4], rad = ui_px(l, radius), w = ui_px(l, width);
    if (r.w <= 0 || r.h <= 0 || !(rgba >> 24)) return;
    px_rect(l, r, b);
    if (w < 1.0f) w = 1.0f;
    float in = rad > w ? rad - w : 0;
    Contour o, i;
    contour(&o, b[0], b[1], b[2], b[3], (const float[4]){rad, rad, rad, rad}, arc_steps(rad));
    contour(&i, b[0] + w, b[1] + w, b[2] - w, b[3] - w, (const float[4]){in, in, in, in}, arc_steps(rad));
    uint32_t n = (uint32_t)o.n, clear = rgba & 0xffffffu;
    int64_t at = reserve(l, 4 * n, 18 * n, OV_TEX_ATLAS);
    if (at < 0) return;
    static const float OFF[4] = {0.5f, -0.5f, 0.5f, -0.5f};   // soft, solid (the outer edge), solid, soft (the inner)
    for (int k = 0; k < 4; k++) {
        const Contour *c = k < 2 ? &o : &i;
        for (uint32_t v = 0; v < n; v++)
            vtx(l, c->p[2 * v] + c->dir[2 * v] * OFF[k], c->p[2 * v + 1] + c->dir[2 * v + 1] * OFF[k], UI_WHITE_UV,
                UI_WHITE_UV, k == 0 || k == 3 ? clear : rgba);
    }
    stitch(l, (uint32_t)at, n, 4);
}

// How far (x, y) is outside a rounded rectangle (negative inside), pixels.
static float outside(const float b[4], float rad, float x, float y) {
    float qx = fabsf(x - (b[0] + b[2]) * 0.5f) - (b[2] - b[0]) * 0.5f + rad;
    float qy = fabsf(y - (b[1] + b[3]) * 0.5f) - (b[3] - b[1]) * 0.5f + rad;
    float ax = qx > 0 ? qx : 0, ay = qy > 0 ? qy : 0, in = qx > qy ? qx : qy;
    return sqrtf(ax * ax + ay * ay) + (in < 0 ? in : 0) - rad;
}

// Rings from the card's edge outwards, each vertex shaded by its distance from the shadow's own shape (the card moved
// down): a blurred edge is the error function of that distance, the blur two standard deviations as CSS has it.
void ui_shadow(UiList *l, UiRect r, float radius, float dy, float blur, uint32_t rgba) {
    enum { RINGS = 9 };
    float b[4], rad = ui_px(l, radius), drop = ui_px(l, dy), sigma = ui_px(l, blur) * 0.5f;
    if (r.w <= 0 || r.h <= 0 || sigma <= 0) return;
    px_rect(l, r, b);
    Contour c;
    contour(&c, b[0], b[1], b[2], b[3], (const float[4]){rad, rad, rad, rad}, arc_steps(rad));
    uint32_t n = (uint32_t)c.n;
    int64_t at = reserve(l, RINGS * n, 6 * n * (RINGS - 1), OV_TEX_ATLAS);
    if (at < 0) return;
    float reach = 2.0f * sigma + fabsf(drop);
    for (int k = 0; k < RINGS; k++)
        for (uint32_t v = 0; v < n; v++) {
            float d = reach * (float)k / (float)(RINGS - 1);
            float x = c.p[2 * v] + c.dir[2 * v] * d, y = c.p[2 * v + 1] + c.dir[2 * v + 1] * d;
            float a = k == RINGS - 1 ? 0 : 0.5f * erfcf(outside(b, rad, x, y - drop) / (sigma * 1.41421356f));
            vtx(l, x, y, UI_WHITE_UV, UI_WHITE_UV, ui_alpha(rgba, a));
        }
    stitch(l, (uint32_t)at, n, RINGS);
}

void ui_polyline(UiList *l, const float *xy, int n, float width, uint32_t rgba) {
    if (n < 2 || n > MAX_POINTS || !(rgba >> 24)) return;
    if (width < 1.0f) rgba = ui_alpha(rgba, width < 0 ? 0 : width), width = 1.0f;
    float p[2 * MAX_POINTS], nx[MAX_POINTS], ny[MAX_POINTS];
    for (int i = 0; i < n; i++) p[2 * i] = ui_to_px_x(l, xy[2 * i]), p[2 * i + 1] = ui_to_px_y(l, xy[2 * i + 1]);
    for (int i = 0; i < n; i++) {   // each point's normal: its two segments' average, scaled to keep the width
        float mx = 0, my = 0;
        for (int k = i - 1; k <= i; k++) {
            if (k < 0 || k + 1 >= n) continue;
            float dx = p[2 * k + 2] - p[2 * k], dy = p[2 * k + 3] - p[2 * k + 1], len = sqrtf(dx * dx + dy * dy);
            if (len > 0) mx += -dy / len, my += dx / len;
        }
        float d2 = mx * mx + my * my;
        if (d2 > 1e-6f) {
            float k = 1.0f / sqrtf(d2);   // the unit average
            float c = sqrtf(d2) * 0.5f;   // at a join: the cosine of half the turn
            mx *= k, my *= k;
            if (i > 0 && i < n - 1) {
                float miter = c > 0.25f ? 1.0f / c : 4.0f;   // a turn sharper than about 150 degrees: cut short
                mx *= miter, my *= miter;
            }
        }
        nx[i] = mx, ny[i] = my;
    }
    float core = (width - 1.0f) * 0.5f, edge = core + 1.0f;
    int64_t b = reserve(l, (uint32_t)(4 * n), (uint32_t)(18 * (n - 1)), OV_TEX_ATLAS);
    if (b < 0) return;
    uint32_t clear = rgba & 0xffffffu;
    for (int i = 0; i < n; i++) {   // across the line: soft, solid, solid, soft
        float x = p[2 * i], y = p[2 * i + 1];
        vtx(l, x + nx[i] * edge, y + ny[i] * edge, UI_WHITE_UV, UI_WHITE_UV, clear);
        vtx(l, x + nx[i] * core, y + ny[i] * core, UI_WHITE_UV, UI_WHITE_UV, rgba);
        vtx(l, x - nx[i] * core, y - ny[i] * core, UI_WHITE_UV, UI_WHITE_UV, rgba);
        vtx(l, x - nx[i] * edge, y - ny[i] * edge, UI_WHITE_UV, UI_WHITE_UV, clear);
    }
    for (int i = 0; i + 1 < n; i++) {
        uint32_t a = (uint32_t)b + 4 * (uint32_t)i, c = a + 4;
        for (uint32_t k = 0; k < 3; k++) tri(l, a + k, c + k, c + k + 1), tri(l, a + k, c + k + 1, a + k + 1);
    }
}

void ui_area(UiList *l, const float *xy, int n, float base, uint32_t top, uint32_t bottom) {
    if (n < 2) return;
    float high = xy[1];
    for (int i = 1; i < n; i++) high = xy[2 * i + 1] < high ? xy[2 * i + 1] : high;
    float span = base - high;
    int64_t b = reserve(l, (uint32_t)(2 * n), (uint32_t)(6 * (n - 1)), OV_TEX_ATLAS);
    if (b < 0) return;
    float by = ui_to_px_y(l, base);
    for (int i = 0; i < n; i++) {   // the colour of a point by its height: the gradient's, exactly, in each triangle
        float x = ui_to_px_x(l, xy[2 * i]), t = span > 0 ? (base - xy[2 * i + 1]) / span : 1.0f;
        vtx(l, x, ui_to_px_y(l, xy[2 * i + 1]), UI_WHITE_UV, UI_WHITE_UV, ui_mix(bottom, top, t < 0 ? 0 : t));
        vtx(l, x, by, UI_WHITE_UV, UI_WHITE_UV, bottom);
    }
    for (int i = 0; i + 1 < n; i++) {
        uint32_t a = (uint32_t)b + 2 * (uint32_t)i;
        tri(l, a, a + 2, a + 3), tri(l, a, a + 3, a + 1);
    }
}

void ui_circle(UiList *l, float cx, float cy, float radius, uint32_t rgba) {
    float p[2 * MAX_POINTS], r = ui_px(l, radius), x = ui_to_px_x(l, cx), y = ui_to_px_y(l, cy);
    int n = r < 4 ? 12 : r > 40 ? 64 : (int)(r * 1.6f);
    for (int i = 0; i < n; i++) {
        float a = 2.0f * UI_PI * (float)i / (float)n;
        p[2 * i] = x + cosf(a) * r, p[2 * i + 1] = y + sinf(a) * r;
    }
    convex_px(l, p, n, rgba, 1.0f);
}

void ui_glow(UiList *l, UiRect r, float spread, uint32_t rgba) {
    float x0 = ui_to_px_x(l, r.x), y0 = ui_to_px_y(l, r.y), x1 = ui_to_px_x(l, r.x + r.w), y1 = ui_to_px_y(l, r.y + r.h);
    const float p[8] = {x0, y0, x1, y0, x1, y1, x0, y1};
    float f = ui_px(l, spread);
    convex_px(l, p, 4, rgba, f > 1.5f ? f : 1.5f);
}

void ui_ellipse_ring(UiList *l, float cx, float cy, float rx0, float ry0, float rx1, float ry1, uint32_t inner,
                     uint32_t outer) {
    enum { N = 64 };
    int64_t b = reserve(l, 2 * N, 6 * N, OV_TEX_ATLAS);
    if (b < 0) return;
    for (int i = 0; i < N; i++) {
        float a = 2.0f * UI_PI * (float)i / N, c = cosf(a), s = sinf(a);
        vtx(l, ui_to_px_x(l, cx + c * rx0), ui_to_px_y(l, cy + s * ry0), UI_WHITE_UV, UI_WHITE_UV, inner);
        vtx(l, ui_to_px_x(l, cx + c * rx1), ui_to_px_y(l, cy + s * ry1), UI_WHITE_UV, UI_WHITE_UV, outer);
    }
    uint32_t s0 = (uint32_t)b;
    for (uint32_t i = 0; i < N; i++) {
        uint32_t a = s0 + 2 * i, c = s0 + 2 * ((i + 1) % N);
        tri(l, a, c, c + 1), tri(l, a, c + 1, a + 1);
    }
}
