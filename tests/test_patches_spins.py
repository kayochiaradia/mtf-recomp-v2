"""Tests for recomp/patches.py (the patch table: parsing, its refusals, the checks against a module) and
tools/cpu/spin_waits.py (which loops are spin waits, and the `spin` lines it writes), on a made-up module."""

import tempfile
import unittest
from pathlib import Path

import _fake
import patches
from _load import load
from module import Module

spin_waits = load("tools/cpu/spin_waits.py", "spin_waits")
BASE = 0x7000000000

# Loops at 0x600 (a function exported as foo). Each comment says whether it is a spin wait and why.
CODE = _fake.words(
    0xB9400008,  # 600 ldr w8, [x0]           spin: waits for [x0] != 0
    0x34FFFFE8,  # 604 cbz w8, 0x600
    0xB9400268,  # 608 ldr w8, [x19]          not: stores in the loop
    0xB9000668,  # 60c str w8, [x19, #4]
    0x34FFFFC8,  # 610 cbz w8, 0x608
    0xF8408E68,  # 614 ldr x8, [x19, #8]!     not: the address moves (x19 carried from one pass to the next)
    0xB4FFFFE8,  # 618 cbz x8, 0x614
    0xB94013E8,  # 61c ldr w8, [sp, #16]      not: waits on its own stack
    0x34FFFFE8,  # 620 cbz w8, 0x61c
    0xD503205F,  # 624 wfe                    spin: WFE, exclusive load, compare
    0x885FFC09,  # 628 ldaxr w9, [x0]
    0x35FFFFC9,  # 62c cbnz w9, 0x624
    0xD65F03C0,  # 630 ret
)


class PatchTableTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = Path(self.tmp.name)
        path = self.dir / "main"
        path.write_bytes(_fake.make_nso(_fake.MAIN_ID, code=CODE, code_at=0x600))
        self.mod = Module("main", path, BASE)

    def tearDown(self):
        self.tmp.cleanup()

    def table(self, text, names=("main", "sdk")):
        p = self.dir / "p.txt"
        p.write_text(text, encoding="utf-8")
        return patches.load(p, names)

    def test_parse_and_lookups(self):
        t = self.table("set fast MTF_FAST 1  # comment\nsite fast main 608 b9400268 d503201f\nspin main 600 604\n")
        self.assertEqual(t.sets, [("fast", "MTF_FAST", 1)])
        self.assertEqual(t.for_module("main", BASE), {BASE + 0x608: (0, [0xD503201F])})
        self.assertEqual(t.spins_for("main", BASE), {BASE + 0x604: BASE + 0x600})
        patches.check(t, self.mod, "main")
        self.assertIn("RT_PATCH_COUNT 1", patches.header_text(t, "M"))

    def test_refusals(self):
        bad = {"set a FAST 1\n": "MTF_ prefix", "set a MTF_A 2\n": "not 0 or 1", "site x main 0 0 0\n": "unknown set",
               "spin other 0 4\n": "not in the layout", "spin main 600 604 604\n": "twice",
               "spin main zz 604\n": "p.txt:1", "frob\n": "cannot parse"}
        for text, why in bad.items():
            with self.assertRaisesRegex(patches.PatchError, why, msg=text):
                self.table(text)

    def test_checks_against_the_module(self):
        with self.assertRaisesRegex(patches.PatchError, "module has b9400268"):
            patches.check(self.table("set a MTF_A 0\nsite a main 608 12345678 d503201f\n"), self.mod, "main")
        with self.assertRaisesRegex(patches.PatchError, "spin_waits.py --write"):
            patches.check(self.table("spin main 600 608\n"), self.mod, "main")


class SpinWaitTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        path = Path(self.tmp.name) / "main"
        path.write_bytes(_fake.make_nso(_fake.MAIN_ID, code=CODE, code_at=0x600))
        self.mod = Module("main", path, BASE)

    def tearDown(self):
        self.tmp.cleanup()

    def test_which_loops_are_waits(self):
        loops, rejected = spin_waits.find(self.mod)
        self.assertEqual([(h - BASE, [e - BASE for e in es], wfe) for h, es, _, wfe in loops],
                         [(0x600, [0x604], False), (0x624, [0x62C], True)])
        self.assertIn("a store (ld/st)", rejected)
        self.assertIn("carries a register value from one pass to the next", rejected)
        self.assertIn("no way out that depends on shared memory", rejected)

    def test_write_keeps_other_lines(self):
        p = Path(self.tmp.name) / "patches.txt"
        p.write_text("set a MTF_A 0\nspin main 1 2\n", encoding="utf-8")
        spin_waits.write_spins(p, {"main": (BASE, spin_waits.find(self.mod)[0])})
        lines = p.read_text(encoding="utf-8").splitlines()
        self.assertEqual(lines[0], "set a MTF_A 0")
        self.assertEqual([ln for ln in lines if ln.startswith("spin")], ["spin main 600 604", "spin main 624 62c"])
        t = patches.load(p, ["main"])
        patches.check(t, self.mod, "main")


if __name__ == "__main__":
    unittest.main()
