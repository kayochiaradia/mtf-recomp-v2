// Text on the draw list: UTF-8 laid out on a baseline with the style the mock uses (size, weight, letter spacing,
// upper case), measured, and wrapped into paragraphs (at spaces, and between CJK characters but before a closing mark
// or after an opening one; Korean at spaces).
// doc: docs/dev/reference/ui.md#text
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "ui_draw.h"
#include "ui_font.h"

typedef struct {
    float size;        // the em, virtual units (CSS font-size)
    UiWeight weight;
    float tracking;    // added after each character, virtual units (CSS letter-spacing)
    int upper;         // drawn in capitals (CSS text-transform: uppercase)
    uint32_t rgba;
    UiFont font;
} UiStyle;

// The next code point of UTF-8 text at *s (advancing it); 0 at the end. A malformed byte reads as U+FFFD.
uint32_t ui_utf8_next(const char **s);
// The capital of cp for Latin, Greek and Cyrillic letters (itself otherwise).
uint32_t ui_upper(uint32_t cp);

// The width of s in virtual units (the last character's tracking included, as CSS does).
float ui_text_width(const UiList *l, const char *s, const UiStyle *st);
// Draws s with its baseline at y; returns its width.
float ui_text(UiList *l, float x, float y, const char *s, const UiStyle *st);
// The same on one line within `width` from x: cut at a letter with an ellipsis when it is wider. `align`: where a
// text narrower than the width sits (UI_LEFT, UI_CENTRE, UI_RIGHT). Returns the width drawn.
typedef enum { UI_LEFT, UI_CENTRE, UI_RIGHT } UiAlign;
float ui_text_fit(UiList *l, float x, float y, float width, const char *s, const UiStyle *st, UiAlign align);
// The baseline that centres a line of text of style st on cy (CSS's line box: the ascent and descent around it).
float ui_baseline_centred(float cy, const UiStyle *st);
// Draws s within `width` from (x, top), lines `line_h` apart (CSS line-height), at most max_lines (0: all); returns
// the number of lines. A '\n' starts a new line ("\n\n" leaves one empty). draw 0: only counts them.
int ui_text_wrap(UiList *l, float x, float top, float width, float line_h, int max_lines, const char *s,
                 const UiStyle *st, int draw);
// The lines ui_text_wrap makes of text at `width`: each one's start (bytes from text) and length (its trailing spaces
// left out), the first `cap` of them; returns how many there are (the self-tests read where a paragraph breaks).
typedef struct {
    size_t start, len;
} UiTextLine;
int ui_text_lines(const UiList *l, float width, const char *text, const UiStyle *st, UiTextLine *out, int cap);
// Draws a button icon (ui_glyph_button / ui_glyph_key: one of them NULL) centred on (cx, cy) at `size` virtual
// units; returns its advance.
float ui_icon(UiList *l, float cx, float cy, uint32_t cp, const char *family, int position, const char *key,
              float size, uint32_t rgba);

// The self-tests' view of the single lines (ui_text) and icons the next draws make: each one's extent across, in
// window pixels, the clip it was drawn under, and its first characters. ui_text_record(out, cap, &n) starts it, NULL
// stops it. Wrapped paragraphs are not recorded (they wrap to their width). doc: docs/dev/reference/ui.md#how-to-test-it
typedef struct {
    float x0, x1;            // the line's or icon's left and right edges, pixels
    int32_t clip0, clip1;    // the clip's left and right then, pixels
    int cut;                 // ui_text_fit shortened it (text is the whole one's beginning)
    char text[96];
} UiTextSeen;
void ui_text_record(UiTextSeen *out, int cap, int *n);
