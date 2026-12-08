# The project's own fonts: what was read

What was read for the font set and the button icons (decision `0011-own-font-set.md`), with source, version or commit,
and licence, and what was done with it. No code was copied: every file was written for this project.

## Fonts used as sources (SIL Open Font License 1.1)

| Source | Pin | Used how |
|---|---|---|
| Noto Sans 2.015, Regular and Bold, unhinted TrueType | notofonts.github.io at 28b15b4b43b7bed62b5cf6e6b0b5ff5846270535 (`fonts/NotoSans/unhinted/ttf/`) | outlines of Latin, Greek and Cyrillic in types 0 and 2; the letters in the button icons (Bold) |
| Noto Sans CJK 2.004, the regional subset OpenType fonts JP, SC, TC, KR | noto-cjk at f8d157532fbfaeda587e826d4cd5b21a49186f7c (`Sans/SubsetOTF/`) | JP's kana, kanji and symbols merged into type 0; SC, TC and KR subset into types 1, 3 and 4 |
| Their licence texts | latin-greek-cyrillic at ffaec0a756877220dbf718ce08b8479a0be82479 (`OFL.txt`); noto-cjk's `LICENSE` at the commit above | shipped beside the fonts |

Each file's SHA-256 is pinned in `tools/build/deps.py` (`FONT_PINS`). The OFL lets a font be modified and
redistributed, with the licence, under a name of its own when the original names a Reserved Font Name; Noto names
none, and the fonts here are renamed anyway (MTFR Sans, MTFR Sans SC/SC Ext/TC/KR, MTFR Buttons), each carrying the
original copyright and the OFL in its name table. The button font is a Modified Version of Noto Sans Bold (its letters)
and is OFL too (`OFL-MTFR-Buttons.txt`).

## Tools

- fontTools 4.69.1 (MIT): subsetting, the cubic-to-quadratic conversion, building TrueType fonts. skia-pathops 0.9.2
  (BSD-3-Clause): the path booleans of the icon recipes. Pillow (MIT-CMU, development only): the specimen sheet. Python
  dependencies of the tools, run with `uv`; none is shipped.

## Facts about the console and the SDK

- nxnative (`<home>\MarioKart8DeluxeRecomp\refs\nxnative` at 0dfd81e4, MIT; facts only): `docs/reference/services.md`,
  "Shared font address: BFTTF header or bare TTF" (the 8-byte header, read in phase 5a2:
  `audio-fonts-references.md`) and "Shared font stand-ins sized for the game's font engines": this game gives its
  built-in font engines 512 KB and 50 KB of work memory, a hinted font too large for the 50 KB one fails `LoadFont`
  with 201 and every lookup then misses, and each type should carry a name of its own because a game loads several
  types into one engine. Followed: the set is unhinted, each font has its own family name, and every `LoadFont` was
  checked (below). Its stand-ins are cut from a macOS system font; ours are made from pinned free fonts instead.
- The old project (`<home>\MarioTennisFeverRecomp`, `tools/system_fonts.py`): consulted only, for which types the
  game asks for and the idea of per-controller variants of the extension font; its approach (Roboto and the player's
  system fonts, one prebuilt file per controller kind) was not taken, and none of its code or drawings.
- The console's shared fonts (a copy that the setup of another of the owner's projects had decoded on the developer's
  machine from the owner's console; read with the owner's permission, kept in `build/` only, deleted 2026-12-08): facts
  only, written into the project as numbers and words: the six types' roles and scripts, their total size (0x10A159C
  of 0x1100000), the vertical metrics (`fonts.md#metrics`), and what each extension code point depicts (the
  `buttons.toml` `[code]` table's functions and meanings). No outline, glyph image, character map or file of it was
  copied, traced or kept; every icon is drawn from geometric primitives and Noto letters.

## Measured in the game (this project's runtime)

With a scratch trace of `nn::fontll::ScalableFontEngine` (not kept, `fonts.md#measurements`): the game has a 512 KB
and a 50 KB engine for the built-in fonts and seven 600 KB text engines that load its own CFF fonts with the built-in
ones behind them; it prefills ASCII at boot; a character its fonts lack is checked font by font with
`CheckGlyphExist`, and a code point no font has is never acquired; each glyph is acquired once per engine and kept.
Every `LoadFont` of the set returned error 0 in pt-BR, ja, ko, zh-Hans and zh-Hant. Without the set, the icons the
routes to the main menu check are U+E0A4, E0A5, E0AB, E0AE, E0B5, E0B6, E0E4, E0E5, E0EF and E0F0.
