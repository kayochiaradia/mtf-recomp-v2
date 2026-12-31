"""Tests for the SM86 -> GLSL -> SPIR-V translator on synthetic programs (instruction words built from field names,
tests/_sm86.py; no game shader): the 64-bit and carry arithmetic without int64, the fragment inputs' w fold, the
geometry and tessellation stages' inputs and outputs, the passthrough geometry program, texture handles, the device
needs read from a module, the validator and the interface. Words are built with the project's own table (no
specification needed); the SPIR-V parts need the Vulkan SDK and are skipped with the reason without it.
"""

from __future__ import annotations

import struct
import unittest
from dataclasses import replace

import _sm86

from sm86.front.program import ProgramDecoder
from sm86.glsl import Options, Unsupported, translate
from sm86.glsl.attrs import PATCH_LOCATION_TOP
from sm86.spirv import features
from sm86.spirv.sdk import SdkMissing

try:
    from sm86.spirv.shaderc import Shaderc
    from sm86.spirv.validate import Validator

    COMPILER, VALIDATOR, NO_SDK = Shaderc(), Validator(), ""
except (SdkMissing, OSError) as e:
    COMPILER = VALIDATOR = None
    NO_SDK = f"no Vulkan SDK: {e}"

RZ = 255


def word(name: str, **fields) -> int:
    return _sm86.encode(_sm86.table(), name, **fields)


def glsl_of(stage: str, words: list[int], header: list[int] | None = None, opts: Options | None = None, **kw):
    s = _sm86.shader(stage, words, header, **kw)
    sph, insns, stop = ProgramDecoder(_sm86.table()).program(s)
    assert stop is None, stop.status
    return translate(sph, insns, stage, s.compute_shape, s.c1, opts or Options())


class TranslateTest(unittest.TestCase):
    def compiles(self, tr, stage: str) -> None:
        if COMPILER is None:
            return
        spv, err = COMPILER.compile(tr.glsl, stage, f"test.{stage}", tr.structured)
        self.assertEqual(err, "", tr.glsl)
        self.assertEqual(VALIDATOR.check(spv), "")

    def test_local_memory_index_in_a_uniform_register(self) -> None:
        """LDL [Ra + URb + offset]: the uniform register is part of the address, clamped to the array; until 2026-12-30
        it was left out, so an array indexed through one always gave its element 0. Constant addresses stay as they
        were."""
        tr = glsl_of("fragment", [
            word("mov__RI", Rd=0, Sb=0x3F800000),
            word("stl__Ra_sImm", sz="32", Ra=RZ, Ra_offset=0x50, Rb=0),
            word("umov__UI", URd=4, Sb=0x10),
            word("ldl__Ra_URb_sImm", sz="32", Rd=1, Ra=RZ, Ra_URb=4, Ra_offset=0x50),
            word("ldl__Ra_URb_sImm", sz="32", Rd=2, Ra=1, Ra_URb=4, Ra_offset=0x50),
            word("ldl__Ra_URb_sImm", sz="32", Rd=3, Ra=RZ, Ra_URb=63, Ra_offset=0x50),
            word("exit"),
        ], _sm86.sph("fragment", w1=0x100))  # fmt: skip
        self.assertIn("lmem[20] = r0;", tr.glsl)
        self.assertIn("r1 = lmem[min(((ur4 + 0x50u) >> 2) + 0u, LMEM_WORDS - 1u)];", tr.glsl)
        self.assertIn("r2 = lmem[min(((r1 + ur4 + 0x50u) >> 2) + 0u, LMEM_WORDS - 1u)];", tr.glsl)
        self.assertIn("r3 = lmem[20];", tr.glsl)
        self.compiles(tr, "fragment")

    def test_vertex_outputs(self) -> None:
        tr = glsl_of("vertex", [
            word("mov__RI", Rd=0, Sb=0x3F800000),
            word("ast", sz="32", Ra=RZ, Ra_offset=0x7C, Rb=0, Rc=RZ),
            word("ast", sz="64", Ra=RZ, Ra_offset=0x80, Rb=0, Rc=RZ),
            word("ast", sz="32", Ra=RZ, Ra_offset=0x5C, Rb=0, Rc=RZ),
            word("exit"),
        ])  # fmt: skip
        self.assertIn("gl_Position[3] = uintBitsToFloat(r0);", tr.glsl)
        self.assertIn("out_attr0[1] = uintBitsToFloat(r1);", tr.glsl)
        self.assertIn("layout(constant_id = 0) const float POINT_SIZE", tr.glsl)
        self.assertEqual(tr.builder.dropped, {0x5C})
        self.compiles(tr, "vertex")

    def test_unwritten_output_components_start_at_0001(self) -> None:
        """A generic the program writes in part (x, y, z here) starts at (0, 0, 0, 1), before the program's own
        stores, as on the console (the ball trail's w); the old translation stays available as an option."""
        prog = [word("mov__RI", Rd=0, Sb=0x3F800000),
                word("ast", sz="32", Ra=RZ, Ra_offset=0x90, Rb=0, Rc=RZ),
                word("ast", sz="64", Ra=RZ, Ra_offset=0x94, Rb=0, Rc=RZ),
                word("exit")]  # fmt: skip
        tr = glsl_of("vertex", prog)
        init = "out_attr1 = vec4(0.0, 0.0, 0.0, 1.0);"
        self.assertIn(init, tr.glsl)
        self.assertLess(tr.glsl.index(init), tr.glsl.index("out_attr1[0] = uintBitsToFloat(r0);"))
        self.compiles(tr, "vertex")
        self.assertNotIn(init, glsl_of("vertex", prog, opts=Options(init_outputs=False)).glsl)
        tcs = glsl_of("tess_control", [word("ast", sz="32", Ra=RZ, Ra_offset=0x80, Rb=0, Rc=RZ), word("exit")],
                      _sm86.sph("tess_control", w2=4 << 24))  # fmt: skip
        self.assertIn("out_attr0[gl_InvocationID] = vec4(0.0, 0.0, 0.0, 1.0);", tcs.glsl)
        self.compiles(tcs, "tess_control")
        fs = glsl_of("fragment", [word("exit")], _sm86.sph("fragment", w18=0xF))
        self.assertNotIn("vec4(0.0, 0.0, 0.0, 1.0)", fs.glsl)

    def test_carry_and_64_bit_shifts_without_int64(self) -> None:
        tr = glsl_of("compute", [
            word("iadd3__RRR", Rd=2, Pu=0, Pv=7, Ra=0, Rb=1, Rc=RZ),
            word("shf__RRR", dir="R", fmt="U64", Rd=3, Ra=0, Rb=1, Rc=2),
            word("exit"),
        ])  # fmt: skip
        self.assertIn("uaddCarry", tr.glsl)
        self.assertIn("shr64(uvec2(", tr.glsl)
        self.assertNotIn("int64", tr.glsl)
        self.compiles(tr, "compute")

    def test_fragment_w_fold(self) -> None:
        """IPA a[0x7c] (w), MUFU.RCP, IPA a[0x80] (attribute * w), FMUL by 1 / w: the attribute as interpolated."""
        header = _sm86.sph("fragment", w6=2, w18=0xF)
        tr = glsl_of("fragment", [
            word("ipa", ipaop="PASS", Rd=0, attr=0x7C // 4),
            word("mufu__RR", mufuop="RCP", Rd=1, Rb=0),
            word("ipa", ipaop="PASS", Rd=2, attr=0x80 // 4),
            word("fmul__RR", scale="", Rd=3, Ra=2, Rb=1),
            word("exit"),
        ], header)  # fmt: skip
        self.assertIn("r3 = floatBitsToUint(in_attr0[0]);", tr.glsl)
        self.compiles(tr, "fragment")

    def test_exit_predicate_operand(self) -> None:
        """`@!P0 EXIT P1`: the lane exits only when both hold (as BRA's operand); otherwise it goes on to the last
        EXIT."""
        header = _sm86.sph("fragment", w6=2, w18=0xF)
        tr = glsl_of("fragment", [
            word("mov__RI", Rd=0, Sb=0x3F800000),
            word("fsetp__RR", fcomp="GT", bop="AND", Pu=0, Pv=7, Ra=0, Rb=RZ, Pp=7),
            word("fsetp__RR", fcomp="LT", bop="AND", Pu=1, Pv=7, Ra=0, Rb=RZ, Pp=7),
            word("exit", Pg=0, **{"Pg@not": 1}, Pp=1),
            word("mov__RI", Rd=0, Sb=0x3F000000),
            word("exit"),
        ], header)  # fmt: skip
        self.assertIn("if (p1) { out_color0[0]", tr.glsl)
        self.compiles(tr, "fragment")

    def test_geometry_inputs_and_emit(self) -> None:
        header = _sm86.sph("geometry", w3=7 << 24, w4=3)
        tr = glsl_of("geometry", [
            word("isberd", io="I", base="MAP", sz="U8", Rd=1, Ra=RZ, Ra_offset=0),
            word("ald", io="I", sz="32", Rd=2, Ra=RZ, Ra_offset=0x80, Rb=1),
            word("ast", sz="32", Ra=RZ, Ra_offset=0x80, Rb=2, Rc=0),
            word("out", type="EMIT", Rd=0, Ra=0, Rb=RZ),
            word("exit"),
        ], header)  # fmt: skip
        self.assertIn("in_attr0[(r1 < uint(gl_in.length()) ? int(r1) : 0)][0]", tr.glsl)
        self.assertIn("EmitVertex();", tr.glsl)
        self.assertIn("layout(triangles) in;", tr.glsl)
        self.assertIn("layout(triangle_strip, max_vertices = 3) out;", tr.glsl)
        self.compiles(tr, "geometry")
        lines = glsl_of("geometry", [word("exit")], header, Options(gs_input="lines")).glsl
        self.assertIn("layout(lines) in;", lines)

    def test_ldc_is_splits_the_bank_and_offset(self) -> None:
        # The index names a slot in the high half and a byte within that slot in the low half.
        # The instruction can write back to that same register.
        tr = glsl_of("vertex", [
            word("mov__RI", Rd=2, Sb=0x10008),
            word("ldc", mode="IS", sz="32", Rd=2, Ra=2, **{"ConstBankAddress(Sa_bank,Sa_offset)": (0, 4)}),
            word("ast", sz="32", Ra=RZ, Ra_offset=0x70, Rb=2, Rc=RZ),
            word("exit"),
        ])  # fmt: skip
        self.assertIn("r2 = bank_load(0u + (r2 >> 16), (r2 & 65535u) + 4u);", tr.glsl)
        self.assertIn("case 0u: return cb0w_at(byte_addr >> 2);", tr.glsl)
        self.assertIn("case 1u: return cb1w_at(byte_addr >> 2);", tr.glsl)
        self.assertIn("default: return 0u;", tr.glsl)
        self.assertEqual([b["bank"] for b in tr.builder.bindings if b["kind"] == "bank_words"], [0, 1])
        self.compiles(tr, "vertex")

    def test_plain_ldc_keeps_the_whole_address(self) -> None:
        tr = glsl_of("vertex", [
            word("ldc", sz="32", Rd=4, Ra=3, **{"ConstBankAddress(Sa_bank,Sa_offset)": (5, 0x10)}),
            word("exit"),
        ])  # fmt: skip
        self.assertIn("cb5w_at(uint(int(r3) >> 2) + 4u)", tr.glsl)
        self.assertNotIn("bank_load", tr.glsl)
        self.compiles(tr, "vertex")

    def test_multiword_ald_preserves_the_vertex_index(self) -> None:
        # A single instruction selects one vertex. Its first or second destination may
        # also supply the index, including when a component contains arbitrary float bits.
        for stage, header in (("geometry", _sm86.sph("geometry", w3=7 << 24, w4=3)),
                              ("tess_control", _sm86.sph("tess_control", w2=4 << 24)),
                              ("tess_eval", _sm86.sph("tess_eval"))):
            for index in (4, 5):
                with self.subTest(stage=stage, index=index):
                    tr = glsl_of(stage, [
                        word("isberd", io="I", base="MAP", sz="U8", Rd=index, Ra=RZ, Ra_offset=1),
                        word("ald", io="I", sz="128", Rd=4, Ra=RZ, Ra_offset=0x70, Rb=index),
                        word("ast", sz="128", Ra=RZ, Ra_offset=0x70, Rb=4, Rc=RZ),
                        word("exit"),
                    ], header)  # fmt: skip
                    reads = [tr.glsl.index(f"r{r} = floatBitsToUint(gl_in[") for r in range(4, 8)]
                    self.assertEqual(reads[index - 4], max(reads))
                    self.compiles(tr, stage)

    def test_passthrough_geometry_writes_the_layer(self) -> None:
        header = _sm86.sph("geometry", w0=1 << 24)
        tr = glsl_of("geometry", [
            word("lepc", Rd=0),
            word("bmov_dst64_reg", Rb=0),
            word("mov__RI", Rd=1, Sb=3),
            word("ast", sz="32", Ra=RZ, Ra_offset=0x64, Rb=1, Rc=0),
            word("exit"),
            word("out", type="FINAL", Rd=RZ, Ra=0, Rb=RZ),
            word("bmov_dst64_imm"),
            word("exit"),
        ], header)  # fmt: skip
        self.assertEqual(tr.glsl.count("EmitVertex();"), 3)
        self.assertIn("gl_Layer = pt_layer;", tr.glsl)
        self.compiles(tr, "geometry")

    def test_passthrough_viewport_mask_without_layer_picks_the_viewports_layer(self) -> None:
        header = _sm86.sph("geometry", w0=1 << 24)
        tr = glsl_of("geometry", [
            word("lepc", Rd=0),
            word("bmov_dst64_reg", Rb=0),
            word("mov__RI", Rd=1, Sb=6),
            word("ast", sz="32", Ra=RZ, Ra_offset=0x3A0, Rb=1, Rc=0),
            word("exit"),
            word("out", type="FINAL", Rd=RZ, Ra=0, Rb=RZ),
            word("bmov_dst64_imm"),
            word("exit"),
        ], header)  # fmt: skip
        self.assertIn("layout(triangles, invocations = 16) in;", tr.glsl)
        self.assertEqual(tr.glsl.count("gl_Layer = gl_InvocationID % 16;"), 3)
        self.assertEqual(tr.glsl.count("gl_ViewportIndex = gl_InvocationID % 16;"), 3)
        self.compiles(tr, "geometry")

    def test_passthrough_viewport_mask_corrects_each_viewport(self) -> None:
        # vk-caps.md#viewport-limits: the back end's 16 coefficients move each copy for its viewport
        header = _sm86.sph("geometry", w0=1 << 24)
        code = [
            word("lepc", Rd=0),
            word("bmov_dst64_reg", Rb=0),
            word("mov__RI", Rd=1, Sb=6),
            word("ast", sz="32", Ra=RZ, Ra_offset=0x3A0, Rb=1, Rc=0),
            word("exit"),
            word("out", type="FINAL", Rd=RZ, Ra=0, Rb=RZ),
            word("bmov_dst64_imm"),
            word("exit"),
        ]  # fmt: skip
        tr = glsl_of("geometry", code, header)
        self.assertIn("uniform VPFIX { vec4 k[16]; } vpfix;", tr.glsl)
        self.assertIn("vec4 vpk = vpfix.k[gl_InvocationID % 16];", tr.glsl)
        self.assertEqual(tr.glsl.count("gl_Position.xy = gl_Position.xy * vpk.xy + gl_Position.w * vpk.zw;"), 3)
        self.assertEqual([b["kind"] for b in tr.builder.bindings][-1:], ["viewport_fix"])
        self.compiles(tr, "geometry")
        old = glsl_of("geometry", code, header, Options(viewport_fix=False))
        self.assertNotIn("vpfix", old.glsl)
        self.assertNotIn("viewport_fix", [b["kind"] for b in old.builder.bindings])

    def test_at_exit_handler_doing_more_is_refused(self) -> None:
        header = _sm86.sph("geometry", w0=1 << 24)
        with self.assertRaisesRegex(Unsupported, "at-exit handler runs MOV"):
            glsl_of("geometry", [
                word("exit"), word("out", type="FINAL", Rd=RZ, Ra=0, Rb=RZ),
                word("mov__RI", Rd=1, Sb=3), word("exit"),
            ], header)  # fmt: skip

    def test_tessellation_control_levels_and_patch_outputs(self) -> None:
        header = _sm86.sph("tess_control", w2=4 << 24)
        tr = glsl_of("tess_control", [
            word("ast", p="P", sz="128", Ra=RZ, Ra_offset=0x0, Rb=0, Rc=RZ),
            word("ast", p="P", sz="64", Ra=RZ, Ra_offset=0x10, Rb=4, Rc=RZ),
            word("ast", p="P", sz="32", Ra=RZ, Ra_offset=0x18, Rb=6, Rc=RZ),
            word("ast", sz="32", Ra=RZ, Ra_offset=0x70, Rb=7, Rc=RZ),
            word("exit"),
        ], header)  # fmt: skip
        self.assertIn("gl_TessLevelOuter[3] = uintBitsToFloat(r3);", tr.glsl)
        self.assertIn("gl_TessLevelInner[1] = uintBitsToFloat(r5);", tr.glsl)
        # per-patch generic 0 at the last location every device has for per-patch outputs (120 components)
        self.assertIn("layout(location = 29) patch out vec4 patch_attr0;", tr.glsl)
        self.assertLessEqual((PATCH_LOCATION_TOP + 1) * 4, 120)
        self.assertIn("gl_out[gl_InvocationID].gl_Position[0]", tr.glsl)
        self.assertIn("layout(vertices = 4) out;", tr.glsl)
        self.compiles(tr, "tess_control")

    def test_tessellation_evaluation_coordinates(self) -> None:
        tr = glsl_of("tess_eval", [
            word("ald", io="O", sz="64", Rd=0, Ra=RZ, Ra_offset=0x2F0, Rb=RZ),
            word("ast", sz="64", Ra=RZ, Ra_offset=0x70, Rb=0, Rc=RZ),
            word("exit"),
        ])  # fmt: skip
        self.assertIn("r1 = floatBitsToUint(gl_TessCoord[1]);", tr.glsl)
        self.assertIn("layout(quads, equal_spacing, ccw) in;", tr.glsl)
        self.compiles(tr, "tess_eval")

    def test_texture_handles(self) -> None:
        header = _sm86.sph("fragment", w18=0x1)

        def tex(dim: str) -> int:
            return word("tex", lodlc="LZ", Rd=4, Rd2=RZ, Ra=0, Rb=RZ, bank5=2, tsPtrIdx=8, paramA=dim, wmsk=1)

        tr = glsl_of("fragment", [tex("2D"), word("exit")], header)
        self.assertEqual(tr.builder.textures, {(2, 8): "sampler2D"})
        self.assertNotIn("maxPerStageDescriptorSampledImages>=1", tr.builder.needs)
        many = [word("tex", lodlc="LZ", Rd=4, Rd2=RZ, Ra=0, Rb=RZ, bank5=2, tsPtrIdx=8 + k, paramA="2D", wmsk=1)
                for k in range(17)]  # fmt: skip
        tr = glsl_of("fragment", [*many, word("exit")], header)
        self.assertLessEqual({"maxPerStageDescriptorSampledImages>=17", "maxPerStageDescriptorSamplers>=17"},
                             tr.builder.needs)  # fmt: skip
        self.compiles(tr, "fragment")
        with self.assertRaisesRegex(Unsupported, "sampled as sampler2D and as sampler3D"):
            glsl_of("fragment", [tex("2D"), tex("3D"), word("exit")], header)
        urc = word("tex_scr_urc_", lodlc="LZ", Rd=4, Rd2=RZ, Ra=0, Rb=RZ, URc=4, paramA="2D", wmsk=1)
        with self.assertRaisesRegex(Unsupported, "texture handle in a register"):
            glsl_of("fragment", [urc, word("exit")], header)

    def test_compute_indexed_texture(self) -> None:
        # One push word padded to 16 bytes, one UBO and one SSBO precede the combined handles.
        base = 64
        index = word("ulea__UIU", URd=3, URa=2, URc=63, scaleU5=3, Sb=base)
        load = word("uldc_index", sz="32", URd=3, URa=3, **{"ConstBankAddress(Sa_bank,Sa_offset)": (0, 0)})
        sample = word("tex_scr_urc_", lodlc="LL", Rd=5, Rd2=RZ, Ra=0, Rb=7, URc=3, scr="SCR", paramA="2D", wmsk=8)

        def program(words, count=32, total=320):
            s = _sm86.shader("compute", [word("s2ur", URd=2, SRa="SR_CTAID.X"), *words, sample, word("exit")])
            ctl = bytearray(s.control)
            ctl[0xA9] = 1
            ctl[0xB1:0xB4] = bytes((1, 1, count))
            struct.pack_into("<H", ctl, 0xBA, total)
            s = replace(s, control=bytes(ctl))
            sph, insns, stop = ProgramDecoder(_sm86.table()).program(s)
            self.assertIsNone(stop)
            return translate(sph, insns, s.stage, compute_textures=s.compute_textures)

        tr = program([index, load])
        handles = [b["handle"] for b in tr.builder.bindings if b["kind"] == "texture"]
        self.assertEqual(handles, [{"bank": 0, "byte": base + 8 * k} for k in range(32)])
        self.assertIn("maxPerStageDescriptorSamplers>=32", tr.builder.needs)
        self.assertIn("case 312u:", tr.glsl)
        self.assertIn("textureLod(t0_78, vec2(uintBitsToFloat(r0), uintBitsToFloat(r1)), uintBitsToFloat(r7))", tr.glsl)
        self.assertIn("r5 = floatBitsToUint(tv[3])", tr.glsl)
        self.compiles(tr, "compute")
        small = program([index, load], 2, 80)
        self.assertEqual(len(small.builder.textures), 2)
        for words, count, total in (([load], 32, 320), ([index, load, index], 32, 320),
                                    ([index, load], 32, 304), ([index, load], 33, 328)):
            with self.assertRaisesRegex(Unsupported, "texture handle in a register"):
                program(words, count, total)

    def test_uniform_address_carry(self) -> None:
        low = word("ulea__UUU", URd=1, URa=2, URb=1, URc=63, scaleU5=2, UPu=3)
        high = word("uiadd3_x__UUU", URd=4, URa=63, URb=4, URc=63, UPp=3, UPq=7, X="X", **{"UPq@not": 1})
        tr = glsl_of("compute", [low, high, word("exit")])
        self.assertIn("up3 = lk != 0u", tr.glsl)
        self.assertIn("(up3 ? 1u : 0u)", tr.glsl)
        self.compiles(tr, "compute")

    def test_uniform_logic_writes_a_uniform_predicate(self) -> None:
        """ULOP3's predicate is a uniform one, read and written: until 2026-12-31 it went to the plain predicate of
        the same number, which the shader could be using, and the uniform one kept its old value."""
        tr = glsl_of("compute", [word("ulop3__UIU", URd=63, UPu=2, URa=1, Sb=1, URc=63, imm8=0xC0, pop="POR", UPp=4,
                                      **{"UPp@not": 1}), word("exit")])  # fmt: skip
        self.assertRegex(tr.glsl, r"up2 = \(lr\d+ != 0u\) \|\| !up4;")
        self.assertNotRegex(tr.glsl, r"\bp\d = \(")
        self.compiles(tr, "compute")

    def test_quad_butterfly_needs_quads_not_warps(self) -> None:
        def shfl(c: int) -> int:
            return word("shfl__II", shflmd="BFLY", Pu=7, Rd=1, Ra=0, Sb=1, Sc=c)

        header = _sm86.sph("fragment", w18=0x1)
        quad = glsl_of("fragment", [shfl(0x1C03), word("exit")], header)
        self.assertIn("subgroupQuadSwapHorizontal(r0)", quad.glsl)
        self.assertEqual(({"quad_lanes"} & quad.builder.needs, "warp32" in quad.builder.needs), ({"quad_lanes"}, False))
        self.compiles(quad, "fragment")
        warp = glsl_of("fragment", [shfl(0x1F), word("exit")], header)
        self.assertIn("warp32", warp.builder.needs)
        self.compiles(warp, "fragment")

    def test_options_are_checked(self) -> None:
        with self.assertRaisesRegex(ValueError, "gs_input"):
            Options(gs_input="quads").check()


def module(*instructions: tuple[int, list[int]]) -> bytes:
    """A SPIR-V preamble: the header and the given (opcode, operand words)."""
    words = [0x07230203, 0x00010600, 0, 1, 0]
    for op, operands in instructions:
        words += [op | ((1 + len(operands)) << 16), *operands]
    return struct.pack(f"<{len(words)}I", *words)


def ext(name: str) -> tuple[int, list[int]]:
    raw = name.encode() + b"\0" * (4 - len(name) % 4)
    return 10, list(struct.unpack(f"<{len(raw) // 4}I", raw))


class NeedsTest(unittest.TestCase):
    def test_capabilities_and_extensions(self) -> None:
        self.assertEqual(features.needs(module((17, [1]), (17, [2]), (17, [5379]))),
                         ["geometryShader", "shaderDemoteToHelperInvocation"])  # fmt: skip
        self.assertEqual(features.needs(module((17, [1]), ext("SPV_KHR_non_semantic_info"))), [])
        with self.assertRaisesRegex(features.Unknown, "Float64"):
            features.needs(module((17, [10])))
        with self.assertRaisesRegex(features.Unknown, "no entry"):
            features.needs(module((17, [4999])))
        with self.assertRaisesRegex(features.Unknown, "vendor extension SPV_NV_x"):
            features.needs(module((17, [1]), ext("SPV_NV_x")))


@unittest.skipIf(VALIDATOR is None, NO_SDK)
class ValidatorTest(unittest.TestCase):
    def test_refusals_and_the_program_agrees(self) -> None:
        self.assertIn("whole words", VALIDATOR.check(b"\0" * 6))
        self.assertNotEqual(VALIDATOR.check(module((17, [1]))), "")
        spv, err = COMPILER.compile("#version 460\nvoid main() {}\n", "compute", "t.comp")
        self.assertEqual((err, VALIDATOR.check(spv), Validator.cli(spv)), ("", "", ""))


@unittest.skipUnless(VALIDATOR is not None, NO_SDK)
class PipelineTest(unittest.TestCase):
    def test_interface_of_a_vertex_program(self) -> None:
        from sm86.pipeline import Pipeline

        s = _sm86.shader("vertex", [
            word("ldc", sz="32", Rd=0, Ra=RZ, **{"ConstBankAddress(Sa_bank,Sa_offset)": (3, 0x10)}),
            word("ast", sz="32", Ra=RZ, Ra_offset=0x80, Rb=0, Rc=RZ),
            word("exit"),
        ])  # fmt: skip
        p = Pipeline(_sm86.table())
        r = p.run(s)
        self.assertTrue(r.ok, r.detail)
        i = r.interface
        self.assertEqual((i["format"], i["key"], i["stage"], i["set"]), (1, s.key, "vertex", 0))
        self.assertEqual(i["io"]["outputs"], [{"location": 0, "generic": 0}])
        self.assertEqual(i["bindings"][0]["kind"], "uniform_bank")
        self.assertEqual(i["bindings"][0]["bank"], 3)
        self.assertEqual(i["specialization"]["constants"][0]["name"], "POINT_SIZE")
        self.assertEqual(Pipeline.flow_check(r), "straight")


if __name__ == "__main__":
    unittest.main()
