// The built-in fonts' shared memory, made on the PC. The console's fonts come from its firmware; the project ships its
// own set instead, one font per type (tools/fonts, built into build/fonts, installed as <exe folder>/fonts), placed as
// the console's readers expect. The shared-font option puts other files in their place, for one type or all.
// doc: docs/dev/reference/fonts.md
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "kernel/kernel.h"

enum { PL_FONT_TYPES = 6 };   // nn::pl::SharedFontType 0..5 (GetBuiltInFontDataSet takes at most 6)
enum { PL_FONT_PATH = 1024 };
#define PL_FONT_SHARED_MEMORY 0x1100000u   // what the console's six take: 0x10A159C bytes of 0x1100000

// Where a font lies in the shared memory: offset of the font itself (its 8-byte header is just before) and its size.
typedef struct { uint32_t offset, size; } PlFont;

// The shared memory (made once, read-only to the game) and its size. A fatal error that names the file when a font
// cannot be read.
KObject *pl_fonts_shmem(uint32_t *size);
// The font of a type (0 when the type is outside 0..5). Makes the shared memory on first use.
int pl_font(int type, PlFont *out);

// ---- the parts, exposed for the self-tests
// The 8-byte header the font engine's decoder looks for in front of a font: the "already decoded" marker and the
// size as the console's obfuscated header carries it.
void pl_font_header(uint8_t out[8], uint32_t size);
// The folder of the project's set: the font-dir option, else fonts/ beside the executable; empty when neither has
// the standard font.
void pl_fonts_dir(char *out, size_t cap);
// The file of a type in the project's set ("standard.ttf" ... "buttons.ttf"); NULL outside 0..5.
const char *pl_font_file(int type);
// The shared-font option: "" (the project's set), "system" (the system's font for every type), "<file>" (that file for
// every type) or "<type>=<file>" items joined by ';' (those types; the others from the set). Fills path[type] (empty:
// the set's file). 0 with why filled when the text does not parse.
int pl_fonts_parse_override(const char *spec, char path[PL_FONT_TYPES][PL_FONT_PATH], char *why, size_t cap);
// The image of the shared memory: each type's font behind its header, in type order, at 4-byte aligned offsets, the
// whole rounded up to a page; types given the same bytes (the same pointer) share one copy. malloc'd; NULL when out of
// memory.
uint8_t *pl_fonts_layout(const uint8_t *const font[PL_FONT_TYPES], const uint32_t size[PL_FONT_TYPES], uint32_t *total,
                         PlFont out[PL_FONT_TYPES]);
// 1 for an sfnt font: TrueType (0x00010000 or "true") or OpenType ("OTTO"). A collection (.ttc) is not one.
int pl_font_is_sfnt(const uint8_t *p, uint64_t n);
