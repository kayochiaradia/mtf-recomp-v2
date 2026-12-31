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
import versions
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

        with patch.dict(versions.SCENE_SCALE_GATES, {"test-video": (0, 8)}):
            body, count = self.emit("test-video")
            other, unmarked = self.emit("another")
        self.assertEqual((count, unmarked), (1, 0))
        self.assertIn("rt_scene_scale_fixed", body)
        self.assertIn("||", body)
        self.assertIn("goto L_10008", body)
        self.assertNotIn("rt_scene_scale_fixed", other)

    def test_mismatch_refuses_the_scale_gate(self):
        from unittest.mock import patch

        with patch.dict(versions.SCENE_SCALE_GATES, {"test-video": (0, 8)}):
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
        with patch.dict(versions.DRAW_SKIP_SITES, {"test-skip": sites}):
            emitter = gen.Emitter(mod, {mod.lo, mod.lo + 4 * len(words)})   # another function after the words
            body, _ = emitter.function(mod.lo, mod.lo + 4 * len(words))
        return "\n".join(body), emitter.stats["draw_skip_sites"]

    # bl +4 (the wait for the jobs); nop (the point); mov x1, #2 (where the step leaves); bl +4 (the acquire); nop
    # (where it comes back); ret
    WORDS = [0x94000001, 0xD503201F, 0xD2800041, 0x94000001, 0xD503201F, 0xD65F03C0]

    def test_point_and_bypass_on_one_build_only(self):
        body, count = self.emit("test-skip", self.WORDS, (4, (8, 16)))
        other, unmarked = self.emit("another", self.WORDS, (4, (8, 16)))
        self.assertEqual((count, unmarked), (2, 0))
        self.assertIn("draw_skip_point();", body)
        test = "if (__atomic_load_n(&rt_draw_skip, __ATOMIC_ACQUIRE)) { goto L_10010; }"
        self.assertIn(test, body)
        self.assertIn("L_10010:;", body)
        self.assertLess(body.index(test), body.index("0x2ull"))            # the step leaves before the instruction
        self.assertLess(body.index("0x2ull"), body.index("L_10010:;"))     # and comes back after the call
        self.assertNotIn("draw_skip", other)
        self.assertNotIn("L_10010", other)

    def test_a_bypass_that_is_not_the_present_stretch_is_refused(self):
        # comes back where no call ends; leaves at a branch; comes back before it leaves; comes back outside
        branch = [0xD503201F, 0xD503201F, 0x14000001, 0x94000001, 0xD503201F, 0xD65F03C0]
        for words, bypass in [(self.WORDS, (8, 12)), (branch, (8, 16)), (self.WORDS, (16, 8)), (self.WORDS, (8, 24))]:
            with self.subTest(bypass=bypass), self.assertRaises(gen.patches.PatchError):
                self.emit("test-skip", words, (None, bypass))

    def test_a_point_that_does_not_follow_a_call_is_refused(self):
        # off by one instruction either way from the instruction after the wait's call
        for point in (0, 8):
            with self.subTest(point=point), self.assertRaises(gen.patches.PatchError):
                self.emit("test-skip", self.WORDS, (point, None))

    def test_a_bypass_that_leaves_where_the_flags_are_written_is_refused(self):
        # subs w9, w9, #1 (leaves); bl +4; nop (comes back); b.eq: on the bypass path the b.eq would read flags the
        # subs never wrote (the plans take the edge as leaving after it). The same for a call of the runtime (svc).
        for leave in (0x71000529, 0xD4000001):
            words = [leave, 0x94000001, 0xD503201F, 0x54000040, 0xD503201F, 0xD65F03C0]
            with self.subTest(leave=hex(leave)), self.assertRaises(gen.patches.PatchError):
                self.emit("test-skip", words, (None, (0, 8)))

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
        exe.data, exe.bss_size = (0x1000, 0x10), 0x100   # the module's data, past its code
        mod = Module("skip", exe, 0x10000)
        # (the function, the int it reads its steps a second from: the runtime sets it to the step's rate)
        with patch.dict(versions.FRAME_LIMITERS, {"test-skip": (0, 0x1008)}):
            emitter = gen.Emitter(mod, {mod.lo})
            body, _ = emitter.function(mod.lo, mod.lo + 8)
            self.assertEqual(emitter.stats["frame_limiters"], 1)
            text = "\n".join(body)
            self.assertIn("if (frame_limiter_step((void *)(uintptr_t)0x11008ull)) {", text)
            self.assertLess(text.index("frame_limiter_step"), text.index("/* hint */"))
        # not a function start; the int in the code, past the data and its bss, or not aligned
        for row in ((4, 0x1008), (0, 0x40), (0, 0x1110), (0, 0x1006)):
            with self.subTest(row=row), patch.dict(versions.FRAME_LIMITERS, {"test-skip": row}), \
                    self.assertRaises(gen.patches.PatchError):
                gen.Emitter(mod, {mod.lo})

    def test_only_the_present_stretch_is_passed_by(self):
        # A step without a picture leaves after the frame index advanced (0x11F9764-0x11F9780) and comes back for the
        # pools' swap (0x11D0F14, called at 0x11F98E0), the deferred queue and the window-index flip: left out with
        # the present, the swap gave the HUD's digits another draw's data (docs/dev/reference/frame-pipeline.md
        # #steps-without-a-picture). The submits stay the game's: a step that did not submit lost its glyph uploads.
        from versions import DRAW_SKIP_SITES, VERSIONS

        _point, (leave, rejoin) = DRAW_SKIP_SITES[VERSIONS[0].nro_build_id]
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
        with patch.dict(versions.STEP_SCALE_SITES, {"test-scale": sites}):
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



class StepSecondsTests(unittest.TestCase):
    """The 1/60 s a step is worth in the scenery's code (recomp/versions.py STEP_SECONDS_SITES;
    docs/dev/reference/frame-pipeline.md#step-counters)."""

    @staticmethod
    def emit(words):
        from unittest.mock import patch

        exe = lift_diff.SyntheticExecutable(words)
        exe.build_id = "test-seconds"
        mod = Module("seconds", exe, 0x10000)
        with patch.dict(versions.STEP_SECONDS_SITES, {"test-seconds": ((8, 9),)}):
            emitter = gen.Emitter(mod, {mod.lo})
            body, _ = emitter.function(mod.lo, mod.lo + 4 * len(words))
        return "\n".join(body), emitter.stats["step_seconds_sites"]

    def test_the_constant_is_scaled(self):
        # mov w8, #0x8889; movk w8, #0x3c88, lsl #16; fmov s9, w8; ret
        body, count = self.emit([0x52911128, 0x72A79108, 0x1E270109, 0xD65F03C0])
        self.assertEqual(count, 1)
        self.assertIn("c->v[9] = step_rate_seconds_bits(VS32(9));", body)

    def test_another_register_or_constant_is_refused(self):
        for words in ([0x52911128, 0x72A79108, 0x1E270108, 0xD65F03C0],    # fmov s8
                      [0x52911128, 0x72A7F008, 0x1E270109, 0xD65F03C0]):   # movk w8, #0x3f80: 1.0-like
            with self.subTest(words=words), self.assertRaises(gen.patches.PatchError):
                self.emit(words)


class StepFrameTests(unittest.TestCase):
    """The frame number the shaders take as time (recomp/versions.py STEP_FRAME_SITES)."""

    def test_the_converted_count_is_the_runtimes(self):
        from unittest.mock import patch

        for word, good in ((0x5E21D80A, True), (0x5E21D809, False), (0x1E22000A, False)):   # s10; s9; from w0
            exe = lift_diff.SyntheticExecutable([word, 0xD65F03C0])
            exe.build_id = "test-frame"
            mod = Module("frame", exe, 0x10000)
            with self.subTest(word=hex(word)), patch.dict(versions.STEP_FRAME_SITES, {"test-frame": ((0, 10),)}):
                if good:
                    body, _ = gen.Emitter(mod, {mod.lo}).function(mod.lo, mod.lo + 8)
                    self.assertIn("c->v[10] = step_rate_frame_bits(VS32(10));", "\n".join(body))
                else:
                    with self.assertRaises(gen.patches.PatchError):
                        gen.Emitter(mod, {mod.lo})


class SoundGainTests(unittest.TestCase):
    """The volume the game loads for a sound times its group's gain (recomp/versions.py SOUND_GAIN_SITES;
    docs/dev/reference/audio.md#sound-groups)."""

    def test_the_rewritten_load(self):
        class Mod:
            base = 0x1000
        ((a, site),) = gen.sites._sound_gain_emit(Mod, ((0x10, 19, 0x118, 0x11C),))
        self.assertEqual(a, 0x1010)
        out = site.store("{ uint64_t ea = c->x[8] + 0x4cull; c->v[1] = LD32(ea); }")
        self.assertIn("c->v[1] = sound_group_gain_bits(LD32(ea), LD32(c->x[19] + 0x118ull), c->x[19], "
                      "LD32(c->x[19] + 0x11cull));", out)


class HudWidthTests(unittest.TestCase):
    """The picture's width the game places its 2D by, from a load to a float register or to an integer one
    (recomp/versions.py HUD_WIDTH_SITES; docs/dev/reference/vi.md#wide-pictures)."""

    def test_the_rewritten_loads(self):
        class Mod:
            base = 0x1000
        ((_, one), (_, two)) = gen.sites._hud_width_emit(Mod, (0x10, 0x20))
        self.assertIn("c->v[4] = hud_width(LD32(ea));", one.store("{ uint64_t ea = c->x[8]; c->v[4] = LD32(ea); }"))
        self.assertIn("uint64_t v = hud_width(LD32(ea)); c->x[20] = v;",
                      two.store("{ uint64_t ea = c->x[9]; uint64_t v = LD32(ea); c->x[20] = v; }"))


class StepTickTests(unittest.TestCase):
    """The match's step counters moved once a game step above 60 steps a second (recomp/versions.py STEP_TICK_SITES,
    STEP_TICK_BYPASSES; docs/dev/reference/frame-pipeline.md#step-counters)."""

    @staticmethod
    def emit(build_id, words, sites=(), bypasses=()):
        from unittest.mock import patch

        exe = lift_diff.SyntheticExecutable(words)
        exe.build_id = build_id
        mod = Module("tick", exe, 0x10000)
        with patch.dict(versions.STEP_TICK_SITES, {"test-tick": sites}), \
                patch.dict(versions.STEP_TICK_BYPASSES, {"test-tick": bypasses}):
            emitter = gen.Emitter(mod, {mod.lo, mod.lo + 4 * len(words)})   # another function after the words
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
        # an add or sub that is no counter's step: the stack's (sub sp, sp, #16; add x29, sp, #16), a cmp w0, #1, a
        # step of 2, a shifted #1
        for word in (0xD10043FF, 0x910043FD, 0x7100041F, 0x11000908, 0x11400508):
            with self.subTest(word=hex(word)), self.assertRaises(gen.patches.PatchError):
                self.emit("test-tick", [word, 0xD65F03C0], (0,))
        # an offset past the code: refused by name, not an IndexError
        with self.assertRaises(gen.patches.PatchError):
            self.emit("test-tick", self.WORDS, (0x10000,))

    def test_a_bypass_leaves_at_a_plain_instruction_for_further_on(self):
        body, stats = self.emit("test-tick", self.WORDS, (), ((4, 12),))
        self.assertEqual(stats["step_tick_bypasses"], 1)
        test = "if (!__atomic_load_n(&rt_step_tick, __ATOMIC_RELAXED)) { goto L_1000c; }"
        self.assertIn(test, body)
        self.assertIn("L_1000c:;", body)
        # back, past the function, at a ret, at the subs (it writes the flags), at a step counter
        for bad in ((12, 4), (4, 24), (16, 20), (12, 16)):
            with self.subTest(bad=bad), self.assertRaises(gen.patches.PatchError):
                self.emit("test-tick", self.WORDS, (), (bad,))
        with self.assertRaises(gen.patches.PatchError):
            self.emit("test-tick", self.WORDS, (4,), ((4, 12),))

    def test_one_instruction_is_a_site_of_one_table(self):
        from unittest.mock import patch

        # bl +4; nop (the draw skip's point); add w8, w8, #1 (its leave); bl +4; nop (where it comes back); ret: the
        # leave also a step counter, or also a tick bypass's leave
        words = [0x94000001, 0xD503201F, 0x11000508, 0x94000001, 0xD503201F, 0xD65F03C0]
        for ticks, bypasses in (((8,), ()), ((), ((8, 16),))):
            with self.subTest(ticks=ticks, bypasses=bypasses), \
                    patch.dict(versions.DRAW_SKIP_SITES, {"test-tick": (4, (8, 16))}), \
                    self.assertRaises(gen.patches.PatchError):
                self.emit("test-tick", words, ticks, bypasses)
        with patch.dict(versions.DRAW_SKIP_SITES, {"test-tick": (4, (8, 16))}):
            self.emit("test-tick", words)   # alone it is a site

    def test_a_site_the_patch_table_replaces_is_refused(self):
        from unittest.mock import patch

        exe = lift_diff.SyntheticExecutable(self.WORDS)
        exe.build_id = "test-tick"
        mod = Module("tick", exe, 0x10000)
        patched = {mod.lo + 4: (0, [0xD503201F])}   # the patch table replaces the sub
        for sites, bypasses in (((4,), ()), ((), ((4, 12),))):   # a step counter there; a bypass leaving there
            with self.subTest(sites=sites, bypasses=bypasses), \
                    patch.dict(versions.STEP_TICK_SITES, {"test-tick": sites}), \
                    patch.dict(versions.STEP_TICK_BYPASSES, {"test-tick": bypasses}), \
                    self.assertRaises(gen.patches.PatchError):
                gen.Emitter(mod, {mod.lo}, patched)

    def test_the_registers_plan_sees_a_bypass(self):
        # mov x0, #1; nop (leaves); bl +4; bl +4 (comes back): as for the draw skip's bypass
        words = [0xD2800020, 0xD503201F, 0x94000001, 0x94000001, 0xD65F03C0]
        body, _ = self.emit("test-tick", words, (), ((4, 12),))

        def second(text):
            return next(line for line in text.splitlines() if "0x10010ull" in line and "c->x[30]" in line)

        self.assertIn("c->x[0] = x0;", second(body))


class LoopBarrierTests(unittest.TestCase):
    # head: ldr w8, [x0]; tbnz w8, #0, end; lsr x1, x1, #1; tbz x1, #2, on; bl f_10020; on: b head; end: ret; nop; ret
    WAIT = (0xB9400008, 0x370000A8, 0xD341FC21, 0x36100041, 0x94000004, 0x17FFFFFB, 0xD65F03C0, 0xD503201F, 0xD65F03C0)

    @unittest.skipUnless(toolchain.find_clang(), toolchain.NO_CLANG)
    def test_a_wait_whose_call_is_not_always_reached_reads_memory_every_pass(self):
        mod = Module("wait", lift_diff.SyntheticExecutable(list(self.WAIT)), 0x10000)
        emitter = gen.Emitter(mod, {mod.lo, mod.lo + 32})
        text = gen.chunk_text("wait", 0, emitter, [(mod.lo, mod.lo + 32)])
        self.assertEqual(emitter.stats["loop_barriers"], 1)
        self.assertIn('__asm__ volatile("" ::: "memory"); goto L_10000;', text)
        with tempfile.TemporaryDirectory() as t:
            src = Path(t) / "wait.c"
            src.write_text(text, encoding="utf-8")
            clang = toolchain.find_clang()
            flags = toolchain.opt_flags(toolchain.code_opts(), [clang])
            r = subprocess.run([clang, *toolchain.GEN_FLAGS, *flags, "-S", "-emit-llvm", "-o", "-",
                                f"-I{toolchain.RUNTIME_INCLUDE}", str(src)], capture_output=True, text=True,
                               check=False)  # fmt: skip
        self.assertEqual(r.returncode, 0, r.stderr[-2000:])
        body = r.stdout[r.stdout.index("@f_10000("):]
        body = body[:body.index("\n}")]
        self.assertEqual(body.count("asm sideeffect"), 1)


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
        self.assertIn('npad_read(LD32(x1));', '\n'.join(marked))
        self.assertNotIn('npad_read(', '\n'.join(other))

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
        # the NRO of no supported version: refused, its sites would be missing without a word; --no-sites lifts it
        self.assertEqual(self.gen("--module", str(nro), "--name", "nro0"), 1)
        self.assertFalse((self.out / "nro0").exists())
        self.assertEqual(self.gen("--module", str(nro), "--name", "nro0", "--no-sites"), 0)
        slot = {e.name: e for e in layout.read(self.out)}["nro0"]
        m = self.manifest("nro0")
        self.assertEqual((m["kind"], m["base"], m["function_count"]), ("nro", hex(slot.base), 2))
        self.assertEqual(self.gen("--module", str(self.exefs / "main"), "--name", "nro0"), 1)   # an NSO in it
        self.assertEqual(self.gen("--module", str(nro), "--name", "extra"), 1)                  # no --base

    # The NRO of the site tests at 0x600: foo with a stp (a tick bypass leaves there for the bl's return), mov x29, sp
    # (the draw skip leaves there for the same), the call, ldr (the draw skip's point), b.eq to the ret (the scene scale
    # test), add w8, w8, #1 (a step counter), a nop before its one ret (the match's step); bar_ at 0x620 (the frame
    # limiter) with str s0, [x8] (a game-speed store) and ldr s1, [x8] (a sound's volume). From 0x62C the sites of a
    # wide picture: cset w23 and the call that draws a layer, ldr s0, [x8] (its rectangle), csel w27 (its view), ldr s0,
    # [x8] (the 2D's width), fmul s1, s0, s9 (a pane's), the call that draws a text, the jump to the film player and its
    # way out (the 1/60 of a step), fmov s9, w8 (that constant) and scvtf s10, s0 (the frame number), ldr w8, [x20,
    # #0x1cec] (the glyph cache's error); from 0x664 what moves by the step: the three of the server's walk, dup v2.4s
    # (an ease), fadd s0 (a count), csel w9 (the ball's wait), add and subs w9 of #1 (counters at rest) and the ball's
    # hold; at 0x690 a call that runs whole and, past it, a nop where the match's kind is read, then two fadd s0 (a
    # stroke's and a serve's frames); from 0x6A8 ldr s0 (the game's own speed), the ball's squash in x and in y or z, a
    # count of the sound's pass and a 1.0 it adds, the job's jump to it, its start (a nop after a call), and
    # the three places that take a button's picture.
    SITE_CODE = _fake.words(
        0xA9BF7BFD, 0x910003FD, 0x94000006, 0xB9400008, 0x54000060, 0x11000508, 0xD503201F, 0xD65F03C0,
        0xD503201F, 0xBD000100, 0xBD400101, 0x1A9F07F7, 0xD63F0100, 0xD503201F, 0xBD400100, 0x1A9F013B,
        0xBD400100, 0x1E290801, 0xD63F0100, 0xD503201F, 0x14000001, 0x72A79108, 0x1E270109, 0x5E21D80A,
        0xB95CEE88, 0x1F020461, 0x1E202823, 0x1E233800, 0x4E040D02,
        0x1E212800, 0x1A8B03E9, 0x11000529, 0x71000529, 0x39C66669, 0xD503201F, 0xD65F03C0,
        0xF9400008, 0xD63F0100, 0xF9400320, 0xD503201F, 0x1E202820, 0x1E202820,
        0xBD400100, 0x1E252902, 0x1E212902, 0x11000529, 0x1E2E1001, 0x14000001, 0x97FFFFD8, 0xD503201F,
        0xD10202E8, 0x51020108, 0x8B1A0D08, 0xB9400134, 0xF9400308,
        0xD65F03C0,
    )
    SITE_ROWS = {"SCENE_SCALE_GATES": (0x610, 0x61C), "DRAW_SKIP_SITES": (0x60C, (0x604, 0x60C)),
                 "FRAME_LIMITERS": (0x620, 0x2008), "STEP_SCALE_SITES": (0x624,),
                 "SOUND_GAIN_SITES": ((0x628, 19, 0x118, 0x11C),), "STEP_TICK_SITES": (0x614,),
                 "STEP_TICK_BYPASSES": ((0x600, 0x60C),),
                 "LAYER_SHAPE_SITES": ((0x62C, 23, 19, 0x290, 0x634, 0x1008, 0x20),), "LAYER_RECT_SITES": ((0x638, 1),),
                 "LAYER_SIDE_SITES": ((0x63C, 27),), "HUD_WIDTH_SITES": (0x640, 0x6D4), "SAVE_REFUSED_SITES": 0x6D8,
                 "PANE_SCALE_SITES": ((0x644, 1, 9, 8),), "STEP_SECONDS_SITES": ((0x658, 9),),
                 "STEP_FRAME_SITES": ((0x65C, 10),), "GLYPH_CACHE_SITES": (0x660, 8),
                 "STEP_PART_SITES": ((0x664, 0x1F020461, "walk-speed", 1), (0x668, 0x1E202823, "walk-place", 3),
                                     (0x66C, 0x1E233800, "walk-cut", 0), (0x670, 0x4E040D02, "ease4", 2),
                                     (0x674, 0x1E212800, "count", 0), (0x678, 0x1A8B03E9, "ball-wait", 9),
                                     (0x6A0, 0x1E202820, "swing", 0), (0x6A4, 0x1E202820, "swing-serve", 0),
                                     (0x6A8, 0xBD400100, "own", 0), (0x6AC, 0x1E252902, "squash-x", 2),
                                     (0x6B0, 0x1E212902, "squash-yz", 2)),
                 "STEP_SOUND_SITES": (0x6BC, 0x6C4, (0x6B4,), ((0x6B8, 1),)),
                 "TEXT_ICON_SITES": ((0x6C8, 0xD10202E8, 8, None), (0x6CC, 0x51020108, 8, None),
                                     (0x6D0, 0x8B1A0D08, 8, 26)),
                 "STEP_REST_SITES": (0x67C, 0x680), "STEP_HOLD_SITES": (0x684, 0x688),
                 "STEP_WHOLE_SITES": (0x2008, ((0x690, 0x698),)),
                 "STEP_KIND_SITES": (0x69C, 0x2010, 0x2018, 0x2020, 0x2024, 0x2028, 0x202C),
                 "MATCH_STEP_SITES": (0x618, 0x600, 0x2030, 0x2038, 0x2040, 0x2048),
                 "BANNER_TEXT_SITES": (0x648, 20, 0xD0), "MOVIE_DRAW_SITES": ((0x650,), (1, 0xD0), 0x654)}

    def site_run(self, rows, *extra):
        """gen.main on an NRO whose build id is a supported version's, with these rows of the site tables."""
        from contextlib import ExitStack
        from unittest.mock import patch

        nro_id = bytes.fromhex("5e" * 20)
        nro = Path(self.tmp.name) / "sites.nro"
        nro.write_bytes(_fake.make_nro(nro_id, code=self.SITE_CODE, code_at=0x600))
        version = versions.Version(*[getattr(_fake.TEST_VERSION, f) for f in
                                     ("name", "number", "title_id", "main_build_id", "sdk_build_id",
                                      "romfs_archive_size")], nro_id.hex())
        with ExitStack() as stack:
            stack.enter_context(patch.object(gen, "VERSIONS", (version,)))
            for name, row in rows.items():
                stack.enter_context(patch.dict(getattr(versions, name), {nro_id.hex(): row}))
            return self.gen("--module", str(nro), "--name", "nro0", *extra)

    def test_every_site_of_a_supported_nro_emitted_and_compiled(self):
        self.assertEqual(self.gen("--exefs", str(self.exefs)), 0)
        self.assertEqual(self.site_run(self.SITE_ROWS), 0)
        stats = self.manifest("nro0")["stats"]
        self.assertEqual([stats[k] for k in ("scene_scale_gates", "draw_skip_sites", "frame_limiters",
                                             "step_scale_sites", "sound_gain_sites", "step_tick_sites",
                                             "step_tick_bypasses", "layer_shape_sites", "layer_rect_sites",
                                             "layer_side_sites", "hud_width_sites", "pane_scale_sites",
                                             "banner_text_sites", "movie_draw_sites",
                                             "step_seconds_sites", "step_frame_sites", "glyph_cache_sites",
                                             "step_part_sites", "step_rest_sites", "step_hold_sites",
                                             "step_whole_sites", "step_kind_sites", "match_step_sites",
                                             "step_sound_sites", "text_icon_sites", "save_refused_sites")],
                         [1, 2, 1, 1, 1, 1, 1, 2, 1, 1, 2, 1, 2, 2, 1, 1, 1, 11, 2, 1, 2, 1, 1, 4, 3, 1])
        self.compile_all()   # the snippets of every kind of site, with the compile check's flags

    def test_site_refusals_stop_before_anything_is_written(self):
        import contextlib
        import io
        from unittest.mock import patch

        self.assertEqual(self.gen("--exefs", str(self.exefs)), 0)
        # a table without the version's row; a row that is no site of its kind (the point not after a call)
        lacking = {k: v for k, v in self.SITE_ROWS.items() if k != "FRAME_LIMITERS"}
        bad = {**self.SITE_ROWS, "DRAW_SKIP_SITES": (0x610, None)}
        wide = (("LAYER_SHAPE_SITES", ((0x628, 23, 19, 0x290, 0x634, 0x1008, 0x20),), "is not a cset of w23"),
                ("LAYER_RECT_SITES", ((0x644, 1),), "is not a load of a view's rectangle"),
                ("LAYER_SIDE_SITES", ((0x62C, 23),), "is not a csel of w23"),
                ("HUD_WIDTH_SITES", (0x624,), "is not a load of the picture's width"),
                ("PANE_SCALE_SITES", ((0x640, 1, 9, 8),), "is not s1 = a float times s9"),
                ("GLYPH_CACHE_SITES", (0x660, 9), "is not a load of the cache's error to w9"),
                ("STEP_PART_SITES", ((0x668, 0x1F020461, "walk-speed", 1),), "is 1e202823, not 1f020461"),
                ("STEP_PART_SITES", ((0x664, 0x1F020461, "walk", 1),), "no kind walk for register 1"),
                ("STEP_SOUND_SITES", (0x608, 0x6C4, (0x6B4,), ((0x6B8, 1),)), "is not the jump to the pass"),
                ("STEP_SOUND_SITES", (0x6BC, 0x6C4, (0x6B4,), ((0x6B0, 1),)), "is not a fmov of 1 or -1"),
                ("TEXT_ICON_SITES", ((0x6C8, 0x51020108, 8, None),), "is d10202e8, not 51020108"),
                ("STEP_WHOLE_SITES", (0x2008, ((0x690, 0x69C),)), "does not follow a call"),
                ("STEP_REST_SITES", (0x678,), "is not an add or sub of #1"),
                ("MATCH_STEP_SITES", (0x4000000, 0x600, 0, 0, 0, 0), "is not an instruction of the module's code"),
                ("MATCH_STEP_SITES", (0x61C, 0x600, 0, 0, 0, 0), "is not a plain instruction"),
                ("MATCH_STEP_SITES", (0x618, 0x604, 0, 0, 0, 0), "is not in the function at 0x604"),
                ("MATCH_STEP_SITES", (0x64C, 0x620, 0, 0, 0, 0), "does not leave only after 0x64c"),
                ("SAVE_REFUSED_SITES", 0x61C, "is not a plain instruction"),
                ("BANNER_TEXT_SITES", (0x650, 20, 0xD0), "is not a call with its command buffer"),
                ("MOVIE_DRAW_SITES", ((0x648,), (1, 0xD0), 0x654), "is not a jump to the player"))
        for rows, said in ((lacking, "no FRAME_LIMITERS row"), (bad, "does not follow a call"),
                           *(({**self.SITE_ROWS, name: row}, said) for name, row, said in wide)):
            err = io.StringIO()
            with self.subTest(said=said), contextlib.redirect_stderr(err):
                self.assertEqual(self.site_run(rows), 1)
                self.assertIn(said, err.getvalue())
                self.assertFalse(list(self.out.glob("nro0/*.c")))
        # the emitted count against the rows' (a generator fault the rows' checks cannot see)
        real = gen.sites.expected
        with patch.object(gen.sites, "expected", lambda b: {**real(b), "frame_limiters": 2}), \
                contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(self.site_run(self.SITE_ROWS), 1)
        self.assertFalse((self.out / "nro0" / "manifest.json").exists())

    def test_every_supported_nro_has_its_rows(self):
        for v in versions.VERSIONS:
            self.assertEqual(gen.sites.missing(gen.sites.rows(v.nro_build_id)), [], v.name)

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
