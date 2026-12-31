# The built-in fonts (pl:u) and the button icons

## What it is

The console's built-in fonts, which a game reaches through `nn::pl` (`GetSharedFontLoadState`,
`GetSharedFontAddress`, `GetSharedFontSize`, which call `GetBuiltInFontData` in this SDK) and the service `pl:u`
(`nn::pl::sharedresource::detail::IPlatformSharedResourceManager`): a shared memory holding six fonts, and where each
lies. The console's fonts are part of its firmware, which this project never reads. The project ships its own set
instead (decision `0011-own-font-set.md`): five text fonts made from free fonts (Noto Sans and Noto Sans CJK, SIL Open
Font License 1.1) and a button-icon font drawn for the project, which can show the buttons of the controller in the
player's hands.

What the game does with them (measured, `docs/research/own-fonts.md`): its text engines load its own fonts from the
game's files and the built-in ones behind them; a character its own fonts lack is looked up in the built-in fonts in
turn (`CheckGlyphExist` font by font). That is how the substitute `?`, a few symbols and every button icon reach the
screen: the icons are private-use code points (U+E000 to U+F1FF) that only type 5 draws. Before this set the game drew
`?` where its texts name a button ("Aperte ? + ?" on the title screen).

## How it works

### The shared memory

`runtime/sdk/services/pl.c` serves two commands, read from the SDK's client (`GetPlatformSharedResourceManager` at
`sdk+0x521e30` and the proxy's methods):

- **2000** (the name is not in the SDK): the shared memory's handle, copied, and its size (raw u32). The client maps
  it read-only and keeps its address.
- **2010** `GetBuiltInFontData`: in, u8 type and u8 flag (`GetBuiltInFontData`'s bool); out, u8 loaded, then at 4 the
  font's record: u8 type, u8 flag, at 8 the u32 offset in the shared memory, at 12 the u32 size. The client turns the
  record into `{type, flag, address = base + offset, size}` (`sdk+0x520ff0`).

`runtime/sdk/services/pl_fonts.c` makes the shared memory once, at the first command (0.55 to 1.10 s into the boot
on the test PC): the six files of the set (or the `shared-font` option's), each behind an 8-byte header, in type
order, at 4-byte aligned offsets, the whole rounded up to a page. Before the image is copied into the shared memory,
the button font's character map is set for the run's controller family (below). Then the game maps it.

- The header is what the font engine's decoder (`nn::fontll::ScalableFontEngineHelper::Decode`) takes as "already
  decoded": the marker `7f 9a 02 18`, then the size XOR `0x49621806`, big-endian (nxnative's notes,
  `docs/reference/services.md` "Shared font address").
- The offset given is past the header (as the console's: the offset and size do not count the header), so a reader
  that hands the address to the font engine gets the font itself.
- A type outside 0 to 5 is a fatal error naming it (the console's answer is not established).

### What we ship

One font per type, each with names of its own (the font engine reports a family name; the game loads several fonts
into one engine). Built by `tools/fonts/build_fonts.py` into `build/fonts/` (measured 2026-12-09, fontTools 4.69.1,
skia-pathops 0.9.2):

| Type | The console's role | Our file | Family | Made from | Glyphs | Code points | Bytes |
|---|---|---|---|---|---|---|---|
| 0 | standard: Latin, Greek, Cyrillic, Japanese and symbols | `standard.ttf` | MTFR Sans | TrueType drawn from Noto Sans (Latin, Greek, Cyrillic) and Noto Sans CJK JP (its kanji within the cp932 repertoire, every kana and symbol it has), the coverage additions | 11,850 | 12,159 | 2,804,040 |
| 1 | Chinese simplified | `chinese-simplified.otf` | MTFR Sans SC | Noto Sans CJK SC cut to what it has (GB 18030), its CFF outlines kept; its Latin, Greek and Cyrillic from Noto Sans | 30,709 | 30,891 | 6,915,336 |
| 2 | Chinese simplified extension | `chinese-simplified-ext.ttf` | MTFR Sans SC Ext | Noto Sans (TrueType), the coverage additions (symbols, enclosed and parenthesised forms, CJK punctuation, squared words, GB 18030's private-use aliases) | 3,267 | 3,332 | 392,272 |
| 3 | Chinese traditional | `chinese-traditional.otf` | MTFR Sans TC | Noto Sans CJK TC within the cp950 (Big5) repertoire with every symbol, kana and Latin letter, CFF kept; its Latin, Greek and Cyrillic from Noto Sans SemiCondensed; the coverage additions (Latin Extended-A, Greek and Cyrillic letters, combining marks, Big5's ETEN cells) | 16,372 | 16,726 | 3,631,956 |
| 4 | Korean | `korean.otf` | MTFR Sans KR | Noto Sans CJK KR within the cp949 repertoire with every symbol, CFF kept; its Latin, Greek and Cyrillic from Noto Sans; the coverage additions | 19,522 | 19,750 | 2,712,404 |
| 5 | Nintendo extension: button and system icons | `buttons.ttf` | MTFR Buttons | our drawings (`tools/fonts/buttons.toml`), letters from Noto Sans Regular | 468 | 1,028 | 100,016 |

The six take 0xFCE000 bytes of shared memory; the console's six take 0x10A159C of its 0x1100000. Types 1, 3 and 4
keep their CFF outlines because TrueType made them 24.5 MB together, over 0x1100000 (measured on the first build). The
font engine loads CFF: every `LoadFont` of the set returned error 0 in ja, ko, zh-Hans and zh-Hant (below; measured on
the set before the coverage additions). With the `shared-font` option the files may be anything the engine loads; at
most 64 MiB each, not a collection (`.ttc`).

Coverage: each type maps every code point the console's font of the type maps, but 40 in type 3 (below). The rule
above gives most of them; `tools/fonts/coverage.toml` lists the rest per type, as code point ranges measured with the
comparison tool (a character set: no glyph or width of the console's): characters to add, each drawn from the first
pinned font that has it (the type's Noto Sans, the Noto Sans CJK fonts with the type's region first, then Noto Sans
Math, Noto Sans Symbols, Noto Sans Symbols 2); C0 controls, mapped to an empty glyph a space wide as on the console
(types 2, 3, 4); and private-use code points the console's font maps, each pointed at the glyph of the standard
character an encoding standard gives it: in type 2 the 39 of GB 18030 that its 2005 and 2022 editions moved to
standard characters (vertical punctuation, ideographic description characters, ideographs), in type 3 the 367 of
Big5's ETEN rows (cp950 puts Big5 C6A1 to C8FE at U+F6B1 to U+F848; Big5-HKSCS decodes them: circled and
parenthesised numbers, small roman numerals, Kangxi radicals, kana, Cyrillic) and the `fi`, `fl` ligatures at U+F001,
U+F002. A CJK compatibility ideograph whose canonical ideograph the font has points at that glyph. Symbols and letters
drawn from Noto Sans and its symbol fonts are scaled with the Latin letters, set a full em in the letterlike-to-arrows
blocks (U+2100 to U+2BFF) where the console's CJK fonts are (not type 3), and brought inside the console's Windows box
when taller. Still missing: type 3's 40 code points U+F7EF to U+F816 (Big5 C8A5 to C8CC), which no encoding table
gives a character (the WHATWG Encoding Standard's Big5 index has none); the console's font draws pieces of digit
pairs there, which no text spells.

Also in `build/fonts/`: `ui-ellipsis.ttf` ([below](#ui-ellipsis)), the menu's faces ([below](#the-menus-faces)), `buttons.map` (below), the licences (`OFL-Noto-Sans.txt`, `OFL-Noto-Sans-CJK.txt`,
`OFL-Noto-Sans-Symbols.txt` for Noto Sans Math, Symbols and Symbols 2, `OFL-MTFR-Buttons.txt`, `OFL-Atkinson-Hyperlegible-Next.txt`, `OFL-Encode-Sans.txt`) and `stamp.json` (what
the build was made from, which sources each font drew from, and each file's SHA-256).

### UI ellipsis

The ellipsis (U+2026) is drawn at two heights in the set. The standard face (type 0) has the CJK style one, centred
on the line (glyph y 314 to 446 of 1000, measured 2026-12-12 on `build/fonts`, no `locl` or other GSUB alternative in
the font), as have the simplified, traditional and Korean faces. The SC Ext face (type 2), drawn from Noto Sans, has
the Latin one on the baseline (y -15 to 133, as the full stop). The game's own text and the shared fonts are not
changed: the console's type 0 is what the game asks for. Our own interfaces (the setup program and the in-game menu)
choose the face of U+2026 by the language, so that "Choose file..." and the menu's "..." texts read as in Latin
typography:

| Language | U+2026 comes from | Source for the style |
|---|---|---|
| every language whose face is the standard one but Japanese (en, pt-BR, es, fr, de, it, nl, ru and the rest) | SC Ext (baseline) | Latin typography sets the ellipsis on the baseline |
| ja | the standard face (centred) | not verified: W3C jlreq (read 2026-12-12) fixes only its spacing and that two of them are inseparable, not its height; kept as before |
| zh-Hans, zh-Hant | the language's face (centred) | W3C clreq 5.4.1: the Chinese ellipsis is six dots, "horizontally and vertically centered within its character frame" |
| ko | the Korean face (centred) | not verified: W3C klreq 6.4 (abbreviation, ellipsis and repetition) is still "TBD"; kept as before |

How, without changing a font in the game: the in-game menu (`runtime/ui/ui_font.c`, `ui_fonts_prefer`) looks U+2026
up in SC Ext first when the language's face is the standard one and the language is not Japanese; the lookup of every
other character is unchanged. egui, which the setup program uses, can only order whole faces, so the build also
writes `ui-ellipsis.ttf` (`tools/fonts/build_fonts.py`, `ui_ellipsis`): the SC Ext face cut to U+2026 alone, named
"MTFR Sans Ellipsis", put before the standard face in the order of the Latin-script languages
(`launcher/setup/src/appearance.rs`). A cut of a Noto Sans font is a Modified Version under the SIL OFL 1.1: the
licence and notices of the name table are kept, the Noto fonts reserve no name, the file takes a name of its own as the
others do, and `OFL-Noto-Sans.txt` is already shipped beside it; the file is not sold apart. The launcher uses the
system's message boxes and has no font of its own. Tests: `tests/test_fonts.py` (the cut holds U+2026 only, its
glyph is on the baseline), `runtime/tests/test_ui.c` (`t_glyphs`: the face and the glyph's height per language),
`launcher/setup/src/capture.rs` (`ellipsis_tracks_the_language_in_an_open_window`: the rendered glyph's height per
language).

### The menu's faces

The settings menu is set in fonts of its own (plano-50): three files beside the console's set, which the game never
sees (they are not in the shared memory) and which only `runtime/ui/ui_font.c` opens.

| File | What it is | Source, fetched by `tools/build/deps.py` with its SHA-256 |
|---|---|---|
| `menu-regular.ttf`, `menu-bold.ttf` | Atkinson Hyperlegible Next 2.001, Regular and Bold, byte for byte | its project, `googlefonts/atkinson-hyperlegible-next` at `7925f50f` |
| `menu-display.ttf` | "MTFR Display": the program's name in the banner. The variable Encode Sans at weight 900 and width 95, its overlaps removed, cut to ASCII (`menu_display` in `build_fonts.py`) | `google/fonts` at `3908f69b`, `ofl/encodesans` |

All are under the SIL Open Font License 1.1, and both licence texts are shipped with them. Encode Sans reserves its
name, so the cut takes another one; Atkinson Hyperlegible Next reserves none.

`ui_font.c` looks a character up in the text's own font first (`UiFont`), then as for any text: the standard font, then
the CJK fonts. Atkinson Hyperlegible Next covers every letter of our Latin languages (measured 2026-12-30 with
fontTools over the 14 files of `assets/strings`: it lacks only the micro sign and the arrow U+2192, which come from the
standard font) and no Cyrillic, so in Russian the menu's texts are all in the standard font, and no word mixes two.
In Chinese, Japanese and Korean the ellipsis stays the language's own ([above](#ui-ellipsis)). The menu's bold is the
bold file; the standard font has one weight, and its bold is its outline made thicker, as before. Tests:
`tests/test_fonts.py` (the files are the runtime's, the display cut does not use the reserved name),
`runtime/tests/test_ui.c` (`t_glyphs`: which face draws the letters in each language).

### Metrics

The numbers are the console's, measured on the owner's firmware dump with `tools/fonts/compare_console.py` (below);
ours are on a 1000-unit em (`tools/fonts/text_fonts.py` `TYPES`).

- Vertical: the console's text fonts put the ascent at 880 and the descent at 120 of 1000 (901 and 123 of 1024 in those
  on a 1024-unit em), the typographic line gap at half an em and hhea's at 0 (type 3: half an em), and the Windows
  ascent and descent at each font's box: 1131 / 369 for types 0, 2 and 4, 991 / 509 for type 1, 1135 / 365 for type
  3. The game places a fallback glyph by these, so ours are the same, the Windows pair raised only where a glyph of the
  type's code page (cp932; GBK for types 1 and 2; Big5; cp949) reaches further, so none the role needs is cut: type 1's
  ascent is 994. Glyphs beyond the code page may reach past them, as the console's fonts have none like them: the
  vertical kana repeat marks U+3031 and U+3032 (1.323 em up, 0.549 down) in types 0, 1, 3 and 4, Latin capitals with
  stacked marks, and in type 2 U+210A (0.429 down).
- Letters: Latin, Greek and Cyrillic are Noto Sans' scaled to the console's cap and x height, measured on `H` and `x`
  (one factor for both axes, so the shapes and side bearings keep their proportions). The console's types 0, 1, 2 and
  4 share one Latin design, 0.788 and 0.589 em: Noto Sans times 1.1016. Its type 3 has its own, narrower, 0.765 and
  0.559: Noto Sans SemiCondensed times 1.0592 (its small letters average 0.508 em wide, the console's 0.516; Noto
  Sans' would be 0.561).
- Widths of the classes the console sets alike: every digit 0.660 em (type 3: 0.529), centred; the space and the
  no-break space 0.333 (0.283); in type 1 every character GB 2312 encodes in two bytes (its symbols, quotes, pinyin,
  Greek and Cyrillic) a full em, centred; in type 4 the Hangul syllables, compatibility jamo, parenthesised and
  circled Hangul a full em (Noto Sans CJK KR draws them 0.92), centred. Every other advance is the glyph's own: no
  width is copied glyph by glyph.
- In the subsets (types 1, 3, 4) the Latin, Greek and Cyrillic letters the CJK font draws narrower than an em are drawn
  anew from Noto Sans; those it draws a full em wide (type 3's §, ±, ×, ÷) stay its own. Full-em characters are moved
  to the middle of the em with their outlines and subroutines kept (`tools/fonts/cff_glyphs.py`).
- The button font is on 1024 units with the console's values, each icon centred on y = 390, the middle of that line box;
  each icon's size and position follow the console's (Button glyphs).
- No hinting: the engine renders the game's own fonts, which are unhinted CFF.

### Button glyphs

The icons sit at the code points the console's extension font uses, each with the meaning it has there
(`buttons.toml` `[code]`: `f` the function, the game's button it names; `g` the glyph of the Nintendo set; `s = "o"`
the outlined style). Of the 1,022 code points of the console's range (U+E000 to U+E1FF, U+F000, U+F003 to U+F1FF), 224
are drawn (the 54 legacy pictographs among them: our own drawings of faces, weather, card suits, hands, direction
block patterns and device pictograms, below); the 744 the console leaves empty show an empty square, as the
console's (x 104 to 920, y -17 to 797, 56 wide; also the font's missing glyph). Every drawing is a recipe of `buttons.toml`: a base (disc, ring, plate, trigger, rail, stick, d-pad, key cap...) and a mark
(letters of Noto Sans Regular or a shape of the file's library), combined with path booleans; no outline comes from
the console.

The legacy pictographs (E007 to E088 where the console has them) are our own drawings: a recipe per glyph in
`buttons.toml`, each `fit` to the console's measured box (`stretch`), the strokes of the bases' weights. The hands
(E058 to E066) are outlined like the console's (a band 66 wide inside the edge), and a player number is a numeral cut
into the empty palm, never across the outline (tests `test_the_player_numbers_sit_inside_the_outlined_hands`). The
eight direction patterns (E020 to E027) are six square blocks turned to face each way
(`test_each_direction_has_six_blocks_in_its_measured_box`). Measured 2026-12-10, commit of this change, the
comparison tool against the owner's dump: 0 icons over 60 units (30 before), the largest 56.

Sizes, positions, silhouettes and weights follow the console's icons, measured on the owner's firmware dump with the
comparison tool (below) as numbers only: each icon's ink box, its contours' boxes, stroke widths, and corner radii
solved from contour areas. The bases, on 1024 units (x, y of the box):

| Base | The console's icons | Drawn as |
|---|---|---|
| `disc`, `ring` | face buttons, +, -, HOME, power (E0E0, E0A0) | a circle at y 390, radius 487 (x 25 to 999); the ring 77 wide |
| `plate.l`, `plate.r` (`.o`) | L, R (E0E4, E0A4) | a rectangle x 15 to 1009, y -44 to 823 with only the outer top corner rounded (293); the frame 78 wide |
| `trigger.l`, `trigger.r` (`.o`) | ZL, ZR (E0E6, E0A6) | x 20 to 1005, y -102 to 882, the outer top corner rounded 420 and the inner 175 |
| `rail.l`, `rail.r` (`.o`) | SL, SR (E0E8, E0A8) | x 15 to 1009, y -15 to 794, the outer side's two corners rounded 292 |
| `pill.o`, `oval.o`, `para.l.o`, `side.l.o`, `sidez.r.o`, `trap.o` | the older shoulder outlines: L, R (E052), ZL, ZR and C (E054, E04A), L, R (E004), L, R side on (E083), ZL, ZR side on (E085), Z (E04B) | a rounded rectangle, an ellipse, a parallelogram, a side view, a key wider at the top; each at its measured box |
| `stick`, `stick.o` | sticks (E100, E0C0) | a cap seen from the front and above (x 10 to 1014) on a foot down to y -124, its top face open with a rim 39 wide inside (outlined) or a filled ellipse (solid) |
| `press`, `press.o` | stick clicks (E103, E0C3) | the stick lower (down to y -228) under an arrow pointing down (x 203 to 814, y 618 to 1030) with a gap of 40 |
| `gate.o` | E049 to E051 | a stick in an octagonal gate (x 5 to 1019), with L and R at E050 and E051: the left and right sticks |
| `dpad`, `dpad.o` | the d-pad (E110, E0D0) | a cross x 24 to 1000 with square corners, arms 322 wide (solid) or 370 with an outline 68 wide; a direction is a triangle near the arm's tip (187 by 164 cut out of the solid cross, 182 by 159 drawn in the outlined one) |
| `square`, `square.o` | capture, the boxed marks (E0F5, E151) | x 24 to 1000, y -98 to 877, square corners, the frame 69 wide |

The four direction buttons (E0AA) are rings 176 in radius and 68 wide, the one meant filled and 195 in radius; the
outlined + and - (E0B5, E0B6) a plus x 100 to 924 with arms 278 wide and a bar y 257 to 521, both 68 wide; the +
and - in a disc (E0EF, E0F0) bars 500 long and 101 wide. Letters are 476 tall in a ring and 510 in a disc, their middle
22 above the circle's, 488 (outlined) and 524 (solid) on L and R, 400 and 413 on ZL and ZR, whose second letter is 0.86
as tall on the same baseline (SL, SR: 0.85). Their weight: the console's letters measure a stroke of 0.130 to 0.147 of
their height on outlined icons, 0.144 to 0.159 on solid ones, 0.161 to 0.175 on sticks; Noto Sans Regular's 0.104 to
0.119 and Bold's 0.174 to 0.192, so the letters are Noto Sans Regular grown by an offset (`letter_bold`, a base's
`text_bold`: 1.1 % to 3.2 % of the letter's height on each side) to the console's weight. Pictograms take the box the
console's icon has at each code point (`fit` in `[code]`: the drawing scaled alike on both axes into it; `stretch` for
the six pixel letters E030 to E035 and the four arrows E019 to E01C, which fill a square cell on the console).

The four-button cluster (E0AA to E0AE, E0CA to E0CF, E0EA) is the face buttons with one or two marked: the game
writes E0AE for "the left face button" in its shot prompts. Every controller family keeps the cluster; a family whose
letters decide the buttons (layout `label`) moves the mark to where that button is on the pad, and the keyboard shows
the keys of A, B, X and Y. It is never the d-pad (`test_the_button_cluster_is_never_the_dpad`).

The same font carries one glyph set per controller family. `buttons.map` (written with the font) says, for each family
and face layout, which glyph each code point shows. The font's character map is one format 4 subtable written by hand
so that every icon code point goes through its glyph id array: choosing a family writes one 16-bit glyph id per code
point (`pl_buttons_slot`, `pl_buttons_apply`). The keyboard shows the key the keyboard map gives each button (its first
key), and the sticks and the d-pad as four small keys: composite glyphs whose four component glyph ids are pointed at
the small key caps (`pl_buttons_components`). `tools/fonts/glyph_map.py` is the Python twin of that code, used by the
tests and the specimen sheet.

| `button-glyphs` | Controllers (`input.md#for-button-icons` names) | The game's A, B, X, Y | L, R, ZL, ZR | +, - |
|---|---|---|---|---|
| `nintendo` | Switch 2 Pro Controller, Joy-Con 2, Switch Pro Controller, Joy-Con; no controller | A, B, X, Y | L, R, ZL, ZR | +, - |
| `xbox` | Xbox One / Series | `label`: A, B, X, Y; `position`: B, A, Y, X | LB, RB, LT, RT | menu, view |
| `xbox360` | Xbox 360 | as `xbox` | LB, RB, LT, RT | start (forward), back |
| `playstation` | DualSense, DualShock 4 | circle, cross, triangle, square (by position either way) | L1, R1, L2, R2 | options, share |
| `dualshock3` | DualShock 3 | as `playstation` | L1, R1, L2, R2 | START, SELECT |
| `steam` | Steam Deck / Steam Controller | as `xbox` | L1, R1, L2, R2 | menu, view |
| `generic` | Generic gamepad, any other | the four face buttons with the pressed one marked | L1, R1, L2, R2 | START, SELECT |
| `keyboard` | Keyboard | the keyboard map's keys (L, K, I, J by default) | Q, O, E, U | ESC, TAB |

The face layout is the `face-buttons` option (`../../user/controllers.md#face-buttons`): with `label` the game's A is
the button printed A, with `position` the button where a Switch controller has A. Sticks, stick clicks and the d-pad have
one drawing for every gamepad family.

### A player's own layout

With `gamepad-map` ([input.md](input.md#a-players-own-layout)) the game's A may be the pad's ZL. `pl_buttons_layout` then
gives each code point of a moved button the glyph the pad's button has in the same style: the same place in the list
when both buttons have as many code points, else the nearest one (the styles lie together). The clusters of four keep
their drawing, and the keyboard's icons follow `keyboard-map` alone.

### Button pictures in texts

Most texts do not take their buttons from the font. The text style's field +0x9C chooses: 4, the default, draws the
codes 0x81 to 0x86, 0x8D to 0x90 and 0x94 to 0xDE from the pictures of the game's `layout/sys_padicon.narc` (107; their
pointers from `NRO+0x3EC4F58`, 8 bytes a code from 0x80; the test `0x11C5180`). 0, 1 and 3 turn the code into a letter of
the font above (`0x11CA0E0`). Of the texts in 1,228 layouts 26 choose one of those; the rest stay with the pictures, and
so do the messages with a button (read in the code and counted, 2026-12-30).

So `button-glyphs` does not reach them: they are always the game's drawings of a Nintendo pad. What can be right is the
letter. With `face-buttons` at `position` on a pad that prints A, B, X, Y in Xbox's places (`xbox`, `xbox360`, `steam`)
the button that does A's job says B, and with a player's own layout it may be any of the four; until 2026-12-30 the
pictures still said A. The generated code now asks `text_icon` where a picture is taken from the list
(`recomp/versions.py` `TEXT_ICON_SITES`: the measure, the text drawn at once, the text kept as a part), and it gives the
picture of the letter on the pad's button (`pl_buttons_letters`), in the plain and the red set. It follows the font's
icons, so it changes with them, and the full glyph cache makes the texts take their pictures again. With `label`, a
Nintendo pad, a PlayStation pad or the keyboard and no layout of the player's own, every picture is the game's.

Not changed: a layout that puts one of the four on another button (ZL) keeps the game's letter; the pictures of the four
buttons with one marked (0x95 to 0x98) show the place on a Nintendo pad, which with `label` on an Xbox pad is not the
place of that letter; and with a DualSense or the keyboard the pictures still show Nintendo's letters. Drawing every
controller's own buttons there would need pictures of ours in the place of the game's.

### Chosen at start

The game draws its first icons 0.59 s into the boot (U+E0B5, E0B6, E0EF, E0F0, while it lays its texts out, before the
title movie; measured with null graphics, pt-BR, 2026-12-07). The first family is chosen when the shared memory is made:

1. Player 1's look (`input_player1_look`) gives the family by the table above; a named value of the option is used as it
   is, for the whole run. Nothing waits for a controller still to connect: the icons change when it does.
2. The glyph ids are written into the image; the log says `pl: button icons: <family> (<layout>) for player 1's
   <controller>`.

### Changed while the game runs

With `auto` the icons follow the device in player 1's hands: a controller that connects, then whichever of the
controller and the keyboard was pressed last (`input.md#for-button-icons`). Three places keep an icon once it was drawn,
and each has to let go of it:

1. The font. `pl_buttons_refresh` applies the new family to a copy of the font as built and writes it over the shared
   memory (`kern_shmem_write`).
2. The game's glyph cache, one for all its texts. NRO+0x11DBF60 runs once a step; when the cache's error (+0x1CEC) is
   not 0 it makes every text due, waits for the threads that draw glyphs, empties the cache and clears the error: the
   game's own answer to a full cache. The generated code asks `glyph_cache_full` at the load of that error
   (`recomp/versions.py` `GLYPH_CACHE_SITES`), which calls `pl_buttons_refresh` and answers "full" once after a change.
3. The SDK's font engine (iType). `map_char` keeps the glyph of each character in a table a font, so it went on giving
   the old family's glyph after 1 and 2 (seen on screen, 2026-12-23). `runtime/sdk/override/ov_font.c` takes
   `map_char` over by name: for U+E000 to E1FF it empties that place, then calls the lifted function. Its cache of glyph
   images is keyed by character and glyph, so it needs nothing.

Input's observer only sets a flag; the rest is on the game's thread, between steps. Two changes are at least 0.5 s
apart, so two devices used at once cannot keep the game laying texts out; a change that comes sooner waits. When player
1's controller leaves, the icons stay until the next device is used. A change is logged: `pl: button icons: now <family>
(<layout>) for player 1's <controller>`.

### Rebuild

`uv run python tools/fonts/build_fonts.py [--out DIR] [--jobs N] [--force]`; `tools/build/build.py` runs it for a game
build. It fetches the pinned sources once into `build/deps/dl/` (`tools/build/deps.py` `FONT_PINS`: Noto Sans 2.015
Regular and SemiCondensed, Noto Sans Math 3.000, Noto Sans Symbols 2.003 and Noto Sans Symbols 2 2.008 from the
Noto project's site at commit 28b15b4b, the regional subsets of Noto Sans CJK 2.004 from noto-cjk at f8d15753, both
licence texts; each SHA-256 checked, a mismatch refused), builds the five text fonts in parallel (`text_fonts.py`, with
`cff_glyphs.py` for the subsets' glyphs and `coverage.toml` for the additions) and the button font with its map
(`button_font.py`), writes the licences, refuses a set that does not fit the console's 0x1100000 bytes, and writes
`stamp.json`. A build is kept while its stamp (the pins, the scripts, `coverage.toml`, `buttons.toml`, fontTools' and
skia-pathops' versions) is unchanged. It prints any character of `coverage.toml` no source has. Measured: 29.6 s with
4 jobs, the Chinese simplified font the longest (28.6 s); 0.5 s when up to date.

### Install

The fonts are made from free fonts and the project's drawings, nothing of the game or the console, so they travel with
the runtime: an installation has them in `fonts/` beside the executable, with the four licence texts. The runtime
looks in the `font-dir` option's folder (a checkout's `build/fonts` by default), then in `fonts/` beside the
executable; with neither holding `standard.ttf` it stops and says how to build them.

## What the console does

The system's font data (standard, Chinese simplified and its extension, Chinese traditional, Korean, and the Nintendo
extension with the controller button icons) sits in the shared memory `pl:u` gives, each font at an offset. Only
Nintendo controllers connect to the console, and the icons are always Nintendo's.

## What we do the same and where we differ

- Same: the commands, their layouts, a read-only shared memory, the header, the offset past it, the six types and
  the role of each (which scripts it covers), the vertical metrics, the letters' cap and x height, the widths of the
  classes the console sets alike (Metrics), the icons' code points and what each depicts. With a Nintendo
  controller, a pad script or no controller, the icons are Nintendo's buttons.
- Different: the shapes. The letters are Noto's, not the console's typefaces, so a fallback character's width can
  differ from the console's outside those classes (measured: in the standard font, 231 code points below U+0250
  differ by more than 2 % of an em; line breaks in system text were not compared); the icons are our drawings, at the
  console's boxes (every one within 56 of 1024 units, the legacy pictographs too), of the same kind and stroke weight.
  Still different there: the letters' design (Noto Sans: the console's A and X are about 10 % wider, the sticks' L
  18 %); the inner details of the pictograms (our drawings of a camera, a speaker, a Joy-Con...); the 54 legacy
  pictographs are our own drawings of what each depicts (never traced from the console's), each fitted to the box and
  stroke measured on the console's.
- Different (a PC improvement, the owner's decision, 0011): with another controller in player 1's hands the icons show
  its buttons. `button-glyphs=nintendo` gives the console's behaviour.
- Different: the shared memory is the set's size, page aligned (0xFCE000), not the console's 0x1100000.
- Same: the code points each type maps, but type 3's 40 ETEN cells that have no character (What we ship). Ours map
  more (Noto's repertoire within each type's rule: 4,031 more in type 0, 2,115 in 1, 2,471 in 2, 1,821 in 3, 1,717
  in 4): a character in none of the console's fonts shows with us where the console shows nothing.
- Assumption: the record's flag repeats the flag asked with (the game asks with 0); a Switch 2 trace of command 2010
  would verify it.
- Assumption: the types the Switch 2 has (`BuiltInFontTypeOunce`, at most 6 by `GetBuiltInFontDataSet`) are 0 to 5;
  the game asks for 0 and 5 in every language, 1 and 2 in zh-Hans, 3 in zh-Hant, 4 in ko (trace of 2026-12-07).

## Measurements

i9-11900K, RTX 5080 (NVIDIA 621.47), Windows 11 Pro 10.0.26200; branch `own-fonts` on main 8266fea; `avx2`.

| Date | Run | Result |
|---|---|---|
| 2026-12-07 | null graphics, ja, ko, zh-Hans, zh-Hant, 30 s each, `routes/main-menu-new-save.txt`, a scratch trace of `nn::fontll` (not kept) | every `LoadFont` of the set error 0: 168 to 170 loads each of MTFR Sans, MTFR Buttons and the language's font (ko: KR; zh-Hans: SC and SC Ext; zh-Hant: TC), the files whose SHA-256 `stamp.json` holds |
| 2026-12-07 | null graphics, pt-BR, 40 s, the same trace | the icon code points checked and drawn at 0.59, 21.1 and 32.1 s (above); each found in MTFR Buttons after MTFR Sans |
| 2026-12-08 | null graphics, pt-BR, gamepads on, no controller connected | the start's controllers known after a 0.56 s wait; keyboard icons; the boot went on (644 presents in 12 s) |
| 2026-12-08 | Vulkan, windowed, pt-BR, `routes/main-menu.txt` on a save with the tutorial done, `--gamepads 0` | the title screen's "Aperte L + R" with our L and R icons (`nintendo`); with `--button-glyphs playstation` L1 and R1; with `keyboard` the Q and O key caps. Screenshots under `build/screens-fonts-v1`, `-v3`, `-v4` (not in git: they show the game) |
| 2026-12-08 | Vulkan, the same with the five first-visit cards closed, `--button-glyphs playstation`, 63 s | the clean main menu at 57.8 fps; neither the cards nor the main menu show a button prompt |
| 2026-12-23 | on 46e6ec7 with this change; Vulkan, 3840x2160 pictures, pt-BR, `--gamepads 0`, a pad script that connects during the run: the title screen, and the beginner tutorial's court | "Aperte Q + O" becomes "Aperte L + R" when the pad connects, the keys again after a key, L + R after the stick; "Tab/Esc Terminar" becomes "-/+ Terminar". Every frame around the pad's connection saved (21 and 19 frames): the prompt is in each, none blank |

## Options

| Option | Variable | Default | Meaning |
|---|---|---|---|
| `button-glyphs` | `MTF_BUTTON_GLYPHS` | `auto` | the buttons drawn on screen: `auto` (the device in player 1's hands), `nintendo`, `xbox`, `xbox360`, `playstation`, `dualshock3`, `steam`, `generic`, `keyboard`; another value warns and is `auto` |
| `font-dir` | `MTF_FONT_DIR` | `build/fonts` | the folder of the project's set; `fonts/` beside the executable when it has none |
| `shared-font` | `MTF_SHARED_FONT` | empty | other fonts in place of the set's: a TrueType or OpenType file for every type, `system` (the system's font for every type: Arial on Windows, DejaVu Sans on Linux), or `<type>=<file>` items joined by `;` for those types only; a type 5 that is not the set's `buttons.ttf` shows its own icons, whatever the controller |

## How to test it

- `uv run python -m unittest tests.test_fonts` (no download, no build: made-up data): the text fonts' choice of code
  points, the metrics, every code point of the console's range listed once in `buttons.toml`, every glyph, shape and
  base it names, the face layouts, the keyboard names against `runtime/input/pad_map.c`, the hand-written character
  map read back by fontTools, a family and the keyboard applied as the runtime applies them, the shared memory's
  layout and the file names against `pl_fonts.c`; the icons' drawing rules (L and R round only their outer top corner
  and mirror each other, an outline is a band inside the edge, the d-pad's square corners and direction triangle, a
  code point's `fit` makes one variant per glyph and box, the letters grow to their height, E049 to E051 are sticks).
  `tests.test_font_compare`: the comparison tool below on tiny made-up fonts.
- Self-tests (`runtime/tests/test_services.c`, `test_input.c`): `services-pl-live` (the keyboard alone, a gamepad
  connecting, a key, the gamepad again, gone), `services-pl-forget` (the font engine's table), `services-pl` (six made-up fonts in a font folder:
  records, the shared memory, each header and font), `services-pl-parts` (the `shared-font` forms, the layout, a
  made-up font's character map slots and composite rewritten for a family and the keyboard, the families of the
  controller names), `input-look` (the wait for the start's controllers).
- `uv run python tools/fonts/specimen.py` draws `build/fonts-specimen.png`: each family's icons in rows, every code
  point of U+E000 to U+E15F, a line in each of the game's 14 languages with its fallback font. Look at it after a change
  to `buttons.toml`.
- In the game: `--gpu vulkan --window-focus 0 --pad-script docs/dev/game/routes/main-menu.txt --save-dir <a save with the tutorial done>
  --shots 1000-1650/50` and the title screen's prompt, once per `button-glyphs` value to check.
- Against the console's fonts, on a developer's machine that has a firmware dump of them: below.

### Comparing with the console

`uv run python tools/fonts/compare_console.py --console <dump folder> [--ours build/fonts] [--sheets
build/fonts-compare] [--no-sheets] [--list]` measures the set against the console's six fonts and exits 1 when a
number is over its threshold (each one printed as `over: ...`), 2 when a file is missing. Developer-only: neither the
build nor the gate runs it, because it needs a dump of the console's firmware fonts that the project never asks for
(decision 0011). The console's fonts are a measuring reference: decoded in memory (each little-endian word XOR
`0x06186249`, then the 8-byte header dropped; a bare TrueType file is taken as it is), never copied into the repository
or the build, and the only files the tool writes are the comparison pictures, refused inside the repository outside
`build/` (git-ignored). The dump's files are found by type: `0-standard.bfttf` ... `5-nintendo-extension.bfttf`, or the
firmware's names (`FontStandard.bfttf` ...).

What it prints, per text type (console / ours, per em): the code points the console maps and ours lacks (beyond
`KNOWN_GAPS`, each with its reason), the vertical metrics and the font's box, how far our glyphs at the console's code
points reach, the cap and x height measured on the outlines of `H` and `x`, the mean advance and the share at a full em
of each class (digits, space, Latin capitals and small letters, Greek, Cyrillic, kana, Hangul syllables and jamo,
ideographs, full-width forms), and how many shared code points differ in advance by more than 2 % of an em. For the
icons: each code point's box on a 1024-unit em and its stroke (twice the ink area over the outline's length), the
medians per drawing class of `buttons.toml` (the recipe's base), and the ten icons the game draws up to the main menu.

| Threshold | Value | Why |
|---|---|---|
| cap and x height | 0.01 em | the Latin part is scaled to the console's proportions (Metrics) |
| digits, space | 0.01 em | the two classes whose width the console sets for every glyph alike |
| full-width classes | at most 5 % short of the console's share | a class the console sets at a full em is ours at a full em |
| hhea and typographic metrics | 0.002 em | the console's, as numbers |
| Windows ascent and descent | from the console's to what our glyphs at the console's code points need | never below the console's; above it only where a glyph the console also maps would be cut (Metrics) |
| missing code points | none outside `KNOWN_GAPS` | each gap has a written reason (What we ship) |
| icon boxes | none more than 60 units of 1024 from the console's; the ten main-menu icons within 40 | Button glyphs |

The sheets (`--sheets`, default `build/fonts-compare/`): `text.png`, sample lines of each type with the console's line
in black above ours in blue at the same size, and `buttons-<n>.png`, every icon the console draws, its drawing on the
left in black and ours on the right in blue. They show the console's drawings: they stay in `build/`.

## Known problems

- `gamepad-map` changed in the menu moves the icons at the next change of device or the next start, not at once.
- The live change was seen between `keyboard` and `nintendo` (a pad script); no real controller was connected.
- Seen in the game: the `nintendo`, `playstation` and `keyboard` sets on the title screen. `xbox`, `xbox360`,
  `dualshock3`, `steam` and `generic` were seen on the specimen sheet only (`docs/tested/README.md#fonts`), and no
  real controller was connected.
- The Chinese, Japanese and Korean fonts were checked by the engine's `LoadFont` results and on the specimen sheet,
  not on the game's screen.
- The set as changed on 2026-12-09 (the console's metrics, the coverage additions, the icons redrawn to the console's
  boxes, 0xFCE000 bytes) was checked with the comparison tool, the specimen sheet and the tests only: its `LoadFont`
  results, the shared memory's size and the title screen's L and R in the game are still to be measured.
- The legacy pictographs (54 code points, Wii-era message icons) are drawn to the console's boxes and weights, but
  their inner details differ from the console's drawings (a face's expression, a hand's fingers): our own designs.
  Their `LoadFont`-side and in-game look were not checked, only the comparison tool and the sheets.

## Code files

`runtime/sdk/services/pl.c`, `pl_fonts.c/.h` (the shared memory), `pl_buttons.c/.h` (the button families);
`runtime/sdk/override/ov_font.c` (`map_char`); `runtime/input/input.h` (`input_player1_look`, `input_look_observe`); `tools/fonts/` (the set's build,
`buttons.toml`, the specimen sheet); `tests/test_fonts.py`; `plat_system_font` in
`runtime/platform/*/plat_*_file.c` (the `system` value).
