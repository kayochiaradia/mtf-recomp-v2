# tools/fonts

The project's own font set for the console's built-in fonts (`pl:u`, decision `docs/decisions/0011-own-font-set.md`):
five text fonts made from pinned Noto fonts and a button-icon font drawn for the project, with the map the runtime uses
to show the icons of player 1's controller. Reference: `docs/dev/reference/fonts.md`. Run with `uv` (fontTools and
skia-pathops are dependencies in `pyproject.toml`, Pillow a development one).

| File | Contents |
|---|---|
| `build_fonts.py` | The build: fetches the pins of `tools/build/deps.py` (`FONT_PINS`), makes the six fonts and `buttons.map` into `build/fonts/` in parallel, copies the licences, checks the set fits the console's shared memory, writes `stamp.json` (kept while the stamp is unchanged). `tools/build/build.py` runs it for a game build |
| `text_fonts.py` | Types 0 to 4: which code points each takes (the console's scripts, the cp932, cp950 and cp949 repertoires), Noto Sans merged with Noto Sans CJK JP as TrueType for type 0, the CFF subsets for types 1, 3 and 4, the Latin part scaled to the console's cap and x height, the console's widths for digits, space and full-em characters, its vertical metrics, the additions of `coverage.toml`, the names of their own |
| `coverage.toml` | The characters each text type adds to its rule's (the console's font of the type has them, measured): code point ranges to draw from the pinned Noto fonts, C0 controls, private-use aliases |
| `button_font.py` | Type 5: reads `buttons.toml`, draws each glyph (bases, marks, letters of Noto Sans Regular grown to the console's weight, path booleans, each icon at the console's measured box), writes the TrueType font with its hand-written format 4 character map and `buttons.map` (each family's glyph per code point, the keyboard's key caps and clusters) |
| `buttons.toml` | The icons' source: the shape library, the bases, the glyphs, every code point of the console's extension range with its function, the controller families and the keyboard |
| `glyph_map.py` | Reads `buttons.map` and applies a family to the font as `runtime/sdk/services/pl_buttons.c` does (its Python twin, for the tests and the specimen sheet) |
| `specimen.py` | Draws `build/fonts-specimen.png`: each family's icons in rows, every code point of U+E000 to U+E15F, a line in each of the game's 14 languages |
| `cff_glyphs.py` | Edits a CFF font's glyphs in place for `text_fonts.py`: draws one anew, moves one sideways keeping its subroutines, adds one, maps code points |
| `compare_console.py` | Developer-only: measures the set against the console's fonts (a firmware dump the developer has; decoded in memory, nothing of it written but comparison pictures under `build/`) and exits 1 over its thresholds. Not run by the build or the gate |
