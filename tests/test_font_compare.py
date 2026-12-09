"""Tests for tools/fonts/compare_console.py, the developer's comparison of the font set with the console's fonts.

Made-up fonts only: a tiny TrueType font per type, written here and, for the "console" side, wrapped as a BFTTF the
way the tool unwraps it. No firmware is read: the tool itself needs the owner's dump and is not part of the gate.
"""

import struct
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout
from io import BytesIO, StringIO
from pathlib import Path

from _load import ROOT, load
from fontTools.fontBuilder import FontBuilder
from fontTools.pens.ttGlyphPen import TTGlyphPen

compare = load("tools/fonts/compare_console.py", "compare_console")
text_fonts = load("tools/fonts/text_fonts.py", "text_fonts")
button_font = load("tools/fonts/button_font.py", "button_font")


def box(x0, y0, x1, y1):
    pen = TTGlyphPen(None)
    pen.moveTo((x0, y0)), pen.lineTo((x0, y1)), pen.lineTo((x1, y1)), pen.lineTo((x1, y0)), pen.closePath()
    return pen.glyph()


def tiny(cap=700, x=500, digit=550, space=250, cps=(0x20, 0x30, 0x48, 0x78)) -> bytes:
    """A font whose H is `cap` tall, x `x` tall, the digit zero `digit` wide and the space `space` wide."""
    names = {0x20: "space", 0x30: "zero", 0x48: "H", 0x78: "x"}
    order = [".notdef", "space", "zero", "H", "x", "icon"]
    glyphs = {".notdef": TTGlyphPen(None).glyph(), "space": TTGlyphPen(None).glyph(), "zero": box(50, 0, 500, cap),
              "H": box(50, 0, 600, cap), "x": box(40, 0, 460, x), "icon": box(100, -20, 920, 800)}
    adv = {".notdef": 500, "space": space, "zero": digit, "H": 650, "x": 500, "icon": 1024}
    fb = FontBuilder(1000, isTTF=True)
    fb.setupGlyphOrder(order)
    fb.setupCharacterMap({cp: names.get(cp, "icon") for cp in cps})
    fb.setupGlyf(glyphs)
    glyf = fb.font["glyf"]
    fb.setupHorizontalMetrics({g: (adv[g], getattr(glyf[g], "xMin", 0)) for g in order})
    fb.setupHorizontalHeader(ascent=880, descent=-120)
    fb.setupNameTable({"familyName": "Tiny", "styleName": "Regular"}, mac=False)
    fb.setupOS2(sTypoAscender=880, sTypoDescender=-120, sTypoLineGap=500, usWinAscent=1131, usWinDescent=369)
    fb.setupPost()
    out = BytesIO()
    fb.font.save(out)
    return out.getvalue()


def bfttf(font: bytes) -> bytes:
    """The font behind the console's 8-byte header, every little-endian word XOR the key (as the dump holds it)."""
    data = b"\x7f\x9a\x02\x18" + struct.pack(">I", len(font) ^ 0x49621806) + font
    data += b"\0" * (-len(data) % 4)
    n = len(data) // 4
    return struct.pack(f"<{n}I", *(w ^ compare.KEY for w in struct.unpack(f"<{n}I", data)))


ICONS = (0xE0E4, 0xE0E5, 0xE0EF)


def write_sets(folder: Path, ours_font: bytes | None = None) -> tuple[Path, Path]:
    """A console dump and a built set of tiny fonts; ours is the same font unless given."""
    con, ours = folder / "console", folder / "ours"
    con.mkdir(), ours.mkdir()
    for t, names in compare.CONSOLE_NAMES.items():
        font = tiny(cps=ICONS) if t == 5 else tiny()
        (con / f"{names[0]}.bfttf").write_bytes(bfttf(font))
        mine = font if t == 5 or ours_font is None else ours_font
        (ours / (button_font.FILE if t == 5 else text_fonts.TYPES[t].file)).write_bytes(mine)
    return con, ours


class DecodeTests(unittest.TestCase):
    def test_a_bfttf_is_unwrapped_and_a_bare_font_kept(self):
        font = tiny()
        self.assertEqual(compare.decode(bfttf(font))[:len(font)], font)
        self.assertEqual(compare.decode(font), font)
        with self.assertRaises(compare.CompareError):
            compare.decode(b"\x01\x02\x03\x04" * 8)


class CompareTests(unittest.TestCase):
    def test_the_same_fonts_are_within_the_thresholds(self):
        with tempfile.TemporaryDirectory() as d:
            con, ours = write_sets(Path(d))
            r = compare.run(con, ours, None)
            self.assertEqual(r.over, [])
            self.assertTrue(any("cap height 0.700/0.700" in ln for ln in r.lines))

    def test_smaller_letters_narrower_digits_and_a_missing_code_point_are_over(self):
        with tempfile.TemporaryDirectory() as d:
            con, ours = write_sets(Path(d), tiny(cap=640, x=460, digit=500, space=200, cps=(0x20, 0x30, 0x48)))
            over = "\n".join(compare.run(con, ours, None).over)
            for what in ("type 0: cap height 0.640", "type 3: digits advance 0.500", "type 4: space advance 0.200",
                         "type 1: 1 code points the console has are missing"):
                self.assertIn(what, over)

    def test_the_windows_box_may_grow_only_for_our_glyphs_at_the_consoles_code_points(self):
        r = compare.Report()
        console = {"win ascent": 1.131, "win descent": 0.369}
        compare.check_windows_box(0, console, {"win ascent": 1.2, "win descent": 0.369}, (1.2, 0.3), r)
        self.assertEqual(r.over, [])
        compare.check_windows_box(0, console, {"win ascent": 1.2, "win descent": 0.3}, (1.1, 0.3), r)
        self.assertEqual(len(r.over), 2)   # higher than needed, and lower than the console's

    def test_sheets_are_drawn_only_where_allowed(self):
        self.assertFalse(compare.sheets_allowed(ROOT / "docs"))
        self.assertFalse(compare.sheets_allowed(ROOT))
        self.assertTrue(compare.sheets_allowed(ROOT / "build" / "fonts-compare"))
        with tempfile.TemporaryDirectory() as d:
            self.assertTrue(compare.sheets_allowed(Path(d)))
            con, ours = write_sets(Path(d))
            with self.assertRaises(compare.CompareError):
                compare.run(con, ours, ROOT / "tools")
            sheets = Path(d) / "sheets"
            with redirect_stdout(StringIO()):
                code = compare.main(["--console", str(con), "--ours", str(ours), "--sheets", str(sheets)])
            self.assertEqual(code, 0)
            self.assertEqual({p.suffix for p in sheets.iterdir()}, {".png"})   # pictures only, no font, no table

    def test_a_missing_font_is_a_usage_error(self):
        with tempfile.TemporaryDirectory() as d:
            con, ours = write_sets(Path(d))
            (con / "4-korean.bfttf").unlink()
            with redirect_stderr(StringIO()) as err:
                self.assertEqual(compare.main(["--console", str(con), "--ours", str(ours), "--no-sheets"]), 2)
            self.assertIn("no type 4 font", err.getvalue())


if __name__ == "__main__":
    unittest.main()
