"""Tests for sm86/decode: the specification loader and the decoder's mechanics on a made-up specification written here
(slots, class choice, ambiguity, re-encoding, the round-trip check, refused files, locating a specification); a
synthetic word of every class of the project's own table (the model the tools decode with) decoded back to its class
with every covered bit re-encoded; and the same on the real specification when this machine has one (decision 0010).
No game shader is read.
"""

from __future__ import annotations

import json
import os
import tempfile
import unittest
from pathlib import Path
from unittest import mock

import _sm86

from sm86.decode import locate
from sm86.decode.decoder import decode, reencode, selfcheck
from sm86.decode.spec import EncodingSpec, Slot, SpecError

PRED = {f"P{k}": k for k in range(7)} | {"PT": 7}
REG = {f"R{k}": k for k in range(255)} | {"RZ": 255}


def field(slot: str, ftype: str | None = None) -> dict:
    return {"kind": "field", "bit_slot": [slot], **({"format_type": ftype} if ftype else {})}


def const(slot: str, value: int) -> dict:
    return {"kind": "constant", "bit_slot": [slot], "value": value}


MINI = {
    "meta": {"arch": "made-up"},
    "enum_tables": {"Predicate": {"values": PRED}, "Register": {"values": REG}},
    "tables": {"T": {"decode": {"5": ["x"], "6": ["y"]}, "encode": {"x": 5, "y": 6}},
               "BAD": {"decode": {"5": ["x"]}, "encode": {"x": 6}}},  # fmt: skip
    "bit_slot_catalog": {
        "op": {"bit_positions": list(range(12))}, "pg": {"bit_positions": [12, 13, 14]},
        "rd": {"bit_positions": list(range(16, 24))}, "rb": {"bit_positions": list(range(32, 40))},
        # an immediate in two runs, to read and write a slot whose bits are not consecutive
        "imm": {"bit_positions": [*range(40, 48), *range(64, 72)]}, "sel": {"bit_positions": [90]},
        "t": {"bit_positions": [100, 101, 102]},
    },  # fmt: skip
    "instructions": {
        "movi": {"mnemonic": ["MOV"], "slot_values": {"Opcode": const("op", 1), "sel": const("sel", 0),
                 "Pg": field("pg", "Predicate"), "Rd": field("rd", "Register"), "Sb": field("imm")}},
        "movr": {"mnemonic": ["MOV"], "slot_values": {"Opcode": const("op", 1), "sel": const("sel", 1),
                 "Pg": field("pg", "Predicate"), "Rd": field("rd", "Register"), "Rb": field("rb", "Register")}},
        "nopa": {"mnemonic": ["NOP"], "slot_values": {"Opcode": const("op", 3)}},
        "nopb": {"mnemonic": ["NOP"], "slot_values": {"Opcode": const("op", 3)}},
        "tab": {"mnemonic": ["TAB"], "slot_values": {"Opcode": const("op", 4),
                "T(t)": {"kind": "call", "bit_slot": ["t"], "call_name": "T"}}},
        "bad": {"mnemonic": ["BAD"], "slot_values": {"Opcode": const("op", 5),
                "BAD(t)": {"kind": "call", "bit_slot": ["t"], "call_name": "BAD"}}},
        "alt": {"mnemonic": ["ALT"], "is_alternate": True, "slot_values": {"Opcode": const("op", 6)}},
    },  # fmt: skip
}


class MiniSpecTest(unittest.TestCase):
    def setUp(self) -> None:
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.path = Path(self.tmp.name) / "instructions.json"
        self.path.write_text(json.dumps(MINI), encoding="utf-8")
        self.spec = EncodingSpec(self.path)

    def word(self, name: str, **values: int) -> int:
        return _sm86.encode(self.spec, name, **values)

    def test_slot_reads_and_writes_split_runs(self) -> None:
        slot = Slot("imm", MINI["bit_slot_catalog"]["imm"]["bit_positions"])
        self.assertEqual(len(slot.runs), 2)
        for v in (0, 1, 0x80, 0x100, 0xFFFF, 0xA5C3):
            self.assertEqual(slot.extract(slot.deposit(0, v)), v)
        self.assertEqual(slot.deposit(0, 0x100), 1 << 64)

    def test_a_constant_chooses_the_class(self) -> None:
        d = decode(self.spec, self.word("movr", Rd=3, Rb=9))
        self.assertEqual((d.status, d.cls.name, d.mnemonic), ("ok", "movr", "MOV"))
        self.assertEqual(d.fields["Rb"].symbols, ["R9"])
        d = decode(self.spec, self.word("movi", Rd=255, Sb=0xBEEF))
        self.assertEqual((d.cls.name, d.fields["Sb"].value, d.fields["Rd"].symbols), ("movi", 0xBEEF, ["RZ"]))

    def test_unknown_ambiguous_and_alternate(self) -> None:
        self.assertEqual(decode(self.spec, 0x7FF).status, "unknown-opcode")
        d = decode(self.spec, 3)
        self.assertEqual(d.status, "ambiguous")
        self.assertIsNone(d.cls)
        d = decode(self.spec, 6)
        self.assertEqual((d.status, d.cls.name), ("alternate-only", "alt"))

    def test_reencode_round_trip(self) -> None:
        for w in (self.word("movr", Rd=1, Rb=2, Pg=3), self.word("movi", Sb=0x1234), self.word("tab", **{"T(t)": 6})):
            d = decode(self.spec, w)
            self.assertEqual(reencode(self.spec, d), w)
            self.assertEqual(selfcheck(self.spec, d)[0], True)

    def test_selfcheck_finds_a_table_that_does_not_round_trip(self) -> None:
        d = decode(self.spec, self.word("bad", **{"BAD(t)": 5}))
        ok, bits, _ = selfcheck(self.spec, d)
        self.assertFalse(ok)
        self.assertEqual(bits, [100, 101])  # 5 written back as 6

    def test_files_that_are_not_a_specification(self) -> None:
        bad = Path(self.tmp.name) / "x.json"
        bad.write_text("{}", encoding="utf-8")
        with self.assertRaisesRegex(SpecError, "not an SM86 encoding specification"):
            EncodingSpec(bad)
        doc = json.loads(json.dumps(MINI))
        del doc["instructions"]["nopa"]["slot_values"]["Opcode"]
        bad.write_text(json.dumps(doc), encoding="utf-8")
        with self.assertRaisesRegex(SpecError, "no Opcode constant"):
            EncodingSpec(bad)

    def test_locate(self) -> None:
        missing = Path(self.tmp.name) / "none.json"
        self.assertIsNone(locate.find(missing))
        with self.assertRaisesRegex(locate.SpecMissing, "decisions/0010"):
            locate.require(missing)
        with mock.patch.dict(os.environ, {locate.ENV: str(self.path)}):
            self.assertEqual(locate.find(), self.path)


def round_trips(test: unittest.TestCase, model) -> int:
    """A word of each class, every field at its smallest allowed value, decodes to that class (an alternate class: is
    among the matches) and re-encodes on every bit the class covers; the number of primary classes."""
    primaries = 0
    for c in model.classes:
        d = decode(model, _sm86.encode(model, c.name))
        with test.subTest(cls=c.name):
            test.assertIn(c, d.matches)
            if not c.is_alternate:
                test.assertIs(d.cls, c)
                test.assertEqual(selfcheck(model, d)[:2], (True, []))
                primaries += 1
    return primaries


class OwnTableTest(unittest.TestCase):
    def test_every_class_round_trips(self) -> None:
        self.assertEqual(round_trips(self, _sm86.table()), len(_sm86.table().classes))

    def test_fields_by_name(self) -> None:
        table = _sm86.table()
        d = decode(table, _sm86.encode(table, "ald", io="O", sz="64", Rd=4, Ra=255, Ra_offset=0x2F0, Rb=255))
        self.assertEqual((d.mnemonic, d.fields["io"].symbols[0], d.fields["Ra_offset"].value), ("ALD", "O", 0x2F0))
        self.assertIn("64", d.fields["sz"].symbols)


@unittest.skipUnless(_sm86.spec(), _sm86.NO_SPEC)
class RealSpecTest(unittest.TestCase):
    def test_every_class_round_trips(self) -> None:
        self.assertGreater(round_trips(self, _sm86.spec()), 900)

    def test_fields_by_name(self) -> None:
        spec = _sm86.spec()
        d = decode(spec, _sm86.encode(spec, "ald__LOGICAL_RaRZ_default", io="O", sz="64", Rd=4, Ra=255,
                                      Ra_offset=0x2F0, Rb=255))  # fmt: skip
        self.assertEqual((d.mnemonic, d.fields["io"].symbols[0], d.fields["Ra_offset"].value), ("ALD", "O", 0x2F0))
        self.assertIn("64", d.fields["sz"].symbols)


if __name__ == "__main__":
    unittest.main()
