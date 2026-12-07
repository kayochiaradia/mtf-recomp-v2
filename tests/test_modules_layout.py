"""Tests for recomp/executable.py and recomp/nro.py (one loader for both module kinds), recomp/layout.py (bases, the NRO
slot, placing one module alone), recomp/branches.py and tools/cpu/insn_class.py, on synthetic modules and words."""

import json
import tempfile
import unittest
from pathlib import Path

import _fake
import branches
import executable
import layout
import module
import numpy as np
from _load import load
from nso import NsoError

insn_class = load("tools/cpu/insn_class.py", "insn_class")


class ExecutableTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = Path(self.tmp.name)

    def tearDown(self):
        self.tmp.cleanup()

    def put(self, name, raw):
        (self.dir / name).write_bytes(raw)
        return self.dir / name

    def test_nso_and_nro_look_the_same(self):
        code = _fake.words(0xD65F03C0)
        nso = executable.load(self.put("a.nso", _fake.make_nso(_fake.MAIN_ID, code=code, code_at=0x600)))
        nro = executable.load(self.put("b.nro", _fake.make_nro(_fake.SDK_ID, code=code, code_at=0x600)))
        self.assertEqual((nso.kind, nro.kind), ("nso", "nro"))
        for exe in (nso, nro):
            self.assertEqual(exe.text, (0, 0x1000))
            self.assertEqual(bytes(exe.image[0x600:0x604]), code)
            self.assertIn(("foo", 0x600), [(s[0], s[3]) for s in exe.syms])
        self.assertEqual(nro.build_id, _fake.SDK_ID.hex())
        self.assertEqual(nro.size, 0x3000)   # data page + bss rounded up

    def test_container_header_is_not_code(self):
        # An NRO's first 0x80 bytes of .text are its header (start block + NroHeader): the module's code starts after
        # them, so no header word (the build id at +0x40, the "NRO0" magic) is ever lifted. An NSO has none there.
        raw = bytearray(_fake.make_nro(_fake.SDK_ID, code=_fake.words(0xD65F03C0), code_at=0x600))
        raw[0x48:0x4C] = (0x00008002).to_bytes(4, "little")   # a build-id word that decodes as no instruction
        nro = module.Module("nro0", self.put("h.nro", bytes(raw)), 0x7001E00000)
        self.assertEqual((nro.exe.header_size, nro.lo, nro.hi), (0x80, 0x7001E00080, 0x7001E01000))
        self.assertEqual(len(nro.words), (0x1000 - 0x80) // 4)
        self.assertFalse(nro.in_text(0x7001E00048))
        self.assertEqual(nro.word(0x7001E00600), 0xD65F03C0)
        nso = module.Module("main", self.put("h.nso", _fake.make_nso(_fake.MAIN_ID)), 0x7000000000)
        self.assertEqual((nso.exe.header_size, nso.lo), (0, 0x7000000000))

    def test_lazy_binding_entry_is_a_seed(self):
        # Every R_AARCH64_JUMP_SLOT word starts at PLT0 (the lazy-binding entry); nn::ro leaves it there when it
        # binds lazily, so PLT0 is a function start even though only data points at it.
        exe = executable.load(self.put("p.nso", _fake.make_nso(_fake.MAIN_ID)))
        exe.image[0x2000:0x2008] = (0x640).to_bytes(8, "little")   # a jump slot in .data holding PLT0's offset
        exe.relocs.append((0x2000, 1026, 2, 0))
        m = module.Module("main", exe, 0x7000000000)
        self.assertIn("lazy-binding entry (PLT0)", m.seed_sources()[0x7000000640])

    def test_other_files_are_refused_with_what_to_give(self):
        with self.assertRaisesRegex(NsoError, "neither an NSO nor an NRO"):
            executable.load(self.put("x.bin", b"\0" * 0x100))

    def test_damaged_nro(self):
        raw = bytearray(_fake.make_nro(_fake.SDK_ID))
        with self.assertRaisesRegex(NsoError, "cut short"):
            executable.load(self.put("short.nro", bytes(raw[:0x1800])))
        raw[0x20:0x24] = (0x10).to_bytes(4, "little")      # text not on a page
        with self.assertRaisesRegex(NsoError, "not on a page"):
            executable.load(self.put("bad.nro", bytes(raw)))


class LayoutTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.exefs = Path(self.tmp.name) / "exefs"
        _fake.write_exefs(self.exefs)

    def tearDown(self):
        self.tmp.cleanup()

    def test_order_alignment_and_nro_slot(self):
        entries = layout.layout(self.exefs)
        self.assertEqual([(e.name, e.kind) for e in entries], [("main", "nso"), ("sdk", "nso"), ("nro0", "nro")])
        self.assertEqual(entries[0].base, layout.FIRST_BASE)
        for a, b in zip(entries, entries[1:], strict=False):
            self.assertEqual(b.base % layout.ALIGN, 0)
            self.assertGreaterEqual(b.base, a.base + a.size)
        self.assertEqual(entries[2].size, layout.NRO_SLOT)
        self.assertLess(entries[-1].base + entries[-1].size, layout.ADDRESS_LIMIT)

    def test_bad_slots_and_limit(self):
        with self.assertRaisesRegex(layout.LayoutError, "multiple"):
            layout.layout(self.exefs, nro_slots=(("nro0", 0x1000),))
        with self.assertRaisesRegex(layout.LayoutError, "taken"):
            layout.layout(self.exefs, nro_slots=(("main", layout.ALIGN),))
        with self.assertRaisesRegex(layout.LayoutError, "2\\^39"):
            layout.layout(self.exefs, nro_slots=(("nro0", 1 << 39),))

    def test_place_one_module(self):
        entries = layout.layout(self.exefs)
        nro = Path(self.tmp.name) / "game.nro"
        nro.write_bytes(_fake.make_nro(_fake.SDK_ID))
        self.assertEqual(layout.place(entries, "nro0", nro), entries[2])
        self.assertEqual(layout.place(entries, "main", self.exefs / "main"), entries[0])
        with self.assertRaisesRegex(layout.LayoutError, "reserves an NRO"):
            layout.place(entries, "nro0", self.exefs / "main")
        with self.assertRaisesRegex(layout.LayoutError, "give --base"):
            layout.place(entries, "extra", nro)
        with self.assertRaisesRegex(layout.LayoutError, "overlaps main"):
            layout.place(entries, "extra", nro, layout.FIRST_BASE + 0x1000)
        with self.assertRaisesRegex(layout.LayoutError, "page"):
            layout.place(entries, "extra", nro, 0x7100000010)
        end = entries[-1].base + entries[-1].size
        self.assertEqual(layout.place(entries, "extra", nro, end).base, end)

    def test_write_and_read_carry_the_marker(self):
        entries = layout.layout(self.exefs)
        out = Path(self.tmp.name) / "gen"
        layout.write(entries, out)
        self.assertEqual(layout.read(out), entries)
        self.assertEqual(json.loads((out / "layout.json").read_text())["marker"], layout.GENERATED_MARKER)
        header = (out / "layout.h").read_text()
        self.assertTrue(header.startswith(f"// {layout.GENERATED_MARKER}"))
        self.assertIn("#define MOD_NRO0_IS_NRO 1", header)


class BranchTests(unittest.TestCase):
    def test_direct_branches(self):
        ws = np.array([0x94000002, 0x14000000, 0x54FFFFC1, 0x34000048, 0x37F80029, 0xD65F03C0, 0x55000040],
                      dtype=np.uint32)
        src, tgt, call = branches.direct(ws)
        self.assertEqual(list(zip(src.tolist(), tgt.tolist(), call.tolist(), strict=True)),
                         [(0, 2, True), (1, 1, False), (2, 0, False), (3, 5, False), (4, 5, False)])
        self.assertEqual(branches.target_array(ws).tolist(), [2, 1, 0, 5, 5, -1, -1])
        self.assertEqual(branches.target(0x94000002, 0x1000), 0x1008)
        self.assertIsNone(branches.target(0x55000040, 0x1000))                            # bit 24 set: not B.cond

    def test_sext(self):
        self.assertEqual(int(branches.sext(np.int64(0x7FFFF), 19)), -1)
        self.assertEqual(int(branches.sext(np.int64(5), 19)), 5)


class InsnClassTests(unittest.TestCase):
    def test_rows(self):
        cases = {0xD65F0FFF: "pac branch", 0xD503233F: "pac hint", 0xB8E20020: "lse atomic", 0xB8228020: "swp",
                 0x88E27C20: "cas", 0xB8BFC020: "ldapr", 0x995FC020: "ldapur/stlur (rcpc2)", 0xD9200820: "mte tag",
                 0xD50339BF: "dmb ld", 0xD5033ABF: "dmb st", 0xF8201420: "pac load (ldraa/ldrab)",
                 0x3A090C00: "flag manipulation (rmif/setf/cfinv)", 0xAA0103E0: "logical shifted",
                 0x6EE11C62: "advsimd vector", 0xA9BF7BF0: "ld/st pair", 0x00008002: "udf", 0: "zero word"}
        for w, want in cases.items():
            self.assertEqual(insn_class.classify(w), want, f"{w:08x}")


if __name__ == "__main__":
    unittest.main()
