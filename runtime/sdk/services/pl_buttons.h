// The button icons of the built-in font type 5 (the project's buttons.ttf) as the controller player 1 holds: the
// font carries a glyph set per controller family and buttons.map says which glyph each code point shows for each;
// choosing a family rewrites the font's character map in place (and, for the keyboard, the keys of its four-key
// glyphs). The family is chosen once, when the shared memory is made, and stays for the run: the game draws its first
// icons 0.59 s into the boot and keeps each glyph it has drawn (measured), so a later change would mix two families.
// doc: docs/dev/reference/fonts.md#button-glyphs
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "input/pad_buttons.h"

enum { PLB_FAMILIES = 16, PLB_PAIRS = 512, PLB_KEYS = 80, PLB_KEYFN = 160, PLB_CLUSTERS = 64, PLB_NAME = 16 };

// buttons.map, read (tools/fonts/button_font.py writes it, tools/fonts/glyph_map.py is its Python twin)
typedef struct {
    char name[PLB_NAME];
    int position;   // the layout: 0 by label (the button printed with the game's letter), 1 by position
    int n;
    uint16_t cp[PLB_PAIRS], gid[PLB_PAIRS];
} PlbFamily;
typedef struct {
    uint32_t font_size;
    int nfam, nkey, nfn, ncl;
    PlbFamily fam[PLB_FAMILIES];
    struct { char name[PLB_NAME]; uint16_t cap, mini; } key[PLB_KEYS];   // a key cap and its small cap
    struct { uint16_t cp; char target[PLB_NAME]; } fn[PLB_KEYFN];        // a code point showing one key
    struct { uint16_t cp, gid; char target[4][PLB_NAME]; } cl[PLB_CLUSTERS];   // a four-key glyph: up left down right
} PlButtonMap;

// Reads buttons.map's text into m (zeroed first). 0 with why filled when a line does not parse.
int pl_buttons_parse(const char *text, PlButtonMap *m, char *why, size_t cap);
// The byte offset in the font of code point cp's 16-bit glyph id (its format 4 character map's glyph id array);
// 0 when cp has no such slot.
uint32_t pl_buttons_slot(const uint8_t *font, uint32_t size, uint32_t cp);
// The byte offsets of composite glyph gid's component glyph ids (at most max); their count, 0 when not a composite.
int pl_buttons_components(const uint8_t *font, uint32_t size, uint16_t gid, uint32_t *at, int max);
// The glyph family for player 1's controller (input.h InputLook.family, NULL when none): "nintendo", "xbox",
// "xbox360", "playstation", "dualshock3", "steam", "generic" or "keyboard".
const char *pl_buttons_family_of(const char *look_family);
// font = pristine with `family`'s glyphs in the layout (position 0/1); keys[t]: the key name the keyboard map gives
// target t first (pad_map.h targets; NULL: none), for the keyboard family. 0 with why filled when the family is not in
// the map or a slot is missing (font is then pristine).
int pl_buttons_apply(uint8_t *font, const uint8_t *pristine, uint32_t size, const PlButtonMap *m, const char *family,
                     int position, const char *const *keys, char *why, size_t cap);

// The icons follow the player's own button layout (pad_buttons.h): the game's button shows the icon of the pad's
// button that presses it. After pl_buttons_apply with a gamepad's family.
void pl_buttons_layout(uint8_t *font, uint32_t size, const PlButtonMap *m, PadLayout layout);

// The set's buttons.ttf at font (size bytes, in the shared memory's image before the game maps it) with its map file:
// picks the family (the button-glyphs option; auto: player 1's controller, after waiting at most 6 s for the
// controllers present at the start) and applies it to font. Logs what it does and, with auto, a later change of player
// 1's controller; a map that cannot be read leaves the Nintendo glyphs.
void pl_buttons_attach(uint8_t *font, uint32_t size, const char *map_path);
