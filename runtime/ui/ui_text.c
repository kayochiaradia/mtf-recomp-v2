// Text on the draw list (see ui_text.h). doc: docs/dev/reference/ui.md#text
//
// Glyphs are placed in window pixels: the pen advances by each glyph's advance, the pair's kerning and the letter
// spacing, and each bitmap lands on a whole pixel (the atlas holds it at the drawn size, so it is copied 1:1).
#include "ui_text.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

uint32_t ui_utf8_next(const char **s) {
    const uint8_t *p = (const uint8_t *)*s;
    if (!*p) return 0;
    uint32_t c = *p++;
    int more = c < 0x80 ? 0 : (c & 0xe0) == 0xc0 ? 1 : (c & 0xf0) == 0xe0 ? 2 : (c & 0xf8) == 0xf0 ? 3 : -1;
    if (more < 0) return *s = (const char *)p, 0xfffd;
    c &= 0x7fu >> more;
    for (int i = 0; i < more; i++) {
        if ((*p & 0xc0) != 0x80) return *s = (const char *)p, 0xfffd;
        c = c << 6 | (*p++ & 0x3f);
    }
    *s = (const char *)p;
    return c;
}

uint32_t ui_upper(uint32_t c) {
    if (c >= 'a' && c <= 'z') return c - 32;
    if (c < 0xe0) return c == 0xb5 ? 0x39c : c;
    if (c <= 0xfe) return c == 0xf7 ? c : c - 32;                                 // Latin-1
    if (c == 0xff) return 0x178;
    if (c >= 0x100 && c <= 0x17f) {                                                  // Latin Extended-A
        if ((c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17e)) return c & 1 ? c : c - 1;
        return c == 0x131 || c == 0x138 || c == 0x149 || c == 0x17f ? c : c & 1 ? c - 1 : c;
    }
    if (c >= 0x3b1 && c <= 0x3c9 && c != 0x3c2) return c - 32;                       // Greek
    if (c >= 0x3ac && c <= 0x3af) return c == 0x3ac ? 0x386 : c - 37;
    if (c >= 0x430 && c <= 0x44f) return c - 32;                                     // Cyrillic
    if (c >= 0x450 && c <= 0x45f) return c - 80;
    if (c >= 0x460 && c <= 0x4ff && c != 0x482 && !(c >= 0x483 && c <= 0x489)) return c & 1 ? c - 1 : c;
    return c;
}

static const UiGlyph *glyph_of(uint32_t cp, float px, const UiStyle *st) {
    const UiGlyph *g = ui_glyph(st->upper ? ui_upper(cp) : cp, px, st->weight);
    return g ? g : ui_glyph('?', px, st->weight);
}

// The advance of the text in pixels, drawing it at (x, y) pixels when l draws (NULL: measure only).
static float run(UiList *l, const UiList *m, float x, float y, const char *s, size_t n, const UiStyle *st) {
    float px = st->size * m->scale, track = st->tracking * m->scale, pen = 0;
    const UiGlyph *prev = NULL;
    const char *end = s + n;
    while (s < end) {
        uint32_t cp = ui_utf8_next(&s);
        if (!cp) break;
        const UiGlyph *g = glyph_of(cp, px, st);
        if (!g) continue;
        pen += ui_kern(prev, g, px);
        if (l && g->aw) {
            float x0 = roundf(x + pen) + g->ox, y0 = roundf(y) + g->oy;
            ui_quad_px(l, x0, y0, x0 + g->aw, y0 + g->ah, (float)g->ax / UI_ATLAS, (float)g->ay / UI_ATLAS,
                       (float)(g->ax + g->aw) / UI_ATLAS, (float)(g->ay + g->ah) / UI_ATLAS, st->rgba, OV_TEX_ATLAS);
        }
        pen += g->advance + track;
        prev = g;
    }
    return pen;
}

float ui_text_width(const UiList *l, const char *s, const UiStyle *st) {
    return run(NULL, l, 0, 0, s, strlen(s), st) / l->scale;
}

// ---- the self-tests' record (ui_text_record): one thread draws while it is on (the test's)
static UiTextSeen *g_seen;
static int g_seen_cap, *g_seen_n;

void ui_text_record(UiTextSeen *out, int cap, int *n) {
    g_seen = out, g_seen_cap = cap, g_seen_n = n;
    if (n) *n = 0;
}

static void seen(const UiList *l, float x0, float x1, const char *s) {
    if (!g_seen || *g_seen_n >= g_seen_cap) return;
    UiTextSeen *r = &g_seen[(*g_seen_n)++];
    *r = (UiTextSeen){x0, x1, l->clip[0], l->clip[2], {0}};
    snprintf(r->text, sizeof r->text, "%s", s);
}

float ui_text(UiList *l, float x, float y, const char *s, const UiStyle *st) {
    float px = ui_to_px_x(l, x), w = run(l, l, px, ui_to_px_y(l, y), s, strlen(s), st);
    if (g_seen && *s) seen(l, px, px + w - st->tracking * l->scale, s);   // the last letter's spacing is not drawn
    return w / l->scale;
}

float ui_baseline_centred(float cy, const UiStyle *st) {
    return cy + (ui_font_ascent(st->size) - ui_font_descent(st->size)) * 0.5f;
}

static int breakable_cjk(uint32_t cp) { return cp >= 0x2e80 && !(cp >= 0xff01 && cp <= 0xff0f); }

// The length of the next piece that may not be split: a word with the spaces after it, or one CJK character. A line
// break ends a piece and is none itself (0): ui_text_wrap starts a new line there.
static size_t piece(const char *s) {
    if (*s == '\n') return 0;
    const char *p = s;
    uint32_t cp = ui_utf8_next(&p);
    if (breakable_cjk(cp)) {
        const char *q = p;   // CJK punctuation stays with the character before it
        uint32_t next = ui_utf8_next(&q);
        if (next >= 0x3000 && next <= 0x303f) p = q;
        else if (next >= 0xff01 && next <= 0xff1f) p = q;
        return (size_t)(p - s);
    }
    for (;;) {
        const char *q = p;
        uint32_t c = ui_utf8_next(&q);
        if (!c || c == '\n' || breakable_cjk(c) || (cp == ' ' && c != ' ')) break;
        cp = c, p = q;
    }
    return (size_t)(p - s);
}

int ui_text_wrap(UiList *l, float x, float top, float width, float line_h, int max_lines, const char *s,
                 const UiStyle *st, int draw) {
    float limit = width * l->scale, base = ui_baseline_centred(top + line_h * 0.5f, st);
    int lines = 0;
    while (*s && (!max_lines || lines < max_lines)) {
        const char *start = s;
        float used = 0;
        while (*s) {
            if (*s == '\n') break;
            size_t n = piece(s);
            const char *w = s;   // the piece's width without its trailing spaces decides whether it fits
            size_t visible = n;
            while (visible && w[visible - 1] == ' ') visible--;
            float need = run(NULL, l, 0, 0, s, visible, st), whole = run(NULL, l, 0, 0, s, n, st);
            if (used > 0 && used + need > limit) break;
            used += whole, s += n;
        }
        if (s == start) s += piece(s);   // a word wider than the line: on a line of its own
        size_t len = (size_t)(s - start);
        while (len && start[len - 1] == ' ') len--;
        if (draw) run(l, l, ui_to_px_x(l, x), ui_to_px_y(l, base + line_h * (float)lines), start, len, st);
        lines++;
        if (*s == '\n') s++;
    }
    return lines;
}

float ui_icon(UiList *l, float cx, float cy, uint32_t cp, const char *family, int position, const char *key,
              float size, uint32_t rgba) {
    float px = size * l->scale;
    const UiGlyph *g = key ? ui_glyph_key(key, px) : ui_glyph_button(cp, family, position, px);
    if (!g) return 0;
    if (g->aw) {
        float x0 = roundf(ui_to_px_x(l, cx) - g->aw * 0.5f), y0 = roundf(ui_to_px_y(l, cy) - g->ah * 0.5f);
        ui_quad_px(l, x0, y0, x0 + g->aw, y0 + g->ah, (float)g->ax / UI_ATLAS, (float)g->ay / UI_ATLAS,
                   (float)(g->ax + g->aw) / UI_ATLAS, (float)(g->ay + g->ah) / UI_ATLAS, rgba, OV_TEX_ATLAS);
        if (g_seen) seen(l, x0, x0 + g->aw, key ? key : "(icon)");
    }
    return g->advance / l->scale;
}
