// The menu's glyphs (see ui_font.h). doc: docs/dev/reference/ui.md#text
//
// Each glyph is rasterised once per size and weight into a 2048 x 2048 coverage atlas packed in shelves (rows of
// similar height), with a pixel of space around it so filtering never reads a neighbour. When the atlas or the glyph
// table is full, both start again (the epoch changes: the overlay uploads the whole atlas once more). Bold, but for
// the menu's own bold face, is the
// outline pushed outwards along each point's bisector before rasterising (FreeType's emboldening, written from its
// description: the left edge stays, the advance grows by the strength).
#include "ui_font.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/log.h"
#include "platform/platform.h"
#include "services/pl_buttons.h"
#include "services/pl_fonts.h"
#include "stb_truetype.h"
#include "ui_draw.h"
#include "ui_strings.h"

enum { SLOTS = 16384, MAX_GLYPHS = 12288, SHELVES = 256, KERN_SLOTS = 4096, TEXT_FACES = UI_FACE_KO + 1 };

typedef struct {
    uint8_t *data;
    uint64_t size;
    stbtt_fontinfo info;
    int tried, ok;
} Face;

typedef struct {
    uint64_t key;
    int32_t glyph;   // index into g.glyphs; -1: looked for and missing
} Slot;

typedef struct {
    uint16_t y, h, x;
} Shelf;

static struct {
    int open;
    char dir[1100];
    Face face[UI_FACES];
    PlButtonMap *map;
    uint8_t chain[TEXT_FACES];   // the text fonts in the order the language prefers
    int plain;                     // the menu's texts are set in the standard font (Russian)
    UiFace ellipsis;
    uint8_t *pixels;
    uint64_t band[UI_ATLAS / OV_BAND];
    OvTexture tex;
    Slot slot[SLOTS];
    UiGlyph glyphs[MAX_GLYPHS];
    int nglyphs;
    Shelf shelf[SHELVES];
    int nshelves;
    uint16_t next_y;
    struct { uint64_t key; int16_t kern; } kern[KERN_SLOTS];
    uint64_t rasterised, resets;
} g;

static const char *const FILES[UI_FACES] = {"standard.ttf", "chinese-simplified.otf", "chinese-simplified-ext.ttf",
                                            "chinese-traditional.otf", "korean.otf", "buttons.ttf",
                                            "menu-regular.ttf", "menu-bold.ttf", "menu-display.ttf"};

static int face_load(int f) {
    Face *x = &g.face[f];
    if (x->tried) return x->ok;
    x->tried = 1;
    char path[1200];
    snprintf(path, sizeof path, "%s/%s", g.dir, FILES[f]);
    x->data = plat_file_read(path, &x->size);
    int off = x->data ? stbtt_GetFontOffsetForIndex(x->data, 0) : -1;
    x->ok = off >= 0 && stbtt_InitFont(&x->info, x->data, off);
    if (!x->ok) rt_log("ui: the font %s could not be read: its characters come from another font, or are not "
                       "shown when none has them", path);
    return x->ok;
}

// Clears the atlas and the glyph table: everything is rasterised again as it is drawn.
static void atlas_reset(void) {
    memset(g.pixels, 0, (size_t)UI_ATLAS * UI_ATLAS);
    for (int y = 0; y < 4; y++) memset(g.pixels + (size_t)y * UI_ATLAS, 255, 4);   // the full-coverage corner
    memset(g.slot, 0, sizeof g.slot);
    memset(g.kern, 0, sizeof g.kern);
    g.nglyphs = 0, g.nshelves = 0, g.next_y = 4;
    g.tex.epoch++, g.tex.version++;
    for (int b = 0; b < UI_ATLAS / OV_BAND; b++) g.band[b] = g.tex.version;
}

int ui_fonts_open(char *why, size_t cap) {
    if (g.open) return 1;
    pl_fonts_dir(g.dir, sizeof g.dir);
    if (!g.dir[0]) return snprintf(why, cap, "no font folder (the font-dir option, or fonts/ beside the program)"), 0;
    if (!face_load(UI_FACE_STANDARD)) return snprintf(why, cap, "%s/standard.ttf cannot be read", g.dir), 0;
    g.pixels = malloc((size_t)UI_ATLAS * UI_ATLAS);
    g.map = calloc(1, sizeof *g.map);
    if (!g.pixels || !g.map) return snprintf(why, cap, "out of memory"), 0;
    g.tex = (OvTexture){UI_ATLAS, UI_ATLAS, 1, g.pixels, 0, 0, g.band};
    atlas_reset();
    char path[1200], err[200];
    snprintf(path, sizeof path, "%s/buttons.map", g.dir);
    uint64_t n;
    char *text = (char *)plat_file_read(path, &n);
    if (!text || !pl_buttons_parse(text, g.map, err, sizeof err)) {
        rt_log("ui: %s could not be read (%s): the prompts use the Nintendo glyphs", path, text ? err : "missing");
        memset(g.map, 0, sizeof *g.map);
    }
    free(text);
    ui_fonts_prefer(UI_FACE_STANDARD);
    g.open = 1;
    return 1;
}

int ui_fonts_ready(void) { return g.open; }

// doc: docs/dev/reference/settings.md#languages
void ui_fonts_prefer(UiFace face) {
    static const uint8_t HANS[] = {UI_FACE_SC, UI_FACE_SC_EXT, UI_FACE_STANDARD, UI_FACE_TC, UI_FACE_KO};
    static const uint8_t HANT[] = {UI_FACE_TC, UI_FACE_STANDARD, UI_FACE_SC, UI_FACE_SC_EXT, UI_FACE_KO};
    static const uint8_t KO[] = {UI_FACE_KO, UI_FACE_STANDARD, UI_FACE_SC, UI_FACE_TC, UI_FACE_SC_EXT};
    static const uint8_t OTHER[] = {UI_FACE_STANDARD, UI_FACE_SC, UI_FACE_SC_EXT, UI_FACE_TC, UI_FACE_KO};
    const uint8_t *c = face == UI_FACE_SC ? HANS : face == UI_FACE_TC ? HANT : face == UI_FACE_KO ? KO : OTHER;
    // doc: docs/dev/reference/fonts.md#ui-ellipsis
    UiFace ellipsis = face == UI_FACE_STANDARD && strcmp(ui_strings_code(), "ja") ? UI_FACE_SC_EXT : face;
    int plain = !strcmp(ui_strings_code(), "ru");   // the menu's face has no Cyrillic
    if (g.ellipsis != ellipsis || g.plain != plain || memcmp(g.chain, c, sizeof g.chain)) {
        g.ellipsis = ellipsis, g.plain = plain;
        memcpy(g.chain, c, sizeof g.chain);
        if (g.pixels) atlas_reset();   // a Han character may now come from another font
    }
}

// ---- emboldening

typedef struct {
    short *x, *y;
} Pt;

// The outline's orientation: 1 when its outer contours turn clockwise (TrueType's), 0 counter-clockwise (CFF's).
static int clockwise(Pt *p, const int *start, int ncont, int npts) {
    double area = 0;
    for (int c = 0; c < ncont; c++) {
        int a = start[c], b = c + 1 < ncont ? start[c + 1] : npts;
        for (int i = a; i < b; i++) {
            int j = i + 1 < b ? i + 1 : a;
            area += (double)*p[i].x * *p[j].y - (double)*p[j].x * *p[i].y;
        }
    }
    return area < 0;
}

// The nearest point before (dir -1) or after (+1) point i of contour [a, b) that is not at i's position.
static int distinct(Pt *p, int a, int b, int i, int dir) {
    int n = b - a;
    for (int k = 1; k < n; k++) {
        int j = a + ((i - a + dir * k) % n + n) % n;
        if (*p[j].x != *p[i].x || *p[j].y != *p[i].y) return j;
    }
    return i;
}

static void shift_point(Pt *p, int a, int b, int i, int cw, float half, float *sx, float *sy) {
    int pv = distinct(p, a, b, i, -1), nx = distinct(p, a, b, i, 1);
    *sx = *sy = 0;
    if (pv == i || nx == i) return;
    float ix = (float)(*p[i].x - *p[pv].x), iy = (float)(*p[i].y - *p[pv].y), li = sqrtf(ix * ix + iy * iy);
    float ox = (float)(*p[nx].x - *p[i].x), oy = (float)(*p[nx].y - *p[i].y), lo = sqrtf(ox * ox + oy * oy);
    ix /= li, iy /= li, ox /= lo, oy /= lo;
    float d = ix * ox + iy * oy;
    if (d <= -0.9375f) return;   // a turn of more than ~160 degrees: left alone
    d += 1;
    float x = iy + oy, y = ix + ox;
    if (cw) x = -x;
    else y = -y;
    float q = ox * iy - oy * ix, l = li < lo ? li : lo;
    if (cw) q = -q;
    float k = half * q <= l * d ? half / d : l / q;
    *sx = x * k, *sy = y * k;
}

// Moves every point of the shape outwards by strength/2 font units (and everything by strength/2 to the right and
// up, so the left side bearing stays).
static void embolden(stbtt_vertex *v, int n, float strength) {
    Pt *p = malloc(sizeof *p * (size_t)n * 3);
    int *start = malloc(sizeof *start * (size_t)n);
    float *s = malloc(sizeof *s * (size_t)n * 6);
    if (!p || !start || !s) return free(p), free(start), free(s);
    int np = 0, nc = 0;
    for (int i = 0; i < n; i++) {
        if (v[i].type == STBTT_vmove) start[nc++] = np;
        if (v[i].type == STBTT_vcurve || v[i].type == STBTT_vcubic) p[np++] = (Pt){&v[i].cx, &v[i].cy};
        if (v[i].type == STBTT_vcubic) p[np++] = (Pt){&v[i].cx1, &v[i].cy1};
        p[np++] = (Pt){&v[i].x, &v[i].y};
    }
    int cw = clockwise(p, start, nc, np);
    float half = strength * 0.5f;
    for (int c = 0; c < nc; c++) {
        int a = start[c], b = c + 1 < nc ? start[c + 1] : np;
        for (int i = a; i < b; i++) shift_point(p, a, b, i, cw, half, &s[2 * i], &s[2 * i + 1]);
    }
    for (int i = 0; i < np; i++)
        *p[i].x = (short)lroundf(*p[i].x + half + s[2 * i]), *p[i].y = (short)lroundf(*p[i].y + half + s[2 * i + 1]);
    free(p), free(start), free(s);
}

// ---- the atlas

// Room for a w x h bitmap; 0 when the atlas is full.
static int place(int w, int h, uint16_t *x, uint16_t *y) {
    for (int i = 0; i < g.nshelves; i++) {
        Shelf *s = &g.shelf[i];
        if (s->h >= h && s->h <= h + h / 4 + 2 && s->x + w <= UI_ATLAS) return *x = s->x, *y = s->y, s->x += w, 1;
    }
    if (g.nshelves == SHELVES || g.next_y + h > UI_ATLAS || w > UI_ATLAS) return 0;
    Shelf *s = &g.shelf[g.nshelves++];
    s->y = g.next_y, s->h = (uint16_t)h, s->x = (uint16_t)w;
    g.next_y += h;
    return *x = 0, *y = s->y, 1;
}

static void mark(int y0, int h) {
    g.tex.version++;
    for (int b = y0 / OV_BAND; b <= (y0 + h - 1) / OV_BAND && b < UI_ATLAS / OV_BAND; b++) g.band[b] = g.tex.version;
}

static void shape_box(const stbtt_vertex *v, int n, float *box) {
    box[0] = box[1] = 1e9f, box[2] = box[3] = -1e9f;
    for (int i = 0; i < n; i++) {
        const short xs[3] = {v[i].x, v[i].cx, v[i].cx1}, ys[3] = {v[i].y, v[i].cy, v[i].cy1};
        int k = v[i].type == STBTT_vcubic ? 3 : v[i].type == STBTT_vcurve ? 2 : 1;
        for (int j = 0; j < k; j++) {
            box[0] = fminf(box[0], xs[j]), box[1] = fminf(box[1], ys[j]);
            box[2] = fmaxf(box[2], xs[j]), box[3] = fmaxf(box[3], ys[j]);
        }
    }
}

// Rasterises glyph gid of face f into the atlas; 0 when the atlas is full.
static int rasterise(int f, int gid, float px, float bold_px, UiGlyph *out) {
    stbtt_fontinfo *fi = &g.face[f].info;
    float scale = stbtt_ScaleForMappingEmToPixels(fi, px);
    int adv, lsb;
    stbtt_GetGlyphHMetrics(fi, gid, &adv, &lsb);
    *out = (UiGlyph){0, 0, 0, 0, 0, 0, (float)adv * scale + bold_px, (uint16_t)gid, (uint8_t)f};
    stbtt_vertex *v = NULL;
    int n = stbtt_GetGlyphShape(fi, gid, &v);
    if (n <= 0) return stbtt_FreeShape(fi, v), 1;
    if (bold_px > 0) embolden(v, n, bold_px / scale);
    float box[4];
    shape_box(v, n, box);
    int ix0 = (int)floorf(box[0] * scale), iy0 = (int)floorf(-box[3] * scale);
    int ix1 = (int)ceilf(box[2] * scale), iy1 = (int)ceilf(-box[1] * scale), w = ix1 - ix0, h = iy1 - iy0;
    uint16_t ax, ay;
    if (w <= 0 || h <= 0) return stbtt_FreeShape(fi, v), 1;
    if (!place(w + 2, h + 2, &ax, &ay)) return stbtt_FreeShape(fi, v), 0;
    stbtt__bitmap bm = {w, h, UI_ATLAS, g.pixels + (size_t)(ay + 1) * UI_ATLAS + ax + 1};
    stbtt_Rasterize(&bm, 0.35f, v, n, scale, scale, 0, 0, ix0, iy0, 1, fi->userdata);
    stbtt_FreeShape(fi, v);
    mark(ay, h + 2);
    out->ax = (uint16_t)(ax + 1), out->ay = (uint16_t)(ay + 1), out->aw = (uint16_t)w, out->ah = (uint16_t)h;
    out->ox = (int16_t)ix0, out->oy = (int16_t)iy0;
    g.rasterised++;
    return 1;
}

static uint64_t hash64(uint64_t k) {
    k ^= k >> 33, k *= 0xff51afd7ed558ccdull, k ^= k >> 33, k *= 0xc4ceb9fe1a85ec53ull;
    return k ^ (k >> 33);
}

// The cached glyph of key, made by finding (face, gid) with `find` the first time. NULL when missing.
typedef int (*FindFn)(uint64_t key, const void *arg, int *face, int *gid);
static const UiGlyph *cached(uint64_t key, float px, float bold_px, FindFn find, const void *arg) {
    if (!g.open) return NULL;
    for (int round = 0; round < 2; round++) {
        uint64_t h = hash64(key) & (SLOTS - 1);
        while (g.slot[h].key && g.slot[h].key != key) h = (h + 1) & (SLOTS - 1);
        if (g.slot[h].key == key) return g.slot[h].glyph < 0 ? NULL : &g.glyphs[g.slot[h].glyph];
        int face, gid;
        if (!find(key, arg, &face, &gid)) return g.slot[h].key = key, g.slot[h].glyph = -1, NULL;
        if (face == UI_FACE_MENU_BOLD || face == UI_FACE_DISPLAY) bold_px = 0;   // drawn bold already
        if (g.nglyphs < MAX_GLYPHS && g.nglyphs < SLOTS / 2 && rasterise(face, gid, px, bold_px, &g.glyphs[g.nglyphs])) {
            g.slot[h].key = key, g.slot[h].glyph = g.nglyphs;
            return &g.glyphs[g.nglyphs++];
        }
        atlas_reset(), g.resets++;   // full: start again (the glyphs of this picture are made once more)
    }
    return NULL;
}

static uint64_t size_key(float px) { return (uint64_t)lroundf(px * 8.0f) & 0xffff; }   // 1/8 pixel steps

typedef struct {
    UiFont font;
    UiWeight weight;
} TextArg;

// The face of its own that `font` starts with, -1 when it has none (the standard font) or it cannot be read.
static int own_face(UiFont font, UiWeight weight) {
    int f = font == UI_FONT_DISPLAY ? UI_FACE_DISPLAY : font != UI_FONT_MENU || g.plain ? -1 :
            weight == UI_REGULAR ? UI_FACE_MENU : UI_FACE_MENU_BOLD;
    return f >= 0 && face_load(f) ? f : -1;
}

static int find_text(uint64_t key, const void *arg, int *face, int *gid) {
    const TextArg *a = arg;
    uint32_t cp = (uint32_t)(key & 0x1fffff);
    int first = cp < 0x2e80 ? UI_FACE_STANDARD : -1, own = own_face(a->font, a->weight);
    if (cp == 0x2026) {   // a CJK language's stays at mid height (fonts.md#ui-ellipsis)
        first = g.ellipsis;
        if (g.ellipsis != UI_FACE_SC_EXT) own = -1;
    }
    for (int k = -2; k < TEXT_FACES; k++) {
        int f = k == -2 ? own : k < 0 ? first : g.chain[k];
        if (f < 0 || !face_load(f)) continue;
        int id = stbtt_FindGlyphIndex(&g.face[f].info, (int)cp);
        if (id) return *face = f, *gid = id, 1;
    }
    return 0;
}

static float bold_px(float px, UiWeight w) {
    static const float K[4] = {0.0f, 0.026f, 0.040f, 0.052f};
    return px * K[w & 3];
}

int ui_font_face_of(UiFont font, uint32_t cp) {
    TextArg a = {font, UI_REGULAR};
    int face, gid;
    return g.open && find_text(cp, &a, &face, &gid) ? face : -1;
}

const UiGlyph *ui_glyph(UiFont font, uint32_t cp, float px, UiWeight weight) {
    TextArg a = {font, weight};
    uint64_t key = (uint64_t)cp | (uint64_t)(weight & 3) << 21 | size_key(px) << 23 | (uint64_t)font << 39 | 1ull << 63;
    return cached(key, px, bold_px(px, weight), find_text, &a);
}

float ui_kern(const UiGlyph *a, const UiGlyph *b, float px) {
    if (!a || !b || a->face != b->face || (a->face != UI_FACE_STANDARD && a->face < UI_FACE_MENU)) return 0;
    stbtt_fontinfo *fi = &g.face[a->face].info;
    uint64_t key = (uint64_t)a->gid << 16 | b->gid | (uint64_t)a->face << 32 | 1ull << 40, h = hash64(key) & (KERN_SLOTS - 1);
    if (g.kern[h].key != key) g.kern[h].key = key, g.kern[h].kern = (int16_t)stbtt_GetGlyphKernAdvance(fi, a->gid, b->gid);
    return (float)g.kern[h].kern * stbtt_ScaleForMappingEmToPixels(fi, px);
}

// The hhea ascent and descent of the font a text's letters come from, pixels at `px`.
static void metrics(UiFont font, float px, float *ascent, float *descent) {
    if (!g.open) {
        *ascent = px * 1.069f, *descent = px * 0.293f;
        return;
    }
    int own = own_face(font, UI_REGULAR), asc, desc, gap;
    const stbtt_fontinfo *fi = &g.face[own >= 0 ? own : UI_FACE_STANDARD].info;
    stbtt_GetFontVMetrics(fi, &asc, &desc, &gap);
    float scale = stbtt_ScaleForMappingEmToPixels(fi, px);
    *ascent = (float)asc * scale, *descent = (float)-desc * scale;
}

float ui_font_ascent(UiFont font, float px) {
    float a, d;
    metrics(font, px, &a, &d);
    return a;
}

float ui_font_descent(UiFont font, float px) {
    float a, d;
    metrics(font, px, &a, &d);
    return d;
}

// ---- buttons

typedef struct {
    const char *family, *key;
    int position;
} ButtonArg;

static int find_button(uint64_t key, const void *arg, int *face, int *gid) {
    const ButtonArg *a = arg;
    if (!face_load(UI_FACE_BUTTONS)) return 0;
    *face = UI_FACE_BUTTONS;
    if (a->key) {
        for (int i = 0; i < g.map->nkey; i++)
            if (!strcmp(g.map->key[i].name, a->key)) return *gid = g.map->key[i].cap, *gid != 0;
        return 0;
    }
    uint32_t cp = (uint32_t)(key & 0xffff);
    for (int i = 0; a->family && i < g.map->nfam; i++) {
        const PlbFamily *f = &g.map->fam[i];
        if (strcmp(f->name, a->family) || f->position != a->position) continue;
        for (int k = 0; k < f->n; k++)
            if (f->cp[k] == cp) return *gid = f->gid[k], 1;
    }
    *gid = stbtt_FindGlyphIndex(&g.face[UI_FACE_BUTTONS].info, (int)cp);   // the Nintendo set: the font's own map
    return *gid != 0;
}

static uint64_t name_key(const char *s) {
    uint64_t h = 1469598103934665603ull;
    while (s && *s) h = (h ^ (uint8_t)*s++) * 1099511628211ull;
    return h;
}

const UiGlyph *ui_glyph_button(uint32_t cp, const char *family, int position, float px) {
    ButtonArg a = {family && strcmp(family, "nintendo") ? family : NULL, NULL, position};
    uint64_t key = (hash64(name_key(a.family) + (uint64_t)position) & 0xffffffull) << 16 | (cp & 0xffff);
    key = (key | size_key(px) << 40) & ~(1ull << 63);
    return cached(key | 1ull << 62, px, 0, find_button, &a);
}

const UiGlyph *ui_glyph_key(const char *key_name, float px) {
    ButtonArg a = {NULL, key_name, 0};
    uint64_t key = ((hash64(name_key(key_name)) & 0xffffffffffull) | size_key(px) << 40) & ~(3ull << 62);
    return cached(key | 1ull << 61, px, 0, find_button, &a);
}

const OvTexture *ui_atlas(void) { return g.open ? &g.tex : NULL; }

void ui_font_counts(uint64_t *glyphs, uint64_t *resets) { *glyphs = g.rasterised, *resets = g.resets; }

void ui_fonts_close(void) {
    for (int f = 0; f < UI_FACES; f++) free(g.face[f].data);
    free(g.pixels), free(g.map);
    memset(&g, 0, sizeof g);
}
