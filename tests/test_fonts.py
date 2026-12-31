"""Tests for the project's own font set (tools/fonts): the text fonts' choice of code points, the button-icon source
(tools/fonts/buttons.toml) and its families, the hand-written character map, and the glyph map applied to a made-up
font as the runtime applies it (tools/fonts/glyph_map.py is the Python twin of runtime/sdk/services/pl_buttons.c).

Made-up data only: no font is downloaded or built here (build_fonts.py needs the pinned Noto files; the specimen sheet
and the game runs check the built set: docs/dev/reference/fonts.md#how-to-test-it).
"""

import struct
import tempfile
import unittest
from io import BytesIO
from pathlib import Path

from _load import ROOT, load
from fontTools.cffLib import SubrsIndex
from fontTools.fontBuilder import FontBuilder
from fontTools.misc.psCharStrings import T2CharString
from fontTools.pens.boundsPen import BoundsPen
from fontTools.pens.recordingPen import RecordingPen
from fontTools.pens.ttGlyphPen import TTGlyphPen
from fontTools.ttLib import TTFont
from fontTools.ttLib.tables.DefaultTable import DefaultTable

cff_glyphs = load("tools/fonts/cff_glyphs.py", "cff_glyphs")   # text_fonts imports it by name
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


def box_pen(pen, x0, y0, x1, y1):
    """A clockwise rectangle (TrueType's direction for an outer contour)."""
    pen.moveTo((x0, y0)), pen.lineTo((x0, y1)), pen.lineTo((x1, y1)), pen.lineTo((x1, y0)), pen.closePath()


def latin_font(cap: int = 700) -> bytes:
    """A stand-in for Noto Sans: H `cap` tall, x 500 tall, a zero 500 wide, a space 250 wide, A and alpha 600 wide,
    and at U+0E3F (beyond every code page here) a glyph 1500 tall."""
    glyphs = {".notdef": (500, None), "space": (250, None), "zero": (500, (50, 0, 450, cap)),
              "H": (650, (50, 0, 600, cap)), "x": (500, (40, 0, 460, 500)), "A": (600, (20, 0, 580, cap)),
              "alpha": (600, (40, 0, 560, 500)), "baht": (600, (40, -300, 560, 1500))}
    cmap = {0x20: "space", 0x30: "zero", 0x48: "H", 0x78: "x", 0x41: "A", 0x3B1: "alpha", 0xE3F: "baht"}
    fb = FontBuilder(1000, isTTF=True)
    fb.setupGlyphOrder(list(glyphs))
    fb.setupCharacterMap(cmap)
    drawn = {}
    for name, (_, rect) in glyphs.items():
        pen = TTGlyphPen(None)
        if rect:
            box_pen(pen, *rect)
        drawn[name] = pen.glyph()
    fb.setupGlyf(drawn)
    fb.setupHorizontalMetrics({n: (adv, rect[0] if rect else 0) for n, (adv, rect) in glyphs.items()})
    fb.setupHorizontalHeader(ascent=880, descent=-120)
    fb.setupNameTable({"familyName": "Stand-in", "styleName": "Regular"}, mac=False)
    fb.setupOS2()
    fb.setupPost()
    out = BytesIO()
    fb.font.save(out)
    return out.getvalue()


def tiny_cff() -> TTFont:
    """A CFF font: glyph a draws a 300 x 500 box through local subroutine 0, its first move inside it (default width
    500); glyph b the same with an explicit width of 600; glyph c moves first itself and then draws through
    subroutine 1."""
    subrs = SubrsIndex()
    subrs.append(T2CharString(program=[100, 0, "rmoveto", 0, 500, 300, 0, 0, -500, "rlineto", "return"]))
    subrs.append(T2CharString(program=[0, 500, 300, 0, 0, -500, "rlineto", "return"]))
    fb = FontBuilder(1000, isTTF=False)
    fb.setupGlyphOrder([".notdef", "a", "b", "c"])
    fb.setupCharacterMap({0x61: "a", 0x62: "b", 0x63: "c"})
    fb.setupCFF("Tiny", {"FullName": "Tiny"}, {".notdef": T2CharString(program=["endchar"]),
                                                "a": T2CharString(program=[-107, "callsubr", "endchar"]),
                                                "b": T2CharString(program=[600, -107, "callsubr", "endchar"]),
                                                "c": T2CharString(program=[100, "hmoveto", -106, "callsubr",
                                                                           "endchar"])},
                {"defaultWidthX": 500, "nominalWidthX": 0, "Subrs": subrs})
    fb.setupHorizontalMetrics({".notdef": (500, 0), "a": (500, 100), "b": (600, 100), "c": (500, 100)})
    fb.setupHorizontalHeader(ascent=880, descent=-120)
    fb.setupNameTable({"familyName": "Tiny", "styleName": "Regular"}, mac=False)
    fb.setupOS2()
    fb.setupPost()
    return reload(fb.font)


def reload(font: TTFont) -> TTFont:
    out = BytesIO()
    font.save(out)
    return TTFont(BytesIO(out.getvalue()))


def bounds(font: TTFont, name: str):
    """The glyph's ink bounds (a lone move is not ink)."""
    pen = BoundsPen(font.getGlyphSet(), ignoreSinglePoints=True)
    font.getGlyphSet()[name].draw(pen)
    return pen.bounds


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
        # 901 / 123 of 1024 units on a 1000-unit em; the Windows ascent and descent of types 0, 2 and 4 are 1158 and
        # 378 of 1024 (docs/dev/reference/fonts.md#metrics)
        self.assertEqual(text_fonts.ASCENT, round(901 * 1000 / 1024))
        self.assertEqual(-text_fonts.DESCENT, round(123 * 1000 / 1024))
        wins = {t.type: t.win for t in text_fonts.TYPES}
        for t in (0, 2, 4):
            self.assertEqual(wins[t], (round(1158 * 1000 / 1024), round(378 * 1000 / 1024)))
        self.assertEqual({t.type for t in text_fonts.TYPES if t.line_gap}, {3})

    def test_the_full_em_characters(self):
        gb = text_fonts.full_em(text_fonts.TYPES[1])
        for cp in (0x3B1, 0x416, 0x101, 0x1D8, 0x2018, 0x4E00):   # Greek, Cyrillic, pinyin, a quote, an ideograph
            self.assertIn(cp, gb)
        self.assertNotIn(0x41, gb)                                 # ASCII: one byte
        self.assertNotIn(0xE7, gb)                                 # c-cedilla: not in GB 2312
        hangul = text_fonts.full_em(text_fonts.TYPES[4])
        self.assertTrue({0xAC00, 0xD7A3, 0x3131, 0x3200, 0x327F} <= hangul)
        self.assertNotIn(0x1100, hangul)                            # conjoining jamo stay as the font draws them
        self.assertEqual(text_fonts.full_em(text_fonts.TYPES[0]), frozenset())

    def test_the_latin_part_is_scaled_to_the_consoles_heights_and_set_in_its_cells(self):
        with tempfile.TemporaryDirectory() as d:
            spec = text_fonts.TextFont(1, "s.otf", "S", "sc", "subset", None, latin="stand-in.ttf",
                                       full_em="gb2312")
            (Path(d) / "stand-in.ttf").write_bytes(latin_font())
            latin = text_fonts.Latin(spec, Path(d))
        s = (788 + 589) / (700 + 500)
        self.assertAlmostEqual(latin.scale, s)
        self.assertEqual(latin.heights(), (round(700 * s), round(500 * s)))
        self.assertEqual(latin.cell(0x30, "zero"), ((660 - 500 * s) / 2, 660))      # digits: tabular, centred
        self.assertEqual(latin.cell(0x20, "space"), ((333 - 250 * s) / 2, 333))
        self.assertEqual(latin.cell(0x3B1, "alpha"), ((1000 - 600 * s) / 2, 1000))   # GB 2312's Greek: a full em
        self.assertEqual(latin.cell(0x41, "A"), (0.0, round(600 * s)))              # the rest: its own advance
        pen = RecordingPen()
        latin.drawing("A", 10)(pen)
        self.assertEqual(pen.value[0], ("moveTo", ((20 * s + 10, 0),)))

    def test_an_added_glyph_taller_than_the_consoles_box_is_brought_inside_it(self):
        with tempfile.TemporaryDirectory() as d:
            spec = text_fonts.TextFont(0, "x.ttf", "X", None, "merged", None, latin="stand-in.ttf")
            (Path(d) / "stand-in.ttf").write_bytes(latin_font())
            latin = text_fonts.Latin(spec, Path(d))
        pen = BoundsPen(None)
        latin.drawing("baht", 0, fit=True)(pen)      # 1800 units tall once scaled past the box of 1131 + 369
        x0, y0, x1, y1 = pen.bounds
        self.assertAlmostEqual(y1, 1131, delta=1)
        self.assertAlmostEqual(y0, -369, delta=1)
        self.assertAlmostEqual((x0 + x1) / 2, 300 * latin.scale, delta=1)   # made smaller about its middle
        pen = BoundsPen(None)
        latin.drawing("H", 0, fit=True)(pen)          # one inside the box is only scaled
        self.assertEqual(pen.bounds, (50 * latin.scale, 0, 600 * latin.scale, 700 * latin.scale))

    def test_the_coverage_lists_name_characters_and_aliases_from_private_use_only(self):
        for t in text_fonts.TYPES:
            cov = text_fonts.coverage(t.type)
            pua = range(0xE000, 0xF900)
            self.assertFalse([c for c in cov.add if c in pua], t.type)           # added: standard characters
            self.assertTrue(cov.controls <= set(range(0x20)), t.type)
            self.assertTrue(all(p in pua and c not in pua for p, c in cov.alias.items()), t.type)
        self.assertEqual(text_fonts.parse_ranges("0041 0100-0102"), {0x41, 0x100, 0x101, 0x102})
        self.assertEqual(text_fonts.parse_aliases("E78D=FE10 F001=FB01"), {0xE78D: 0xFE10, 0xF001: 0xFB01})

    def test_the_eten_cells_and_compatibility_ideographs(self):
        # cp950's private-use code points of Big5's ETEN rows: circled one, small roman eight, the kana repeat mark
        self.assertEqual([text_fonts.eten(p) for p in (0xF6B1, 0xF6CC, 0xF6F0)], [0x2460, 0x2177, 0x3005])
        self.assertIsNone(text_fonts.eten(0xF7EF))   # C8A5: no character (compare_console.KNOWN_GAPS)
        self.assertEqual(text_fonts.coverage(3).alias[0xF6DF], 0x5EF4)   # one Big5-HKSCS leaves undecoded
        self.assertEqual(text_fonts.canonical(0xF92C), 0x90CE)
        self.assertIsNone(text_fonts.canonical(0x4E00))

    def test_the_windows_box_holds_the_code_pages_glyphs_only(self):
        spec = text_fonts.TextFont(0, "x.ttf", "X", None, "merged", None)
        for cap, ascent in ((700, 1131), (1200, 1200)):
            font = TTFont(BytesIO(latin_font(cap)))
            text_fonts._vertical(font, spec, (1, 2))
            # U+0E3F reaches 1500 up and 300 down, but cp932 has no such character: only H can raise the box
            self.assertEqual((font["OS/2"].usWinAscent, font["OS/2"].usWinDescent), (ascent, 369))
            self.assertEqual((font["OS/2"].sCapHeight, font["OS/2"].sxHeight), (1, 2))
            self.assertEqual(font["hhea"].lineGap, 0)


class CffGlyphsTests(unittest.TestCase):
    def test_a_glyph_moved_sideways_keeps_its_subroutine(self):
        font = tiny_cff()
        glyphs = cff_glyphs.CffGlyphs(font)
        glyphs.shift("a", 50, 600)    # from the default width to an explicit one
        glyphs.shift("b", 50, 500)    # from an explicit width to the default
        glyphs.shift("c", 50, 500)
        font = reload(font)
        cs = font["CFF "].cff.topDictIndex[0].CharStrings
        for name, width in (("a", 600), ("b", 500), ("c", 500)):
            self.assertEqual(bounds(font, name), (150, 0, 450, 500))
            self.assertEqual(font["hmtx"][name], (width, 150))
            cs[name].decompile()
            self.assertIn("callsubr", cs[name].program)
        self.assertEqual(cs["a"].program[:4], [600, 50, 0, "rmoveto"])   # the first move is the subroutine's
        self.assertEqual(cs["b"].program[:3], [50, 0, "rmoveto"])
        self.assertEqual(cs["c"].program[:2], [150, "hmoveto"])          # the glyph's own first move takes dx

    def test_a_glyph_drawn_anew_and_one_added(self):
        font = tiny_cff()
        glyphs = cff_glyphs.CffGlyphs(font)
        glyphs.draw_new("a", lambda pen: box_pen(pen, 10, -20, 210, 380), 300)
        new = glyphs.add(lambda pen: box_pen(pen, 0, 0, 100, 100), 120, like="a")
        glyphs.map({0x63: new})
        font = reload(font)
        self.assertEqual(bounds(font, "a"), (10, -20, 210, 380))
        self.assertEqual(font["hmtx"]["a"], (300, 10))
        self.assertEqual(font.getBestCmap()[0x63], new)
        self.assertEqual((bounds(font, new), font["hmtx"][new]), ((0, 0, 100, 100), (120, 0)))
        pen = RecordingPen()
        font.getGlyphSet()["a"].draw(pen)
        points = [p for op, args in pen.value if op in ("moveTo", "lineTo") for p in args]
        area = sum(x0 * y1 - x1 * y0 for (x0, y0), (x1, y1) in zip(points, points[1:] + points[:1], strict=True))
        self.assertGreater(area, 0)   # counter-clockwise: PostScript's direction for an outer contour

    def test_a_glyph_with_hints_is_not_moved(self):
        font = tiny_cff()
        cs = font["CFF "].cff.topDictIndex[0].CharStrings
        cs["a"].decompile()
        cs["a"].program[:0] = [0, 500, "hstem"]
        with self.assertRaises(cff_glyphs.CffEditError):
            cff_glyphs.CffGlyphs(font).shift("a", 10, 500)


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

    def test_the_button_cluster_is_never_the_dpad(self):
        # the game shows E0AE (the cluster, left marked) for "the left face button": a d-pad there was the defect
        for fam in ("xbox", "xbox360", "playstation", "dualshock3", "steam", "generic"):
            for layout in ("label", "position"):
                for fn, g in button_font.family_glyphs(self.src, fam, layout).items():
                    if fn.startswith("DIR"):
                        self.assertTrue(g.startswith("dots"), (fam, layout, fn, g))
        self.assertNotIn("DIR_L.o", button_font.family_glyphs(self.src, "playstation", "label"))
        self.assertNotIn("DIR_L.o", button_font.family_glyphs(self.src, "xbox", "position"))
        # letters decide the button: the game's Y (left on the console) is the top button of an Xbox pad
        self.assertEqual(button_font.family_glyphs(self.src, "xbox", "label")["DIR_L.o"], "dots.u")
        self.assertEqual(button_font.family_glyphs(self.src, "xbox", "label")["DIR_R.o"], "dots.d")
        kb = self.src["keyboard"]
        self.assertEqual(kb["functions"]["DIR_L"], "Y")
        self.assertEqual(kb["clusters"]["face"], ["X", "Y", "B", "A"])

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


class ButtonDrawingTests(unittest.TestCase):
    """The drawing rules of button_font.py on the project's own bases and on made-up recipes (no letters drawn)."""
    src = button_font.load_source()

    def builder(self):
        return button_font.Builder(self.src, None)

    def test_l_and_r_round_only_their_outer_top_corner(self):
        b = self.builder()
        _, left = b.base("plate.l", "t")
        _, right = b.base("plate.r", "t")
        for body in (left, right):
            self.assertEqual(tuple(round(v) for v in body.bounds), (15, -44, 1009, 823))   # the console's box
        self.assertFalse(left.contains((25, 813)))     # top left: rounded off
        self.assertTrue(left.contains((999, 813)))     # top right: square
        self.assertTrue(left.contains((25, -34)))      # bottom corners: square
        self.assertTrue(right.contains((25, 813)))     # the mirror image
        self.assertFalse(right.contains((999, 813)))

    def test_an_outline_is_a_band_inside_the_edge(self):
        _, body = self.builder().base("plate.l.o", "t")
        self.assertTrue(body.contains((15 + 39, 390)))    # inside the 78-unit band
        self.assertFalse(body.contains((15 + 90, 390)))   # past it

    def test_the_d_pad_has_square_corners_and_marks_its_arm_with_a_triangle(self):
        b = self.builder()
        body = b.glyph("t", self.src["glyph"]["dpad.u"])
        self.assertTrue(body.contains((512 - 160, 870)))   # the up arm's corner: square
        self.assertFalse(body.contains((512, 700)))         # the triangle cut out near the tip
        self.assertTrue(body.contains((512, 600)))

    def test_the_player_numbers_sit_inside_the_outlined_hands(self):
        # Use the stand-in's rectangle for each digit to check placement without downloading Noto.
        font = TTFont(BytesIO(latin_font()))
        for table in font["cmap"].tables:
            table.cmap.update({ord(n): "zero" for n in "1234"})
        font["OS/2"].sCapHeight = 700
        raw = BytesIO()
        font.save(raw)
        b = button_font.Builder(self.src, button_font.Letters(BytesIO(raw.getvalue())))
        codes = button_font.code_points(self.src)
        for first, palm in ((0xE058, (565, 170)), (0xE05D, (551, 132)), (0xE062, (534, 158))):
            name = codes[first]["g"]
            bare = b.glyph(name, self.src["glyph"][name])
            self.assertFalse(bare.contains(palm), name)
            self.assertTrue(bare.contains((palm[0], -70)), name)   # lower edge around the empty palm
            for n in range(1, 5):
                name = codes[first + n]["g"]
                recipe = self.src["glyph"][name]
                self.assertEqual(recipe["text"], str(n))
                numbered = b.glyph(name, recipe)
                self.assertTrue(numbered.contains(palm), name)
                contours = list(numbered.contours)
                # The outer edge and the whole counter survive adding the numeral inside.
                self.assertEqual(sorted(round(c.area) for c in contours)[1:],
                                 sorted(round(c.area) for c in bare.contours), name)

    def test_each_direction_has_six_blocks_in_its_measured_box(self):
        b = self.builder()
        codes = button_font.code_points(self.src)
        # Columns of occupied cells from left to right, read from the top.
        expected = ["012/01/0", "012/012", "012/12/2", "01/01/01",
                    "2/12/012", "012/012", "0/01/012", "01/01/01"]
        for cp, pattern in enumerate(expected, 0xE020):
            name = codes[cp]["g"]
            recipe = self.src["glyph"][name]
            path = b.glyph(name, recipe)
            x0, y0, x1, y1 = recipe["fit"]
            self.assertEqual(tuple(round(v) for v in path.bounds), (x0, y0, x1, y1))
            rows = pattern.split("/")
            cols = max(int(c) for row in rows for c in row) + 1
            self.assertEqual(len(list(path.contours)), 6)
            for r, row in enumerate(rows):
                for col in range(cols):
                    xy = (x0 + (col + 0.5) * (x1 - x0) / cols, y1 - (r + 0.5) * (y1 - y0) / len(rows))
                    self.assertEqual(path.contains(xy), str(col) in row, name)

    def test_a_fit_scales_alike_or_stretches(self):
        import pathops
        p = pathops.Path()
        box_pen(p.getPen(), 0, 0, 100, 50)
        self.assertEqual(button_font.fit(p, [0, 0, 200, 200], "t").bounds, (0, 50, 200, 150))
        self.assertEqual(button_font.fit(p, [0, 0, 200, 200], "t", stretch=True).bounds, (0, 0, 200, 200))

    def test_a_code_points_fit_makes_one_variant_per_glyph_and_box(self):
        cps = {0xE000: {"g": "a", "fit": [1, 2, 3, 4]}, 0xE001: {"g": "a", "fit": [1, 2, 3, 4]},
               0xE002: {"g": "a", "fit": [1, 2, 3, 5]}, 0xE003: {"g": "a"}}
        got = button_font.fit_variants(cps, {"a": {"base": "none"}})
        self.assertEqual(set(got), {"a.fit1", "a.fit2"})
        self.assertEqual(got["a.fit1"]["fit"], [1, 2, 3, 4])
        self.assertEqual([cps[c].get("drawn_as") for c in sorted(cps)], ["a.fit1", "a.fit1", "a.fit2", None])
        self.assertEqual(cps[0xE000]["g"], "a")   # the families compare with the glyph itself
        with self.assertRaises(button_font.SourceError):
            button_font.fit_variants({0xE000: {"g": "b", "fit": [0, 0, 1, 1]}}, {})

    def test_the_letters_grow_to_their_height(self):
        with tempfile.TemporaryDirectory() as d:
            font = TTFont(BytesIO(latin_font(700)))
            font["OS/2"].sCapHeight = 700
            font.save(Path(d) / "l.ttf")
            letters = button_font.Letters(Path(d) / "l.ttf")
        x0, y0, x1, y1 = letters.path("H", 512, 390, 700, bold=0.02).bounds
        self.assertAlmostEqual(y1 - y0, 700, delta=0.5)                       # h tall once grown
        self.assertAlmostEqual(x1 - x0, 550 * (700 - 28) / 700 + 28, delta=0.5)   # grown 14 on each side

    def test_the_gate_sticks_mean_the_sticks(self):
        cps = button_font.code_points(self.src)
        # the console draws a stick in an octagonal gate at E049 to E051, with L and R at E050 and E051
        self.assertEqual([cps[c]["f"] for c in (0xE049, 0xE050, 0xE051)], ["STICK", "LSTICK", "RSTICK"])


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
    def test_ui_ellipsis_only_claims_its_punctuation(self):
        with tempfile.TemporaryDirectory() as folder:
            source = Path(folder) / "source.ttf"
            output = Path(folder) / "ui-ellipsis.ttf"
            source.write_bytes(tiny_font({0x2E: "b", 0x2026: "c", 0x22EF: "a"}))
            build_fonts.ui_ellipsis(source, output)
            with TTFont(output) as font:
                self.assertEqual(set(font.getBestCmap()), {0x2026})
                self.assertEqual(font["name"].getDebugName(1), "MTFR Sans Ellipsis")
                glyph = font.getGlyphSet()[font.getBestCmap()[0x2026]]
                pen = BoundsPen(font.getGlyphSet())
                glyph.draw(pen)
                self.assertEqual(pen.bounds, (0, 0, 700, 100))

    def test_the_menus_faces_are_the_runtimes_and_named_for_the_licence(self):
        src = (ROOT / "runtime" / "ui" / "ui_font.c").read_text(encoding="utf-8")
        for name in [*build_fonts.MENU_FACES.values(), build_fonts.MENU_DISPLAY]:
            self.assertIn(f'"{name}"', src)
            self.assertIn(name, build_fonts.files())
        built = ROOT / "build" / "fonts" / build_fonts.MENU_DISPLAY
        if not built.is_file():
            self.skipTest("no font set built")
        with TTFont(built) as font:   # the licence reserves "Encode Sans": the cut's own names do not use it
            for nid in (1, 3, 4, 6):
                self.assertNotIn("Encode", font["name"].getDebugName(nid))
            self.assertIn("Encode", font["name"].getDebugName(0))   # the copyright notice stays
            self.assertNotIn("fvar", font)
            self.assertLessEqual({ord(c) for c in "MTF Recomp"}, set(font.getBestCmap()))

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
