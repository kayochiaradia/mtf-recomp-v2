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
    const UiGlyph *g = ui_glyph(st->font, st->upper ? ui_upper(cp) : cp, px, st->weight);
    return g ? g : ui_glyph(st->font, '?', px, st->weight);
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

static void seen(const UiList *l, float x0, float x1, const char *s, int cut) {
    if (!g_seen || *g_seen_n >= g_seen_cap) return;
    UiTextSeen *r = &g_seen[(*g_seen_n)++];
    *r = (UiTextSeen){x0, x1, l->clip[0], l->clip[2], cut, {0}};
    snprintf(r->text, sizeof r->text, "%s", s);
}

float ui_text(UiList *l, float x, float y, const char *s, const UiStyle *st) {
    float px = ui_to_px_x(l, x), w = run(l, l, px, ui_to_px_y(l, y), s, strlen(s), st);
    if (g_seen && *s) seen(l, px, px + w - st->tracking * l->scale, s, 0);   // the last letter's spacing is not drawn
    return w / l->scale;
}

float ui_text_fit(UiList *l, float x, float y, float width, const char *s, const UiStyle *st, UiAlign align) {
    float limit = width * l->scale, w = run(NULL, l, 0, 0, s, strlen(s), st), px = ui_to_px_x(l, x);
    if (w - st->tracking * l->scale <= limit + 0.5f) {
        if (align != UI_LEFT) x += (width - w / l->scale) * (align == UI_CENTRE ? 0.5f : 1.0f);
        return ui_text(l, x, y, s, st);
    }
    static const char DOTS[] = "\xe2\x80\xa6";
    float dots = run(NULL, l, 0, 0, DOTS, 3, st), used = 0;
    size_t n = 0;
    for (const char *p = s; ui_utf8_next(&p);) {
        float to = run(NULL, l, 0, 0, s, (size_t)(p - s), st);
        if (to + dots > limit) break;
        n = (size_t)(p - s), used = to;
    }
    while (n && s[n - 1] == ' ') n--, used = run(NULL, l, 0, 0, s, n, st);
    float py = ui_to_px_y(l, y);
    run(l, l, px, py, s, n, st);
    run(l, l, px + used, py, DOTS, 3, st);
    if (g_seen) seen(l, px, px + used + dots, s, 1);
    return (used + dots) / l->scale;
}

float ui_baseline_centred(float cy, const UiStyle *st) {
    return cy + (ui_font_ascent(st->font, st->size) - ui_font_descent(st->font, st->size)) * 0.5f;
}

// ---- where a line may break: a subset of Unicode's line breaking (UAX #14) and of Japanese kinsoku shori (JIS X
// 4051), enough for the menu's texts. A break comes at a space, or between two CJK characters (Han, kana, CJK symbols
// and full-width forms), but never before a closing mark, a small kana or the prolonged sound mark, nor after an
// opening bracket. Hangul is a letter: Korean is written with spaces between words, and wraps at them.
// doc: docs/dev/reference/ui.md#text

// Never at the start of a line: closing brackets and quotes, CJK and full-width stops, commas, colons, question and
// exclamation marks, the middle dot, iteration marks, small kana, the prolonged sound mark, the wave dash.
static int no_start(uint32_t c) {
    static const char LIST[] = ")]},.:;!?%"
                               "、。〃々〉》」』】〕〗〙〛〜〟〻ぁぃぅぇぉっゃゅょゎゕゖ゛゜ゝゞ"
                               "゠ァィゥェォッャュョヮヵヶ・ーヽヾ"
                               "’”‥…‼⁇⁈⁉！％），．：；？］｝～｡｣､･ｧｨｩｪｫｬｭｮｯｰ";
    if (c >= 0x31f0 && c <= 0x31ff) return 1;   // small katakana for Ainu
    const char *s = LIST;
    for (uint32_t x; (x = ui_utf8_next(&s));)
        if (x == c) return 1;
    return 0;
}

// Never at the end of a line: opening brackets and quotes.
static int no_end(uint32_t c) {
    static const char LIST[] = "([{‘“〈《「『【〔〖〘〚〝（［｛｢";
    const char *s = LIST;
    for (uint32_t x; (x = ui_utf8_next(&s));)
        if (x == c) return 1;
    return 0;
}

// A character a line may break before and after: CJK from U+2E80, but Hangul (a letter of a word).
static int cjk(uint32_t c) {
    if (c < 0x2e80) return 0;
    return !((c >= 0x3130 && c <= 0x318f) || (c >= 0xa960 && c <= 0xa97f) || (c >= 0xac00 && c <= 0xd7ff) ||
             (c >= 0xffa0 && c <= 0xffdc));
}

// The length of the next piece that may not be split: the opening brackets before it, one CJK character or a word,
// the closing marks after it, and the spaces after those. A line break ends a piece and is none itself (0): line_end
// starts a new line there, also straight after a word ("word\nnext": ui-text-breaks).
static size_t piece(const char *s) {
    const char *p = s, *q;
    uint32_t c;
    while ((q = p, c = ui_utf8_next(&q)) && no_end(c)) p = q;
    q = p, c = ui_utf8_next(&q);
    if (c && cjk(c) && !no_start(c)) p = q;
    else
        while ((q = p, c = ui_utf8_next(&q)) && c != ' ' && c != '\n' && !cjk(c)) p = q;
    while ((q = p, c = ui_utf8_next(&q)) && no_start(c) && c != ' ') p = q;
    while (*p == ' ') p++;
    if (p == s && *p && *p != '\n') ui_utf8_next(&p);   // never empty
    return (size_t)(p - s);
}

// A folder's path wider than a whole line: the bytes up to its last slash that fits, 0 when it has none.
static size_t path_part(const UiList *l, const char *s, size_t n, float limit, const UiStyle *st) {
    size_t fits = 0;
    for (size_t i = 1; i < n; i++) {
        if (s[i - 1] != '/' && s[i - 1] != '\\') continue;
        if (run(NULL, l, 0, 0, s, i, st) > limit) break;
        fits = i;
    }
    return fits;
}

// The end of the line that starts at s within `limit` pixels (its trailing spaces left out: *len) and where the next
// line starts.
static const char *line_end(const UiList *l, const char *s, float limit, const UiStyle *st, size_t *len) {
    const char *start = s;
    float used = 0;
    while (*s && *s != '\n') {
        size_t n = piece(s);
        size_t visible = n;   // the piece's width without its trailing spaces decides whether it fits
        while (visible && s[visible - 1] == ' ') visible--;
        float need = run(NULL, l, 0, 0, s, visible, st), whole = run(NULL, l, 0, 0, s, n, st);
        if (used > 0 && used + need > limit) break;
        size_t part = need > limit ? path_part(l, s, visible, limit, st) : 0;
        if (part) {
            s += part;
            break;
        }
        used += whole, s += n;
    }
    if (s == start && *s != '\n') s += piece(s);   // a piece wider than the line: on a line of its own
    *len = (size_t)(s - start);
    while (*len && start[*len - 1] == ' ') (*len)--;
    return *s == '\n' ? s + 1 : s;
}

int ui_text_wrap(UiList *l, float x, float top, float width, float line_h, int max_lines, const char *s,
                 const UiStyle *st, int draw) {
    float limit = width * l->scale, base = ui_baseline_centred(top + line_h * 0.5f, st);
    int lines = 0;
    while (*s && (!max_lines || lines < max_lines)) {
        size_t len;
        const char *start = s;
        s = line_end(l, s, limit, st, &len);
        if (draw) run(l, l, ui_to_px_x(l, x), ui_to_px_y(l, base + line_h * (float)lines), start, len, st);
        lines++;
    }
    return lines;
}

int ui_text_lines(const UiList *l, float width, const char *text, const UiStyle *st, UiTextLine *out, int cap) {
    int n = 0;
    for (const char *s = text; *s; n++) {
        size_t len;
        const char *start = s;
        s = line_end(l, s, width * l->scale, st, &len);
        if (n < cap) out[n] = (UiTextLine){(size_t)(start - text), len};
    }
    return n;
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
        if (g_seen) seen(l, x0, x0 + g->aw, key ? key : "(icon)", 0);
    }
    return g->advance / l->scale;
}
