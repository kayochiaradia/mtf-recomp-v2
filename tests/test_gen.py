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


class SceneScaleTests(unittest.TestCase):
    """Only the verified adaptive-resolution decision can take the early return at full scale."""

    @staticmethod
    def emit(build_id, branch=0x54000040, target=0xD65F03C0):
        # A made-up b.eq to a ret, with a fall-through instruction in between.
        exe = lift_diff.SyntheticExecutable([branch, 0xD503201F, target])
        exe.build_id = build_id
        mod = Module("video", exe, 0x10000)
        emitter = gen.Emitter(mod, {mod.lo})
        body, _ = emitter.function(mod.lo, mod.lo + 12)
        return "\n".join(body), emitter.stats["scene_scale_gates"]

    def test_full_scale_uses_the_existing_exit_on_one_build(self):
        from unittest.mock import patch

        with patch.dict(gen.SCENE_SCALE_GATES, {"test-video": (0, 8)}):
            body, count = self.emit("test-video")
            other, unmarked = self.emit("another")
        self.assertEqual((count, unmarked), (1, 0))
        self.assertIn("rt_scene_scale_fixed", body)
        self.assertIn("||", body)
        self.assertIn("goto L_10008", body)
        self.assertNotIn("rt_scene_scale_fixed", other)

    def test_mismatch_refuses_the_scale_gate(self):
        from unittest.mock import patch

        with patch.dict(gen.SCENE_SCALE_GATES, {"test-video": (0, 8)}):
            for bad in [dict(branch=0x54000020), dict(branch=0x14000002), dict(target=0xD503201F)]:
                with self.subTest(bad=bad), self.assertRaises(gen.patches.PatchError):
                    self.emit("test-video", **bad)


class DrawSkipSitesTests(unittest.TestCase):
    """The step's decision point and the present stretch a step without a picture passes by (recomp/versions.py
    DRAW_SKIP_SITES; docs/dev/reference/frame-pipeline.md#steps-without-a-picture)."""

    @staticmethod
    def emit(build_id, words, sites):
        from unittest.mock import patch

        exe = lift_diff.SyntheticExecutable(words)
        exe.build_id = build_id
        mod = Module("skip", exe, 0x10000)
        with patch.dict(gen.DRAW_SKIP_SITES, {"test-skip": sites}):
            emitter = gen.Emitter(mod, {mod.lo})
            body, _ = emitter.function(mod.lo, mod.lo + 4 * len(words))
        return "\n".join(body), emitter.stats["draw_skip_sites"]

    # nop (the point); mov x1, #2 (where the step leaves); bl +4 (the acquire); nop (where it comes back); ret
    WORDS = [0xD503201F, 0xD2800041, 0x94000001, 0xD503201F, 0xD65F03C0]

    def test_point_and_bypass_on_one_build_only(self):
        body, count = self.emit("test-skip", self.WORDS, (0, (4, 12)))
        other, unmarked = self.emit("another", self.WORDS, (0, (4, 12)))
        self.assertEqual((count, unmarked), (2, 0))
        self.assertIn("draw_skip_point();", body)
        test = "if (__atomic_load_n(&rt_draw_skip, __ATOMIC_ACQUIRE)) { goto L_1000c; }"
        self.assertIn(test, body)
        self.assertIn("L_1000c:;", body)
        self.assertLess(body.index(test), body.index("0x2ull"))            # the step leaves before the instruction
        self.assertLess(body.index("0x2ull"), body.index("L_1000c:;"))     # and comes back after the call
        self.assertNotIn("draw_skip", other)
        self.assertNotIn("L_1000c", other)

    def test_a_bypass_that_is_not_the_present_stretch_is_refused(self):
        # comes back where no call ends; leaves at a branch; comes back before it leaves; comes back outside
        branch = [0xD503201F, 0x14000001, 0x94000001, 0xD503201F, 0xD65F03C0]
        for words, bypass in [(self.WORDS, (4, 8)), (branch, (4, 12)), (self.WORDS, (12, 4)), (self.WORDS, (4, 20))]:
            with self.subTest(bypass=bypass), self.assertRaises(gen.patches.PatchError):
                self.emit("test-skip", words, (None, bypass))

    def test_the_registers_plan_sees_the_bypass(self):
        # mov x0, #1; nop (leaves); bl +4; bl +4 (comes back): without the edge the first call's spill would be taken
        # as done on every path to the second, and a step without a picture would call with a stale x0 in the Cpu.
        words = [0xD2800020, 0xD503201F, 0x94000001, 0x94000001, 0xD65F03C0]
        body, _ = self.emit("test-skip", words, (None, (4, 12)))
        plain, _ = self.emit("another", words, (None, (4, 12)))

        def second(text):
            return next(line for line in text.splitlines() if "0x10010ull" in line and "c->x[30]" in line)

        self.assertIn("c->x[0] = x0;", second(body))
        self.assertNotIn("c->x[0] = x0;", second(plain))

    def test_frame_limiter_returns_at_its_entry_when_the_runtime_paces(self):
        from unittest.mock import patch

        exe = lift_diff.SyntheticExecutable([0xD503201F, 0xD65F03C0])
        exe.build_id = "test-skip"
        mod = Module("skip", exe, 0x10000)
        # (the function, the int it reads its steps a second from: the runtime sets it to the step's rate)
        with patch.dict(gen.FRAME_LIMITERS, {"test-skip": (0, 0x40)}):
            emitter = gen.Emitter(mod, {mod.lo})
            body, _ = emitter.function(mod.lo, mod.lo + 8)
            self.assertEqual(emitter.stats["frame_limiters"], 1)
            text = "\n".join(body)
            self.assertIn("if (frame_limiter_step((void *)(uintptr_t)0x10040ull)) {", text)
            self.assertLess(text.index("frame_limiter_step"), text.index("/* hint */"))
        with patch.dict(gen.FRAME_LIMITERS, {"test-skip": (4, 0x40)}), self.assertRaises(gen.patches.PatchError):
            gen.Emitter(mod, {mod.lo}).function(mod.lo, mod.lo + 8)

    def test_the_limiter_of_1_1_1_and_its_rate(self):
        from versions import FRAME_LIMITERS

        self.assertEqual(FRAME_LIMITERS["250a510a934129cb38e930c9a29082b697fd76c4"], (0x1261AB8, 0x1799A90))

    def test_only_the_present_stretch_is_passed_by(self):
        # A step without a picture leaves after the frame index advanced (0x11F9764-0x11F9780) and comes back for the
        # pools' swap (0x11D0F14, called at 0x11F98E0), the deferred queue and the window-index flip: left out with
        # the present, the swap gave the HUD's digits another draw's data (plano-31, investigation F). The submits
        # stay the game's: a step that did not submit lost its glyph uploads (plano-31, run r9 against r11).
        from versions import DRAW_SKIP_SITES

        point, (leave, rejoin) = DRAW_SKIP_SITES["250a510a934129cb38e930c9a29082b697fd76c4"]
        self.assertEqual((point, leave, rejoin), (0x11F8748, 0x11F9784, 0x11F98D4))
        self.assertLess(0x11F9780, leave)     # the frame index's store runs
        self.assertLess(rejoin, 0x11F98E0)    # the swap's call runs


class StepScaleSitesTests(unittest.TestCase):
    """The stores of the match's game-speed float scaled by what a step is worth at the step rate (recomp/versions.py
    STEP_SCALE_SITES; docs/dev/reference/frame-pipeline.md#step-rate)."""

    @staticmethod
    def emit(build_id, words, sites):
        from unittest.mock import patch

        exe = lift_diff.SyntheticExecutable(words)
        exe.build_id = build_id
        mod = Module("scale", exe, 0x10000)
        with patch.dict(gen.STEP_SCALE_SITES, {"test-scale": sites}):
            emitter = gen.Emitter(mod, {mod.lo})
            body, _ = emitter.function(mod.lo, mod.lo + 4 * len(words))
        return "\n".join(body), emitter.stats["step_scale_sites"]

    def test_the_stored_value_is_scaled_on_one_build_only(self):
        words = [0xBD000100, 0xBD000500, 0xD65F03C0]   # str s0, [x8]; str s0, [x8, #4]; ret
        body, count = self.emit("test-scale", words, (0,))
        other, unmarked = self.emit("another", words, (0,))
        self.assertEqual((count, unmarked), (1, 0))
        self.assertIn("ST32(ea, step_rate_scale_bits(VS32(0)))", body)
        self.assertEqual(body.count("step_rate_scale_bits(VS32"), 1)   # the other store is the game's
        self.assertNotIn("step_rate_scale_bits", other)

    def test_a_site_that_is_not_a_float_store_is_refused(self):
        for word in (0xB9000100, 0xBD400100, 0xD503201F):   # str w0, [x8]; ldr s0, [x8]; nop
            with self.subTest(word=hex(word)), self.assertRaises(gen.patches.PatchError):
                self.emit("test-scale", [word, 0xD65F03C0], (0,))

    def test_the_two_stores_of_1_1_1(self):
        # NRO+0x1018FD4 (the match step's own) and NRO+0x10DE3C0; the camera's test of the speed byte stays the game's.
        from versions import STEP_SCALE_SITES

        self.assertEqual(STEP_SCALE_SITES["250a510a934129cb38e930c9a29082b697fd76c4"], (0x1018FD4, 0x10DE3C0))


class StepTickTests(unittest.TestCase):
    """The match's step counters moved once a game step above 60 steps a second (recomp/versions.py STEP_TICK_SITES,
    STEP_TICK_BYPASSES; docs/dev/reference/frame-pipeline.md#step-counters)."""

    @staticmethod
    def emit(build_id, words, sites=(), bypasses=()):
        from unittest.mock import patch

        exe = lift_diff.SyntheticExecutable(words)
        exe.build_id = build_id
        mod = Module("tick", exe, 0x10000)
        with patch.dict(gen.STEP_TICK_SITES, {"test-tick": sites}), \
                patch.dict(gen.STEP_TICK_BYPASSES, {"test-tick": bypasses}):
            emitter = gen.Emitter(mod, {mod.lo})
            body, _ = emitter.function(mod.lo, mod.lo + 4 * len(words))
        return "\n".join(body), emitter.stats

    # ldr w8, [x0]; sub w8, w8, #1; str w8, [x0]; subs w9, w9, #1; ret
    WORDS = [0xB9400008, 0x51000508, 0xB9000008, 0x71000529, 0xD65F03C0]

    def test_a_counter_moves_by_zero_on_a_step_without_a_game_step(self):
        body, stats = self.emit("test-tick", self.WORDS, (4, 12))
        other, plain = self.emit("another", self.WORDS, (4, 12))
        self.assertEqual((stats["step_tick_sites"], plain["step_tick_sites"]), (2, 0))
        self.assertEqual(stats["patched_sites"], 0)   # not a switch of the patch table
        self.assertEqual(body.count("if (!__atomic_load_n(&rt_step_tick, __ATOMIC_RELAXED))"), 2)
        self.assertNotIn("rt_step_tick", other)
        # the alternative is the same instruction with #0 (a subs keeps setting the flags), the original in the else
        self.assertIn("{ x8 = (uint32_t)((uint32_t)x8 - 0x0ull); } else { x8 = (uint32_t)((uint32_t)x8 - 0x1ull); }",
                      body)
        self.assertIn("{ x9 = (uint32_t)(fsub32(&F, (uint32_t)x9, 0x0ull)); } else "
                      "{ x9 = (uint32_t)(fsub32(&F, (uint32_t)x9, 0x1ull)); }", body)

    def test_a_site_that_is_no_add_or_sub_of_an_immediate_is_refused(self):
        for site in (0, 8, 16):   # ldr, str, ret
            with self.subTest(site=site), self.assertRaises(gen.patches.PatchError):
                self.emit("test-tick", self.WORDS, (site,))

    def test_a_bypass_leaves_at_a_plain_instruction_for_further_on(self):
        body, stats = self.emit("test-tick", self.WORDS, (), ((4, 12),))
        self.assertEqual(stats["step_tick_bypasses"], 1)
        test = "if (!__atomic_load_n(&rt_step_tick, __ATOMIC_RELAXED)) { goto L_1000c; }"
        self.assertIn(test, body)
        self.assertIn("L_1000c:;", body)
        for bad in ((12, 4), (4, 24), (16, 20)):   # back, past the function, at a ret
            with self.subTest(bad=bad), self.assertRaises(gen.patches.PatchError):
                self.emit("test-tick", self.WORDS, (), (bad,))

    def test_the_registers_plan_sees_a_bypass(self):
        # mov x0, #1; nop (leaves); bl +4; bl +4 (comes back): as for the draw skip's bypass
        words = [0xD2800020, 0xD503201F, 0x94000001, 0x94000001, 0xD65F03C0]
        body, _ = self.emit("test-tick", words, (), ((4, 12),))

        def second(text):
            return next(line for line in text.splitlines() if "0x10010ull" in line and "c->x[30]" in line)

        self.assertIn("c->x[0] = x0;", second(body))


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
