"""Tests for the project's own SM86 table (sm86/table/, sm86/decode/table.py) and the choice of decoding model
(sm86/decode/locate.py load_encoding): the file format and its refusals on made-up tables written here, and words of
representative classes built bit by bit from the published layouts the rows cite (Mesa NAK's encoder), decoded with
the real table. Nothing of the game and no specification is read.
"""

from __future__ import annotations

import os
import tempfile
import unittest
from pathlib import Path
from unittest import mock

from sm86.decode import locate
from sm86.decode.decoder import decode, reencode
from sm86.decode.table import FOLDER, OwnTable, TableError, bits_text, parse_bits

SCHED = (105, 23, 0)  # all scheduling bits clear


def word(*fields: tuple[int, int, int]) -> int:
    """A 128-bit word from (low bit, width, value) triples; the opcode's bit 91 is passed as (91, 1, 1)."""
    w = 0
    for lo, width, value in fields:
        assert 0 <= value < 1 << width, (lo, width, value)
        w |= value << lo
    return w


def alu(op12: int, *fields: tuple[int, int, int], guard: int = 7, bit91: int = 0) -> int:
    """An instruction word: the 12-bit opcode (with its form in bits 9..11), the guard predicate (PT unless given) and
    the other fields."""
    return word((0, 12, op12), (12, 4, guard), (91, 1, bit91), *fields)


class Format(unittest.TestCase):
    def test_parse_bits(self):
        self.assertEqual(parse_bits("16..24"), list(range(16, 24)))
        self.assertEqual(OwnTable()._slot("-").positions, [])  # a field over no bits
        self.assertEqual(parse_bits("91"), [91])
        self.assertEqual(parse_bits("0..12,91"), [*range(12), 91])
        self.assertEqual(parse_bits("64..67,72..77"), [64, 65, 66, 72, 73, 74, 75, 76])
        for bad in ("5..5", "120..129", "128", "3,3", "1..4,2"):
            with self.assertRaises(ValueError, msg=bad):
                parse_bits(bad)

    def test_bits_text(self):
        self.assertEqual(bits_text(0), "")
        self.assertEqual(bits_text(0b1011 << 40), "40..42,43")
        self.assertEqual(bits_text((1 << 128) - 1), "0..128")
        for text in ("12..16,91", "0..3,5,7..9"):
            mask = sum(1 << b for b in parse_bits(text))
            self.assertEqual(sum(1 << b for b in parse_bits(bits_text(mask))), mask)


MINI_INDEX = """
[meta]
name = "made-up"
version = 1
opcode_bits = "0..12,91"
files = ["a.toml"]
unlisted_bits = "zero"

[sources.src]
what = "made up"
commit = "0"
sha256 = "0"

[enums.flag]
source = "src: test"
values = { "" = 0, ON = 1 }

[groups]
guard = ["Pg 12..15", "Pg@not 15"]
rd = ["Rd 16..24"]

[formsets.two]
1 = { token = "RR", use = ["b"] }
6 = { token = "RU", use = ["ub"], bit91 = 1 }
"""
MINI_GROUPS_EXTRA = 'b = ["Rb 32..40"]\nub = ["URb 32..38"]\n'
MINI_CLASSES = """
[[class]]
name = "one"
mnemonic = "ONE"
opcode = 0x101
use = ["guard", "rd"]
fields = ["Ra 24..32", "f 77 flag"]
source = "src: one"

[[class]]
name = "two"
mnemonic = "TWO"
opcode = 0x002
formset = "two"
use = ["guard", "rd"]
source = "src: two"
"""


class Loader(unittest.TestCase):
    def table(self, index: str = MINI_INDEX, classes: str = MINI_CLASSES) -> OwnTable:
        d = Path(self.tmp.name)
        (d / "index.toml").write_text(
            index.replace("[formsets.two]", MINI_GROUPS_EXTRA + "\n[formsets.two]"), encoding="utf-8"
        )
        (d / "a.toml").write_text(classes, encoding="utf-8")
        return OwnTable(d)

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()

    def tearDown(self):
        self.tmp.cleanup()

    def test_loads_and_expands_forms(self):
        t = self.table()
        self.assertEqual(sorted(c.name for c in t.classes), ["one", "two__RR", "two__RU"])
        self.assertEqual(sorted(t.by_opcode), [0x101, 0x202, 0x1C02])
        self.assertEqual(t.class_sources["two__RU"], "src: two")
        w = alu(0x101, (16, 8, 3), (24, 8, 4), (77, 1, 1))
        d = decode(t, w)
        self.assertEqual((d.status, d.cls.name), ("ok", "one"))
        self.assertEqual((d.fields["Rd"].value, d.fields["Ra"].value, d.fields["f"].symbols), (3, 4, ["ON"]))
        self.assertEqual(reencode(t, d), w)
        d = decode(t, alu(0xC02, (32, 6, 5), bit91=1))
        self.assertEqual((d.cls.name, d.fields["URb"].value), ("two__RU", 5))

    def test_unlisted_bit_refuses_the_word(self):
        t = self.table()
        d = decode(t, alu(0x101, (100, 1, 1)))
        self.assertEqual((d.status, [item for item, _, _ in d.rejections["one"]]), ("unmatched", ["unlisted"]))
        free = self.table(index=MINI_INDEX.replace('unlisted_bits = "zero"', 'unlisted_bits = "free"'))
        d = decode(free, alu(0x101, (100, 1, 1)))
        self.assertEqual((d.status, d.unused_residue), ("ok", 1 << 100))

    def test_refusals(self):
        bad = {
            "unknown enum": MINI_CLASSES.replace("f 77 flag", "f 77 nope"),
            "unknown group": MINI_CLASSES.replace('use = ["guard", "rd"]\nfields', 'use = ["guard", "zz"]\nfields'),
            "overlap": MINI_CLASSES.replace('"Ra 24..32"', '"Ra 20..32"'),
            "twice": MINI_CLASSES.replace('"f 77 flag"', '"Ra 77"'),
            "bad line": MINI_CLASSES.replace('"f 77 flag"', '"f seventy"'),
            "source": MINI_CLASSES.replace('"src: one"', '"elsewhere: one"'),
            "formset opcode": MINI_CLASSES.replace("opcode = 0x002", "opcode = 0x202"),
            "same name": MINI_CLASSES.replace('name = "two"', 'name = "one"').replace('formset = "two"\n', ""),
        }
        for what, classes in bad.items():
            with self.subTest(what), self.assertRaises(TableError):
                self.table(classes=classes)
        with self.assertRaises(TableError):
            OwnTable(Path(self.tmp.name) / "missing")


TABLE = OwnTable()


def dec(w: int):
    d = decode(TABLE, w)
    assert d.status == "ok", (hex(w), d.status, d.rejections)
    return d


def sym(d, name: str) -> str:
    return d.fields[name].symbols[0] if d.fields[name].symbols else ""


class RealTable(unittest.TestCase):
    """Words laid out as nak's sm70_encode.rs writes them (the row's source), decoded by the table."""

    def test_every_row_names_a_pinned_source(self):
        for name, src in TABLE.class_sources.items():
            sid = src.split(":")[0]
            self.assertIn(sid, TABLE.sources, name)
        for sid, s in TABLE.sources.items():
            if sid not in ("translator", "game"):  # this project's code, and the measurements evidence.py reruns
                self.assertRegex(s["commit"], r"^[0-9a-f]{40}$", sid)
                self.assertRegex(s["sha256"], r"^[0-9a-f]{64}$", sid)
                self.assertIn("MIT", s["licence"], sid)
        for name, e in TABLE.enum_tables.items():
            self.assertTrue(e["source"], name)

    def test_every_class_covers_the_whole_word(self):
        for c in TABLE.classes:
            self.assertEqual(c.covered_mask, (1 << 128) - 1, c.name)

    def test_ffma_register_form(self):
        # encode_alu form 1: a 24, b 32 (abs 62, neg 63), c 64 (abs 74, neg 75); OpFFma 76..80
        w = alu(
            0x223,
            (16, 8, 5),
            (24, 8, 6),
            (32, 8, 7),
            (63, 1, 1),
            (64, 8, 8),
            (76, 1, 1),
            (77, 1, 1),
            (78, 2, 1),
            (80, 1, 1),
            guard=0b1010,
        )
        d = dec(w)
        self.assertEqual(d.cls.name, "ffma__RRR")
        self.assertEqual(
            [d.fields[n].value for n in ("Rd", "Ra", "Rb", "Rc", "Rb@negate", "Pg", "Pg@not")], [5, 6, 7, 8, 1, 2, 1]
        )
        self.assertEqual([sym(d, n) for n in ("fmz", "sat", "rnd", "ftz")], ["FMZ", "SAT", "RM", "FTZ"])
        self.assertEqual(reencode(TABLE, d), w)

    def test_ffma_constant_form(self):
        # form 5: b from c[bank][offset], bank 54..59, word offset 40..54
        d = dec(alu(0xA23, (40, 14, 0x21), (54, 5, 3), (64, 8, 1)))
        self.assertEqual(d.cls.name, "ffma__RCR")
        cba = next(v for n, v in d.fields.items() if n.startswith("ConstBankAddress"))
        self.assertEqual([v for _, v in cba.slot_values], [3, 0x21])

    def test_iadd3_negate_and_x_invert(self):
        plain = alu(0x210, (24, 8, 1), (72, 1, 1), (87, 4, 15), (77, 4, 15))
        d = dec(plain)
        self.assertEqual((d.cls.name, d.fields["Ra@negate"].value), ("iadd3__RRR", 1))
        x = alu(0x210, (24, 8, 1), (72, 1, 1), (74, 1, 1), (87, 4, 2), (77, 4, 15))
        d = dec(x)
        self.assertEqual((d.cls.name, d.fields["Ra@invert"].value, d.fields["Pp"].value), ("iadd3_x__RRR", 1, 2))
        # without .X the carry inputs are false (nak writes !PT): another value is no IADD3 this table knows
        self.assertNotEqual(decode(TABLE, alu(0x210, (87, 4, 0), (77, 4, 15))).status, "ok")

    def test_uniform_instruction_has_a_uniform_guard(self):
        d = dec(alu(0x882, (16, 6, 4), (32, 32, 0xDEADBEEF), guard=0b1000))
        self.assertEqual(d.cls.name, "umov__UI")
        self.assertEqual((d.fields["URd"].value, d.fields["Sb"].value, d.fields["UPg"].value), (4, 0xDEADBEEF, 0))
        self.assertNotIn("Pg", d.fields)

    def test_ldg_uniform_base_and_64_bit_register(self):
        w = alu(
            0x981,
            (16, 8, 2),
            (24, 8, 10),
            (32, 6, 4),
            (40, 24, 0xFFFFF0),
            (64, 3, 7),
            (67, 1, 1),
            (72, 1, 1),
            (73, 3, 4),
            (81, 3, 7),
            (84, 3, 1),
            (90, 1, 1),
            bit91=1,
        )
        d = dec(w)
        self.assertEqual(d.cls.name, "ldg__URb_Ra64")
        self.assertEqual((sym(d, "sz"), d.fields["Ra_URb"].value, d.fields["Ra_offset"].value), ("32", 4, 0xFFFFF0))
        self.assertEqual(dec(w & ~(1 << 90)).cls.name, "ldg__URb_Ra32")

    def test_tex_bound(self):
        # set_tex_cb_ref(40..59): word index 40..54, bank 54..59; dim 61..64; mask 72..76
        d = dec(
            alu(
                0xB60,
                (16, 8, 0),
                (24, 8, 2),
                (32, 8, 255),
                (40, 14, 0x30),
                (54, 5, 2),
                (60, 1, 1),
                (61, 3, 1),
                (64, 8, 255),
                (72, 4, 0xF),
                (81, 3, 7),
                (84, 3, 1),
            )
        )
        self.assertEqual(d.cls.name, "tex")
        self.assertEqual((d.fields["tsPtrIdx"].value, d.fields["bank5"].value), (0x30, 2))
        self.assertEqual([sym(d, n) for n in ("paramA", "scr", "lodlc")], ["2D", "SCR", ""])

    def test_branch_offset_and_system_register(self):
        # nak get_rel_offset: (target - ip - 4) in words; -5 in 48 bits at 34..82
        d = dec(alu(0x947, (34, 48, (1 << 48) - 5), (87, 4, 7)))
        self.assertEqual((d.cls.name, d.fields["sImm"].value, d.fields["sImm"].width), ("bra", (1 << 48) - 5, 48))
        d = dec(alu(0x919, (16, 8, 1), (72, 8, 33)))
        self.assertEqual((d.cls.name, d.fields["SRa"].symbols), ("s2r", ["SR_TID.X"]))
        self.assertNotEqual(decode(TABLE, alu(0x919, (16, 8, 1), (72, 8, 1))).status, "ok")  # no NAK_SV 1

    def test_plop3_third_source_file(self):
        base = ((16, 8, 0x80), (64, 3, 0), (72, 5, 0x10), (68, 4, 7), (77, 4, 7), (81, 3, 0), (84, 3, 7), (87, 4, 7))
        self.assertEqual(dec(alu(0x81C, *base)).cls.name, "plop3__R")
        d = dec(alu(0x81C, *base, (67, 1, 1)))
        self.assertEqual((d.cls.name, d.fields["UPr"].value), ("plop3__U", 7))

    def test_rows_from_the_game_words(self):
        # FSEL immediate form: A's negation 72, condition !P3 at 87..90; F32 operands
        d = dec(alu(0x808, (16, 8, 1), (24, 8, 2), (32, 32, 0x3F800000), (72, 1, 1), (87, 3, 3), (90, 1, 1)))
        self.assertEqual((d.cls.name, d.mnemonic), ("fsel__RI", "FSEL"))
        self.assertEqual([d.fields[n].value for n in ("Ra@negate", "Pp", "Pp@not", "Sb")], [1, 3, 1, 0x3F800000])
        # I2FP from a constant: I2F's fields, S32 -> F32 round to zero
        d = dec(alu(0xA45, (16, 8, 4), (40, 14, 3), (54, 5, 1), (74, 1, 1), (76, 1, 1), (78, 2, 3), (85, 1, 1)))
        self.assertEqual([sym(d, n) for n in ("srcfmt", "dstfmt", "rnd")], ["S32", "F32", "RZ"])
        # R2P PR, R5.B2, 0x7: the translator tests the class name and reads a_bsel
        d = dec(alu(0x804, (24, 8, 5), (32, 32, 7), (76, 2, 2)))
        self.assertEqual((d.cls.name, sym(d, "a_bsel"), d.fields["Sb"].value), ("r2p__RIR", "B2", 7))
        # P2R / UP2UR: byte insert B0
        d = dec(alu(0x803, (16, 8, 3), (24, 8, 255), (32, 32, 4)))
        self.assertEqual((d.mnemonic, sym(d, "insert"), d.fields["Sb"].value), ("P2R", "B0", 4))
        d = dec(alu(0x883, (16, 6, 5), (24, 6, 63), (32, 32, 1), bit91=1))
        self.assertEqual((d.mnemonic, d.fields["URd"].value, d.fields["URa"].value), ("UP2UR", 5, 63))
        # ULDC with an index register: the 0xab9 layout plus URa at 24
        d = dec(alu(0xABB, (16, 6, 4), (24, 6, 4), (38, 16, 0x20C), (54, 5, 1), (73, 3, 5), bit91=1))
        cba = next(v for n, v in d.fields.items() if n.startswith("ConstBankAddress"))
        self.assertEqual((d.mnemonic, d.fields["URa"].value, sym(d, "sz")), ("ULDC", 4, "64"))
        self.assertEqual([v for _, v in cba.slot_values], [1, 0x20C])
        # DEPBAR: count 38..43, scoreboard 44..47, bit 47 set; without bit 47 it is not this row
        d = dec(alu(0x91A, (38, 5, 3), (44, 3, 5), (47, 1, 1)))
        self.assertEqual((d.mnemonic, d.fields["count"].value, d.fields["sb"].value), ("DEPBAR", 3, 5))
        self.assertNotEqual(decode(TABLE, alu(0x91A, (38, 5, 3), (44, 3, 5))).status, "ok")

    def test_call_ret_brx(self):
        # CALL.NOINC: offset at 34..82, depth mode at 86 (gv100 emitBRA); a CALL with 86 clear is not this row
        d = dec(alu(0x944, (34, 48, 0x94), (86, 1, 1), (87, 3, 7)))
        self.assertEqual((d.mnemonic, d.fields["Sa"].value, sym(d, "depth")), ("CALL", 0x94, "NOINC"))
        self.assertNotEqual(decode(TABLE, alu(0x944, (34, 48, 0x94), (87, 3, 7))).status, "ok")
        # RET.REL.NODEC R4: addr is implied by the class (a field over no bits)
        ret = alu(0x950, (24, 8, 4), (34, 48, (1 << 48) - 0x1A4), (86, 1, 1), (87, 3, 7))
        d = dec(ret)
        self.assertEqual((sym(d, "depth"), sym(d, "addr"), d.fields["addr"].width), ("NODEC", "REL", 0))
        self.assertEqual((d.fields["Ra"].value, d.fields["Ra_offset"].value), (4, (1 << 48) - 0x1A4))
        self.assertEqual(reencode(TABLE, d), ret)
        d = dec(alu(0x958, (24, 6, 4), (34, 48, 5), (87, 3, 7), bit91=1))
        self.assertEqual((d.mnemonic, d.fields["URa"].value, d.fields["UR_offset"].value), ("BRXU", 4, 5))

    def test_exit_stub_rows(self):
        self.assertEqual(dec(alu(0x34E, (16, 8, 0))).mnemonic, "LEPC")
        for op in (0x357, 0x957):
            d = dec(alu(op))
            self.assertTrue(d.cls.name.startswith("bmov_dst64"), d.cls.name)  # attrs.py bmov tests the prefix
        self.assertNotEqual(decode(TABLE, alu(0x957, (32, 8, 1))).status, "ok")  # only the stub's own word

    def test_unlisted_bit_is_not_decoded(self):
        w = alu(0x223, (16, 8, 5))
        self.assertEqual(dec(w).cls.name, "ffma__RRR")
        self.assertNotEqual(decode(TABLE, w | 1 << 127).status, "ok")


class Choice(unittest.TestCase):
    def test_choices(self):
        self.assertIsInstance(locate.load_encoding("own"), OwnTable)
        self.assertIn("own table", locate.describe_encoding(locate.load_encoding("own")))
        with self.assertRaises(ValueError):
            locate.load_encoding("nvdisasm")
        with self.assertRaises(locate.SpecMissing):
            locate.load_encoding("spec", Path(tempfile.gettempdir()) / "no-such-instructions.json")
        with mock.patch.dict(os.environ, {locate.ENCODING_ENV: ""}):  # the default, whatever this machine has
            self.assertIsInstance(locate.load_encoding(), OwnTable)
            self.assertEqual(locate.output_suffix(locate.load_encoding()), "")
        for env in ("auto", "AUTO"):  # removed (decision 0010, follow-up 3): a leftover value names the two choices
            with mock.patch.dict(os.environ, {locate.ENCODING_ENV: env}):
                self.assertRaisesRegex(ValueError, "own.*spec", locate.load_encoding)
        with mock.patch.dict(os.environ, {locate.ENCODING_ENV: "spec"}):
            with mock.patch.object(locate, "find", return_value=None):
                self.assertRaises(locate.SpecMissing, locate.load_encoding)
        # a specification passed explicitly is a request for it, whatever MTF_SM86_ENCODING says
        with mock.patch.dict(os.environ, {locate.ENCODING_ENV: "own"}):
            self.assertEqual(locate.resolve_choice(None, "x.json"), "spec")

    def test_folder_is_in_the_tree(self):
        self.assertTrue((FOLDER / "index.toml").is_file())


if __name__ == "__main__":
    unittest.main()
