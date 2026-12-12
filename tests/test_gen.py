"""End-to-end tests of recomp/gen.py on a made-up ExeFS: discovery, chunks, manifest, the generated-file marker, the
patch table's spin waits, lifting one module alone (an NSO in the ExeFS layout, an NRO in its slot), and the tools
that read the same modules (tools/cpu/lift_coverage.py, tools/cpu/spin_waits.py). When a clang is found
(tools/cpu/toolchain.py) the generated C is also compiled with the flags of the compile check: no warning allowed.
"""

import json
import subprocess
import tempfile
import unittest
from pathlib import Path

import _fake
import gen
import jumptables
import layout
from _load import load
from module import Module

toolchain = load("tools/cpu/toolchain.py", "toolchain")
coverage = load("tools/cpu/lift_coverage.py", "lift_coverage")
spin_waits = load("tools/cpu/spin_waits.py", "spin_waits")
lift_diff = load("tools/cpu/lift_diff.py", "lift_diff")

# main's code at 0x600: foo (exported, a seed) calls bar_ at 0x620, then waits until [x0] is not zero.
CODE = _fake.words(
    0xA9BF7BFD,  # 600 stp x29, x30, [sp, #-16]!
    0x910003FD,  # 604 mov x29, sp
    0x94000006,  # 608 bl 0x620
    0xB9400008,  # 60c ldr w8, [x0]              <- spin wait head
    0x34FFFFE8,  # 610 cbz w8, 0x60c             <- its back-edge
    0xA8C17BFD,  # 614 ldp x29, x30, [sp], #16
    0xD65F03C0,  # 618 ret
    0x00000000,  # 61c padding
    0x88E1FC02,  # 620 casal w1, w2, [x0]
    0xB8E10002,  # 624 ldaddal w1, w2, [x0]
    0xD5033BBF,  # 628 dmb ish
    0xD65F0FFF,  # 62c retab
)


class JumpTableTests(unittest.TestCase):
    def emit(self, instructions, data=()):
        executable = lift_diff.SyntheticExecutable([*instructions, *data])
        mod = Module("jump", executable, 0x10000)
        emitter = gen.Emitter(mod, {mod.lo})
        lines, _ = emitter.function(mod.lo, mod.lo + 4 * len(instructions))
        return emitter.stats, "\n".join(lines)

    def test_jump_table_base_more_than_64_instructions_before_br(self):
        stats, body = self.emit([
            0x100009CA,  # adr x10, .+312 (byte table after both cases)
            0x12000000,  # and w0, w0, #1
            0x38606949,  # ldrb w9, [x10, x0]
            0x10000928,  # adr x8, .+292 (first case)
            0x8B090908,  # add x8, x8, x9, lsl #2
            *([0xD503201F] * 70),  # nop
            0xD61F0100,  # br x8
            0xD65F03C0, 0xD65F03C0,  # both cases return
        ], data=[0x00000100])  # byte offsets in instruction units: 0, 1
        self.assertEqual((stats["jump_tables"], stats["jump_table_targets"], stats["br_dispatch"]), (1, 2, 0))
        self.assertIn("case 0x10130ull: goto L_10130; case 0x10134ull: goto L_10134;", body)
        self.assertEqual((stats["cut_windows"], stats["all_label_fallbacks"]), (0, 0))

    def test_jump_window_cut_uses_local_labels(self):
        stats, body = self.emit([0x8B010008,  # add x8, x0, x1 (unbounded target)
                                 *([0xD503201F] * jumptables.MAX_BLOCK),  # nop
                                 0xD61F0100])  # br x8
        self.assertEqual((stats["all_label_fallbacks"], stats["br_dispatch"]), (1, 0))
        self.assertEqual(stats["cut_windows"], 1)
        self.assertIn("c->pc = c->x[8]; __attribute__((musttail)) return fb_10000(c);", body)

    def test_jump_window_exactly_reaches_block_boundary(self):
        for prefix in ([], [0xD65F03C0]):  # function entry or the instruction after a ret
            with self.subTest(prefix=prefix):
                stats, _ = self.emit([*prefix, *([0xD503201F] * (jumptables.MAX_BLOCK - 1)),
                                      0xF9400008, 0xD61F0100])  # ldr x8, [x0]; br x8
                self.assertEqual((stats["cut_windows"], stats["all_label_fallbacks"], stats["br_dispatch"]), (0, 0, 1))


class FrameLinkSitesTests(unittest.TestCase):
    def test_reader_mark_survives_live_enable_without_an_import_wrapper(self):
        exe = lift_diff.SyntheticExecutable([0xD65F03C0, 0xD65F03C0])
        exe.syms = [('_ZN2nn3hid12GetNpadStateEPNS0_16NpadFullKeyStateERKj', 2, 1, 0, 4)]
        mod = Module("reader", exe, 0x10000)
        emitter = gen.Emitter(mod, {mod.lo, mod.lo + 4})
        marked, _ = emitter.function(mod.lo, mod.lo + 4)
        other, _ = emitter.function(mod.lo + 4, mod.lo + 8)
        self.assertIn('frame_link_input();', '\n'.join(marked))
        self.assertNotIn('frame_link_input();', '\n'.join(other))

    def test_counted_loop_and_draw_edge(self):
        # A made-up function with a prologue, poll at its loop head, a guard, a picture and a back-edge.
        from types import SimpleNamespace

        from versions import MarkedLoop

        mod = SimpleNamespace(base=0, exe=SimpleNamespace(build_id="made-up"))
        entry = 0x11F974C - 12
        picture = (0x11F98B4 - entry) // 4
        n = picture + 4
        insns = [SimpleNamespace(kind="op") for _ in range(n)]
        edges = [[i + 1] for i in range(n)] + [[]]
        edges[picture + 2] = [1]
        guard = 5
        insns[guard].kind = "bcond"
        loops = (MarkedLoop("made-up", 0x11F974C, 0x11F98B4),)
        for taken in (True, False):
            edges[guard] = [guard + 1, picture + 1] if taken else [picture + 1, guard + 1]
            got = gen.frame_link_sites(mod, entry, entry + 4 * n, insns, lambda: edges, loops)
            self.assertEqual(got, (1, guard, taken))
        # Another module's build id, or a function that does not hold both offsets, is not marked.
        self.assertIsNone(gen.frame_link_sites(mod, entry, entry + 4 * n, insns, lambda: self.fail("unrelated"), ()))
        self.assertIsNone(gen.frame_link_sites(mod, entry, entry + 8, insns, lambda: self.fail("elsewhere"), loops))

    def test_table_names_the_nro_once(self):
        from versions import MARKED_LOOPS, marked_loops

        build = MARKED_LOOPS[0].module_build_id
        self.assertEqual(len(marked_loops(build)), 1)
        self.assertEqual(marked_loops("0" * 40), ())


class GenTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        root = Path(self.tmp.name)
        self.exefs = root / "exefs"
        _fake.write_exefs(self.exefs)
        (self.exefs / "main").write_bytes(_fake.make_nso(_fake.MAIN_ID, code=CODE, code_at=0x600))
        self.patches = root / "patches.txt"
        self.patches.write_text("spin main 60c 610\n", encoding="utf-8")
        self.out = root / "gen"

    def tearDown(self):
        self.tmp.cleanup()

    def gen(self, *args):
        return gen.main([*args, "--out", str(self.out), "--patches", str(self.patches), "--jobs", "1"])

    def manifest(self, name):
        return json.loads((self.out / name / "manifest.json").read_text(encoding="utf-8"))

    def test_exefs_run(self):
        self.assertEqual(self.gen("--exefs", str(self.exefs)), 0)
        m = self.manifest("main")
        self.assertEqual((m["kind"], m["function_count"], m["marker"]), ("nso", 2, layout.GENERATED_MARKER))
        self.assertEqual(m["stats"]["cut_windows"], 0)
        self.assertEqual(m["base"], hex(layout.FIRST_BASE))
        chunk = (self.out / "main" / "main_0000.c").read_text(encoding="utf-8")
        self.assertTrue(chunk.startswith(f"// {layout.GENERATED_MARKER}"))
        self.assertIn("rt_spin_gate(c, 0x700000060cull)", chunk)
        self.assertIn("__ATOMIC_SEQ_CST", chunk)
        for name in ("layout.json", "layout.h", "patches.h", "sdk/sdk_table.c"):
            self.assertTrue((self.out / name).is_file(), name)
        self.compile_all()

    def test_module_alone_matches_the_exefs_run(self):
        self.assertEqual(self.gen("--exefs", str(self.exefs)), 0)
        before = (self.out / "main" / "main_0000.c").read_bytes()
        (self.out / "main" / "main_0000.c").unlink()
        self.assertEqual(self.gen("--module", str(self.exefs / "main")), 0)
        self.assertEqual((self.out / "main" / "main_0000.c").read_bytes(), before)

    def test_nro_in_its_slot_and_refusals(self):
        self.assertEqual(self.gen("--exefs", str(self.exefs)), 0)
        nro = Path(self.tmp.name) / "game.nro"
        nro.write_bytes(_fake.make_nro(_fake.SDK_ID, code=CODE, code_at=0x600))
        self.assertEqual(self.gen("--module", str(nro), "--name", "nro0"), 0)
        slot = {e.name: e for e in layout.read(self.out)}["nro0"]
        m = self.manifest("nro0")
        self.assertEqual((m["kind"], m["base"], m["function_count"]), ("nro", hex(slot.base), 2))
        self.assertEqual(self.gen("--module", str(self.exefs / "main"), "--name", "nro0"), 1)   # an NSO in it
        self.assertEqual(self.gen("--module", str(nro), "--name", "extra"), 1)                  # no --base

    def test_tools_on_the_same_module(self):
        mod = Module("main", self.exefs / "main", layout.FIRST_BASE)
        r = coverage.coverage(mod)
        # The fake module's string table decodes as an unallocated word: unhandled, but no path reaches it.
        self.assertEqual((r["functions"], r["unhandled_reached"], r["brk"]), (2, 0, 0))
        self.assertGreaterEqual(r["by_class"]["lse atomic"], 1)
        loops, _ = spin_waits.find(mod)
        self.assertEqual([(h - mod.base, [e - mod.base for e in es]) for h, es, _, _ in loops], [(0x60C, [0x610])])

    def compile_all(self):
        clang = toolchain.find_clang()
        if not clang:
            self.skipTest(f"generated C not compiled: {toolchain.NO_CLANG}")
        for src in sorted(self.out.glob("*/*.c")):
            r = subprocess.run([clang, *toolchain.GEN_FLAGS, "-c", f"-I{toolchain.RUNTIME_INCLUDE}", str(src),
                                "-o", str(src.with_suffix(".o"))], capture_output=True, text=True, check=False)
            self.assertEqual((r.returncode, r.stderr), (0, ""), src.name)


if __name__ == "__main__":
    unittest.main()
