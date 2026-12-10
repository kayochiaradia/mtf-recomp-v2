# The project's own fonts: what was read

What was read for the font set and the button icons (decision `0011-own-font-set.md`), with source, version or commit,
and licence, and what was done with it. No code was copied: every file was written for this project.

## Fonts used as sources (SIL Open Font License 1.1)

| Source | Pin | Used how |
|---|---|---|
| Noto Sans 2.015, Regular and SemiCondensed, unhinted TrueType | notofonts.github.io at 28b15b4b43b7bed62b5cf6e6b0b5ff5846270535 (`fonts/NotoSans/unhinted/ttf/`) | outlines of Latin, Greek and Cyrillic in every text type (SemiCondensed in type 3); the letters in the button icons (Regular, grown to the console's weight; Bold, pinned until 2026-12-09, is no longer used) |
| Noto Sans Math 3.000, Noto Sans Symbols 2.003, Noto Sans Symbols 2 2.008, unhinted TrueType | the same commit (`fonts/NotoSansMath/`, `NotoSansSymbols/`, `NotoSansSymbols2/` `unhinted/ttf/`) | the coverage additions no Noto Sans or Noto Sans CJK font has (math operators, technical symbols, arrows, pictographs) |
| Noto Sans CJK 2.004, the regional subset OpenType fonts JP, SC, TC, KR | noto-cjk at f8d157532fbfaeda587e826d4cd5b21a49186f7c (`Sans/SubsetOTF/`) | JP's kana, kanji and symbols merged into type 0; SC, TC and KR subset into types 1, 3 and 4; any of them for a coverage addition its type's region lacks |
| Their licence texts | latin-greek-cyrillic at ffaec0a756877220dbf718ce08b8479a0be82479 (`OFL.txt`); noto-cjk's `LICENSE` at the commit above | shipped beside the fonts (`OFL-Noto-Sans-Symbols.txt`: the OFL text with the three symbol fonts' copyright notices) |

## Encoding tables read (facts only)

- The WHATWG Encoding Standard's indexes (https://encoding.spec.whatwg.org/, `index-gb18030.txt` and `index-big5.txt`,
  both dated 2024-09-18, identifiers ff1c9a92... and 8dfc7710...; CC BY 4.0): which standard character GB 18030's
  editions give 39 of the private-use code points type 2 maps, and which Big5 characters the six ETEN cells Python's
  Big5-HKSCS codec leaves undecoded stand for. Written as pairs of code points in `tools/fonts/coverage.toml`; no file
  of it is kept or shipped.
- Python's own `big5hkscs` codec (the standard library) decodes the rest of Big5's ETEN rows, which cp950 places at
  U+F6B1 to U+F848 (`text_fonts.eten`).

Each file's SHA-256 is pinned in `tools/build/deps.py` (`FONT_PINS`). The OFL lets a font be modified and
redistributed, with the licence, under a name of its own when the original names a Reserved Font Name; Noto names
none, and the fonts here are renamed anyway (MTFR Sans, MTFR Sans SC/SC Ext/TC/KR, MTFR Buttons), each carrying the
original copyright and the OFL in its name table. The button font is a Modified Version of Noto Sans Regular (its letters)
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

## Compared with the console's fonts (2026-12-09)

The owner, looking at the game (2026-12-09): some of our fonts look different from the console's. Measured with
`tools/fonts/compare_console.py` (`fonts.md#comparing-with-the-console`) against the owner's firmware dump of the six
shared fonts, read on the developer's machine with the owner's permission; nothing of it entered the project, only the
numbers below. Per em, console / ours; before: the set of main fa794bb (`build/fonts` as built by `build_fonts.py`);
after: the set as changed below (`fonts.md#metrics`).

The changes, in the order made: the comparison tool; the letters scaled to the console's cap and x height (Noto Sans
times 1.1016; type 3, whose Latin is narrower on the console, from Noto Sans SemiCondensed times 1.0592), the console's
widths for the digits, the space, GB 2312's two-byte characters in type 1 and the Hangul in type 4, its vertical
metrics; the coverage additions (`fonts.md#what-we-ship`: `coverage.toml`, three more pinned Noto symbol fonts, the
private-use aliases; the set grew from 0xF9E000 to 0xFC2000 bytes of the 0x1100000); the icons redrawn to the
console's measured boxes, silhouettes and weights (`fonts.md#button-glyphs`; 0xFCB000; then the legacy pictographs, hands outlined with the player numbers kept clear of the palm, 0xFCE000).

| # | What | Before | After |
|---|---|---|---|
| 1 | cap height on `H` (types 0, 1, 4; 3) | 0.788 / 0.714 (type 0), 0.788 / 0.733 (1, 4); 0.765 / 0.733 (3) | 0.788 / 0.787 (0, 1, 2, 4); 0.765 / 0.756 (3) |
| 1 | x height on `x` | 0.589 / 0.536 (0), 0.589 / 0.543 (1, 4); 0.559 / 0.543 (3) | 0.589 / 0.590; 0.559 / 0.568 (3) |
| 1 | digits' advance (tabular on both) | 0.660 / 0.572 (0), 0.660 / 0.555 (1, 4); 0.529 / 0.555 (3) | 0.660 / 0.660; 0.529 / 0.529 (3) |
| 1 | space's advance | 0.333 / 0.260 (0, 2), 0.333 / 0.224 (1, 4); 0.283 / 0.224 (3) | 0.333 / 0.333; 0.283 / 0.283 (3) |
| 1 | code points below U+0250 whose advance differs by more than 2 % of an em | 265 (0), 106 (1), 192 (2), 168 (3), 169 (4) | 231, 67, 168, 154, 143 (letters drawn differently: no width table) |
| 2 | Hangul syllables at a full em (type 4) | 100 % / 0 % (ours 0.920) | 100 % / 100 % |
| 2 | Hangul compatibility jamo at a full em (type 4) | 100 % / 0 % | 100 % / 100 % |
| 3 | hhea line gap, type 3 | 0.500 / 0 | 0.500 / 0.500 |
| 3 | Windows ascent / descent | type 0 1.131 0.369 / 1.323 0.549; 1: 0.991 0.509 / 1.160 0.369; 2: 1.131 0.369 / 1.131 0.389; 3: 1.135 0.365 / 1.160 0.369; 4: 1.131 0.369 / 1.160 0.369 | the console's in every type, but type 1's ascent 0.994 (a GBK glyph needs it) |
| 4 | code points the console maps that ours lacks | 17 (0), 1 (1), 330 (2), 626 (3), 344 (4) | 0, 0, 0, 40, 0 (type 3: U+F7EF to U+F816, Big5 cells without a character) |
| 5 | Greek / Cyrillic letters at a full em, type 1 | 100 % / 0 %; 100 % / 2 % | 100 % / 100 %; 100 % / 100 % (with pinyin, quotes and GB 2312's other symbols) |
| 6 | icons whose box differs by more than 60 of 1024 units | 135 of 1,024 drawn by both | 0 (item E: the 54 legacy pictographs drawn); every icon within 56 (E057 spacebar, E080 to E082 sticks, E056 enter 48) |
| 6 | the main menu's icons, largest box difference (units) | E0A4, E0A5, E0E4, E0E5 45; E0AB 47; E0AE 51; E0B5, E0B6 32; E0EF, E0F0 10 | 0, 0, 0, 0; 1; 5; 1, 0; 8, 8 |
| 6 | the main menu's icons, stroke (console / ours) | E0A4 75 / 70, E0AB 92 / 68, E0B5 68 / 50, E0B6 69 / 60, E0E4 296 / 263 | 75 / 75, 92 / 92, 68 / 68, 69 / 69, 296 / 299 |
| 6 | letters' stroke over height (E0A4 L, E0A0 A, E0E0 A, E0A6 ZL, E0C1 L; console / ours) | 0.130, 0.141, 0.159, 0.147, 0.161 / Noto Sans Bold's 0.174 to 0.192 | 0.130 / 0.129, 0.141 / 0.141, 0.159 / 0.159, 0.147 / 0.140, 0.161 / 0.157 |
| 6 | letters' width (E0A0 A, E0A2 X, E0C1 L; console / ours) | | 474 / 426, 430 / 388, 242 / 205: the console's letters are wider (L and R the same: 288 / 280, 352 / 351) |
| 6 | silhouettes of another kind | L/R (rounded rectangle against one rounded corner), ZL/ZR (a rectangle under a bar against a large and a small rounded corner), SL/SR (a pill against one rounded side), sticks (rings seen from above against a cap on a foot), stick clicks, the octagonal gates (drawn as shoulders), the d-pad's direction (a filled arm against a triangle), the older shoulder outlines, a news page, a bag, a tilted Joy-Con, a TV, a power key | the console's kind for each, drawn as our own recipes |

Facts learnt on the way (numbers and words only): the console's types 0, 1, 2 and 4 share one Latin design (the same
heights and advances), type 3 has its own; the console's type 2 holds no ASCII letters or digits (its role is the
symbols and accented letters GB 2312 lacks); its types 2 and 4 map the C0 controls to an empty glyph a space wide; its
Windows ascent and descent equal each font's box; the box of 828 units (x 103 to 931) first taken as typical of the
console's icons is that of its legacy pictographs and empty squares: its face buttons are 976 units wide, wider than
ours (940). The console's icons fill nearly the whole em: most boxes reach x 15 to 1009 and y -100 to 880. Its
L and R round only the outer top corner, ZL and ZR a large outer and a small inner top corner, SL and SR the outer
side; its sticks are drawn from the front and above, a cap on a foot; E049 to E051 are a stick in an octagonal gate,
with L and R: the left and right sticks (the set had drawn E050 and E051 as shoulders). A pressed stick reaches y -228
and 1030, past the line box. The console's letters weigh between Noto Sans Regular and Bold (0.13 to 0.16 of their
height against 0.11 and 0.18); in ZL, ZR, SL and SR the second letter is smaller, on the same baseline.

## Measured in the game (this project's runtime)

With a scratch trace of `nn::fontll::ScalableFontEngine` (not kept, `fonts.md#measurements`): the game has a 512 KB
and a 50 KB engine for the built-in fonts and seven 600 KB text engines that load its own CFF fonts with the built-in
ones behind them; it prefills ASCII at boot; a character its fonts lack is checked font by font with
`CheckGlyphExist`, and a code point no font has is never acquired; each glyph is acquired once per engine and kept.
Every `LoadFont` of the set returned error 0 in pt-BR, ja, ko, zh-Hans and zh-Hant. Without the set, the icons the
routes to the main menu check are U+E0A4, E0A5, E0AB, E0AE, E0B5, E0B6, E0E4, E0E5, E0EF and E0F0.
