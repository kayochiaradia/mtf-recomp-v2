"""Tests for the project's own font set (tools/fonts): the text fonts' choice of code points, the button-icon source
(tools/fonts/buttons.toml) and its families, the hand-written character map, and the glyph map applied to a made-up
font as the runtime applies it (tools/fonts/glyph_map.py is the Python twin of runtime/sdk/services/pl_buttons.c).

Made-up data only: no font is downloaded or built here (build_fonts.py needs the pinned Noto files; the specimen sheet
and the game runs check the built set: docs/dev/reference/fonts.md#how-to-test-it).
"""

import struct
import unittest
from io import BytesIO

from _load import ROOT, load
from fontTools.fontBuilder import FontBuilder
from fontTools.pens.ttGlyphPen import TTGlyphPen
from fontTools.ttLib import TTFont
from fontTools.ttLib.tables.DefaultTable import DefaultTable

text_fonts = load("tools/fonts/text_fonts.py", "text_fonts")
button_font = load("tools/fonts/button_font.py", "button_font")
glyph_map = load("tools/fonts/glyph_map.py", "glyph_map")
build_fonts = load("tools/fonts/build_fonts.py", "build_fonts")


def sfnt(tables: dict[bytes, bytes]) -> bytes:
    """A font file of the given tables (no checksums: the readers here do not check them)."""
    tags = sorted(tables)
    out = struct.pack(">LHHHH", 0x00010000, len(tags), 0, 0, 0)
    at = 12 + 16 * len(tags)
    body = b""
    for t in tags:
        data = tables[t] + b"\0" * (-len(tables[t]) % 4)
        out += struct.pack(">4sLLL", t, 0, at + len(body), len(tables[t]))
        body += data
    return out + body


def tiny_font(mapping: dict[int, str]) -> bytes:
    """glyphs .notdef, a, b and c (a composite of a, four times), its character map written by cmap_format4."""
    order = [".notdef", "a", "b", "c"]
    fb = FontBuilder(1000, isTTF=True)
    fb.setupGlyphOrder(order)
    fb.setupCharacterMap({0x41: "a"})
    pen = TTGlyphPen(None)
    pen.moveTo((0, 0)), pen.lineTo((0, 100)), pen.lineTo((100, 100)), pen.closePath()
    square = pen.glyph()
    comp = TTGlyphPen({"a": square})
    for dx in (0, 200, 400, 600):
        comp.addComponent("a", (1, 0, 0, 1, dx, 0))
    fb.setupGlyf({".notdef": TTGlyphPen(None).glyph(), "a": square, "b": square, "c": comp.glyph()})
    fb.setupHorizontalMetrics({g: (1000, 0) for g in order})
    fb.setupHorizontalHeader(ascent=800, descent=-200)
    fb.setupNameTable({"familyName": "Test", "styleName": "Regular"}, mac=False)
    fb.setupOS2()
    fb.setupPost()
    raw = BytesIO()
    fb.font.save(raw)
    font = TTFont(BytesIO(raw.getvalue()))
    table = DefaultTable("cmap")
    table.data = button_font.cmap_format4({cp: order.index(g) for cp, g in mapping.items()})
    font["cmap"] = table
    out = BytesIO()
    font.save(out)
    return out.getvalue()


class TextFontTests(unittest.TestCase):
    def test_the_types_are_the_consoles_six_minus_the_buttons(self):
        self.assertEqual([t.type for t in text_fonts.TYPES], [0, 1, 2, 3, 4])
        self.assertEqual(len({t.family for t in text_fonts.TYPES}), 5)   # one name per type: an engine loads several
        self.assertEqual({t.way for t in text_fonts.TYPES if t.type in (1, 3, 4)}, {"subset"})

    def test_a_merged_font_takes_latin_from_noto_sans_and_ideographs_within_the_code_page(self):
        spec = text_fonts.TextFont(0, "x.ttf", "X", "cjk", "merged", "cp932")
        latin = {0x41: "A", 0x142: "lslash", 0x2318: "place", 0x2026: "ellipsis", 0x20BD: "ruble"}
        cjk = {0x41: "cjkA", 0x3042: "a-hira", 0x4E00: "one", 0x9FA5: "rare", 0x2026: "cjk-ellipsis",
               0x2252: "approx"}
        got = text_fonts.plan(spec, latin, cjk)
        self.assertEqual(got[0x41], ("latin", "A"))          # Latin from Noto Sans, never the CJK font's
        self.assertEqual(got[0x142], ("latin", "lslash"))
        self.assertEqual(got[0x3042], ("cjk", "a-hira"))
        self.assertEqual(got[0x4E00], ("cjk", "one"))
        self.assertEqual(got[0x2026], ("cjk", "cjk-ellipsis"))   # a symbol both have: the CJK font's form
        self.assertEqual(got[0x2252], ("cjk", "approx"))      # a symbol outside cp932: kept
        self.assertNotIn(0x9FA5, got)                         # an ideograph outside cp932
        self.assertEqual(got[0x20BD], ("latin", "ruble"))     # a symbol only Noto Sans has
        self.assertEqual(got[0x2318], ("latin", "place"))
        ext = text_fonts.TextFont(2, "e.ttf", "E", None, "merged", None)
        self.assertEqual(set(text_fonts.plan(ext, latin, None)), set(latin))

    def test_a_subset_keeps_the_code_page_ideographs_and_every_symbol(self):
        spec = text_fonts.TextFont(4, "k.otf", "K", "kr", "subset", "cp949")
        cjk = {0xAC00: "ga", 0x4E00: "one", 0x9FA5: "rare", 0x2192: "arrow", 0x1100: "jamo"}
        self.assertEqual(text_fonts.keep_subset(spec, cjk), {0xAC00, 0x4E00, 0x2192, 0x1100})
        whole = text_fonts.TextFont(1, "s.otf", "S", "sc", "subset", None)
        self.assertEqual(text_fonts.keep_subset(whole, cjk), set(cjk))

    def test_the_metrics_keep_the_consoles_proportions(self):
        # 901 / 123 / 1158 / 378 of 1024 units on a 1000-unit em (docs/dev/reference/fonts.md#metrics)
        self.assertEqual(text_fonts.ASCENT, round(901 * 1000 / 1024))
        self.assertEqual(-text_fonts.DESCENT, round(123 * 1000 / 1024))
        self.assertEqual(text_fonts.WIN_ASCENT, round(1158 * 1000 / 1024))
        self.assertEqual(text_fonts.WIN_DESCENT, round(378 * 1000 / 1024))


class ButtonSourceTests(unittest.TestCase):
    src = button_font.load_source()

    def test_every_extension_code_point_is_listed_once(self):
        cps = button_font.code_points(self.src)
        want = set(range(0xE000, 0xE200)) | {0xF000} | set(range(0xF003, 0xF200))
        self.assertEqual(set(cps), want)   # the console's range: F001 and F002 are not in it

    def test_every_glyph_and_shape_named_exists(self):
        glyphs, shapes, bases = self.src["glyph"], self.src["shape"], self.src["base"]
        for cp, v in button_font.code_points(self.src).items():
            self.assertIn(v.get("g", "generic"), glyphs, f"U+{cp:04X}")
        for name, recipe in glyphs.items():
            self.assertIn(recipe.get("base", "none"), bases, name)
            if "shape" in recipe:
                self.assertIn(recipe["shape"], shapes, name)
        for fam in self.src["family"]:
            for layout in ("label", "position"):
                for fn, g in button_font.family_glyphs(self.src, fam, layout).items():
                    self.assertIn(g, glyphs, f"{fam} {fn}")

    def test_the_face_buttons_follow_the_layout(self):
        xbox_label = button_font.family_glyphs(self.src, "xbox", "label")
        xbox_pos = button_font.family_glyphs(self.src, "xbox", "position")
        self.assertEqual((xbox_label["A"], xbox_label["B"]), ("face.A", "face.B"))   # the button printed A
        self.assertEqual((xbox_pos["A"], xbox_pos["B"]), ("face.B", "face.A"))       # the button on the right
        for layout in ("label", "position"):   # shapes: by position either way
            ps = button_font.family_glyphs(self.src, "playstation", layout)
            self.assertEqual((ps["A"], ps["B"], ps["X"], ps["Y"]),
                             ("ps.circle", "ps.cross", "ps.triangle", "ps.square"))
        self.assertEqual(button_font.family_glyphs(self.src, "xbox360", "label")["PLUS"], "sys.forward")
        self.assertEqual(button_font.family_glyphs(self.src, "steam", "label")["L"], "sh.L1")

    def test_the_keyboard_names_are_the_keyboard_maps(self):
        kb = self.src["keyboard"]
        src = (ROOT / "runtime" / "input" / "pad_map.c").read_text(encoding="utf-8")
        names = src[src.index("KEY_NAMES[PLAT_KEY_COUNT] = {"):].split("};")[0]
        for key in kb["labels"]:
            self.assertIn(f'"{key}"', names)
        targets = {t for c in kb["clusters"].values() for t in c} | {v for v in kb["functions"].values()
                                                                    if v not in kb["clusters"]}
        for t in targets:
            self.assertIn(f'"{t}"', src)


class GlyphMapTests(unittest.TestCase):
    def test_the_character_map_gives_each_code_point_a_slot(self):
        mapping = {0x20: 1, 0xE000: 2, 0xE001: 3, 0xE00A: 1, 0xF000: 2}
        font = sfnt({b"cmap": button_font.cmap_format4(mapping)})
        for cp, gid in mapping.items():
            at = glyph_map.cmap_slot(font, cp)
            self.assertEqual(struct.unpack_from(">H", font, at)[0], gid)
        self.assertEqual(struct.unpack_from(">H", font, glyph_map.cmap_slot(font, 0xE005))[0], 0)   # a kept gap
        with self.assertRaises(glyph_map.MapError):
            glyph_map.cmap_slot(font, 0xE100)
        parsed = TTFont(BytesIO(tiny_font({0xE000: "a", 0xE001: "b"})))
        self.assertEqual(parsed.getBestCmap(), {0xE000: "a", 0xE001: "b"})   # fontTools reads it the same

    def test_a_family_and_the_keyboard_are_applied_like_the_runtime(self):
        font = tiny_font({0xE000: "a", 0xE001: "b", 0xE002: "c"})
        m = glyph_map.parse("# x\nmtfr-buttons 1\nfont 1 0\nfamily xbox position E000=2\nfamily xbox label\n"
                            "keycap L 2 1\nkeycap W 1 2\nkeyfn E000 A\n"
                            "keycluster E002 3 LS_UP LS_LEFT LS_DOWN LS_RIGHT\n")
        x = TTFont(BytesIO(glyph_map.apply(font, m, "xbox", "position")))
        self.assertEqual(x.getBestCmap()[0xE000], "b")
        self.assertEqual(glyph_map.apply(font, m, "xbox", "label"), font)
        self.assertEqual(glyph_map.apply(font, m, "nintendo", "label"), font)
        keys = {"A": "L", "LS_UP": "W", "LS_LEFT": "Q"}   # Q has no key cap: its component is left alone
        k = TTFont(BytesIO(glyph_map.apply(font, m, "keyboard", "label", keys)))
        self.assertEqual(k.getBestCmap()[0xE000], "b")   # the L key's cap
        self.assertEqual(k.getBestCmap()[0xE002], "c")
        self.assertEqual([c.glyphName for c in k["glyf"]["c"].components], ["b", "a", "a", "a"])   # W's small cap

    def test_a_map_of_another_version_is_refused(self):
        with self.assertRaises(glyph_map.MapError):
            glyph_map.parse("mtfr-buttons 2\n")
        with self.assertRaises(glyph_map.MapError):
            glyph_map.parse("mtfr-buttons 1\nsomething else\n")

    def test_the_keyboard_maps_first_keys(self):
        keys = glyph_map.keyboard_first_keys()
        self.assertEqual((keys["A"], keys["B"], keys["LS_UP"], keys["RS_LEFT"], keys["PLUS"]),
                         ("L", "K", "W", "F", "ESCAPE"))
        self.assertEqual(glyph_map.keyboard_first_keys("A=SPACE/ENTER,ZL=none")["A"], "SPACE")


class SetTests(unittest.TestCase):
    def test_the_shared_memory_is_laid_out_as_the_runtime_does(self):
        # each font behind its 8-byte header, 4-byte aligned, a page at the end (runtime/sdk/services/pl_fonts.c)
        self.assertEqual(build_fonts.shared_memory_bytes([100, 104, 108, 112, 116, 256]), 0x1000)
        self.assertEqual(build_fonts.shared_memory_bytes([0x1000 - 8]), 0x1000)
        self.assertEqual(build_fonts.shared_memory_bytes([0x1000 - 7]), 0x2000)

    def test_the_files_are_the_runtimes(self):
        src = (ROOT / "runtime" / "sdk" / "services" / "pl_fonts.c").read_text(encoding="utf-8")
        for t in text_fonts.TYPES:
            self.assertIn(f'"{t.file}"', src)
        self.assertIn(f'"{button_font.FILE}"', src)


if __name__ == "__main__":
    unittest.main()
