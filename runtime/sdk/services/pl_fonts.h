// The built-in fonts' shared memory, made on the PC. The console's fonts come from its firmware, which this host does
// not have: each font type holds a stand-in TrueType or OpenType font from the host (cfg shared-font, else the
// system's), placed as the console's readers expect. doc: docs/dev/reference/fonts.md
#pragma once
#include <stdint.h>

#include "kernel/kernel.h"

enum { PL_FONT_TYPES = 6 };   // nn::pl::BuiltInFontTypeOunce 0..5 (GetBuiltInFontDataSet takes at most 6)

// Where a font lies in the shared memory: offset of the font itself (its 8-byte header is just before) and its size.
typedef struct { uint32_t offset, size; } PlFont;

// The shared memory (made once, read-only to the game) and its size. A fatal error that names the file when no font
// can be read.
KObject *pl_fonts_shmem(uint32_t *size);
// The font of a type (0 when the type is outside 0..5). Makes the shared memory on first use.
int pl_font(int type, PlFont *out);

// The 8-byte header the font engine's decoder looks for in front of a font: the "already decoded" marker and the
// size as the console's obfuscated header carries it. Exposed for the self-tests.
void pl_font_header(uint8_t out[8], uint32_t size);
