// The menu's glyphs: the project's font set (build/fonts, installed as fonts/ beside the executable) rasterised with
// stb_truetype into one coverage atlas, on demand, at the size each text is drawn in window pixels. A code point is
// looked for in the standard font (Latin, Greek, Cyrillic, Japanese) and then in the CJK fonts, in the order the
// menu's language prefers; bold weights are the regular outlines made thicker. The button icons come from
// buttons.ttf, in the glyph set of a controller family. Used from one thread at a time.
// doc: docs/dev/reference/ui.md#text
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "backend/gfx_overlay.h"

typedef enum {
    UI_FACE_STANDARD, UI_FACE_SC, UI_FACE_SC_EXT, UI_FACE_TC, UI_FACE_KO, UI_FACE_BUTTONS, UI_FACES
} UiFace;

// Font weights: the regular outline, then thicker ones standing in for the semi-bold, bold and extra-bold the mock
// uses (the set has the regular weight only).
typedef enum { UI_REGULAR, UI_SEMIBOLD, UI_BOLD, UI_EXTRABOLD } UiWeight;

typedef struct {
    uint16_t ax, ay, aw, ah;   // the bitmap in the atlas (pixels); aw 0: nothing to draw (a space)
    int16_t ox, oy;            // its top-left corner from the pen on the baseline (pixels, y down)
    float advance;             // pixels
    uint16_t gid;
    uint8_t face;
} UiGlyph;

// Finds the font folder (the font-dir option, else fonts/ beside the executable) and reads the standard font, the
// button font and buttons.map; the CJK fonts are read when first needed. 0 with why filled when the standard font
// cannot be read. Calling it again does nothing.
int ui_fonts_open(char *why, size_t cap);
int ui_fonts_ready(void);
// The text font looked in first for a character of the CJK blocks (from U+2E80): the menu language's
// (ui_strings_face: UI_FACE_SC, UI_FACE_TC or UI_FACE_KO; UI_FACE_STANDARD, with its Japanese, for the others). The
// other text fonts follow in a fixed order. Below U+2E80 the standard font is first except for the localized ellipsis.
void ui_fonts_prefer(UiFace face);
// The text font that draws cp in the order ui_fonts_prefer set (a UiFace), or -1 when none has it (the self-tests).
int ui_font_face_of(uint32_t cp);
// The glyph of code point cp at `px` pixels (the em) and weight; NULL when no font of the set has it.
const UiGlyph *ui_glyph(uint32_t cp, float px, UiWeight weight);
// The kerning between two glyphs of one font, pixels (0 across fonts).
float ui_kern(const UiGlyph *a, const UiGlyph *b, float px);
// The standard font's ascent and descent (positive, pixels) at `px`.
float ui_font_ascent(float px);
float ui_font_descent(float px);
// A button icon: code point cp of the console's font extension (0xE0E0 A ...) in the glyph set of `family`
// ("nintendo", "xbox", ..., pl_buttons_family_of's names) and layout (position 0: by label, 1: by position); a key cap
// of the keyboard family when key_name is set (pad_map.c's key names: "ENTER", "ESCAPE", "F1", ...). NULL when the
// button font has neither.
const UiGlyph *ui_glyph_button(uint32_t cp, const char *family, int position, float px);
const UiGlyph *ui_glyph_key(const char *key_name, float px);

// The atlas as the overlay reads it.
const OvTexture *ui_atlas(void);
// Counters for the end-of-run log and the tests: glyphs rasterised, atlas resets (full: started again).
void ui_font_counts(uint64_t *glyphs, uint64_t *resets);
void ui_fonts_close(void);
