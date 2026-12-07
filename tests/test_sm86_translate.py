"""Tests for the SM86 -> GLSL -> SPIR-V translator on synthetic programs (instruction words built from field names,
tests/_sm86.py; no game shader): the 64-bit and carry arithmetic without int64, the fragment inputs' w fold, the
geometry and tessellation stages' inputs and outputs, the passthrough geometry program, texture handles, the device
needs read from a module, the validator and the interface. Needs the encoding specification (decision 0010); the
SPIR-V parts also the Vulkan SDK; each is skipped with the reason when missing (the gate's --check needs both).
"""

from __future__ import annotations

import struct
import unittest

import _sm86

from sm86.front.program import ProgramDecoder
from sm86.glsl import Options, Unsupported, translate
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
    return _sm86.encode(_sm86.spec(), name, **fields)


def glsl_of(stage: str, words: list[int], header: list[int] | None = None, opts: Options | None = None, **kw):
    s = _sm86.shader(stage, words, header, **kw)
    sph, insns, stop = ProgramDecoder(_sm86.spec()).program(s)
    assert stop is None, stop.status
    return translate(sph, insns, stage, s.compute_shape, s.c1, opts or Options())


@unittest.skipUnless(_sm86.spec(), _sm86.NO_SPEC)
class TranslateTest(unittest.TestCase):
    def compiles(self, tr, stage: str) -> None:
        if COMPILER is None:
            return
        spv, err = COMPILER.compile(tr.glsl, stage, f"test.{stage}", tr.structured)
        self.assertEqual(err, "", tr.glsl)
        self.assertEqual(VALIDATOR.check(spv), "")

    def test_vertex_outputs(self) -> None:
        tr = glsl_of("vertex", [
            word("mov__RI", Rd=0, Sb=0x3F800000),
            word("ast__LOGICAL_RaRZ", sz="32", Ra=RZ, Ra_offset=0x7C, Rb=0, Rc=RZ),
            word("ast__LOGICAL_RaRZ", sz="64", Ra=RZ, Ra_offset=0x80, Rb=0, Rc=RZ),
            word("ast__LOGICAL_RaRZ", sz="32", Ra=RZ, Ra_offset=0x5C, Rb=0, Rc=RZ),
            word("exit_"),
        ])  # fmt: skip
        self.assertIn("gl_Position[3] = uintBitsToFloat(r0);", tr.glsl)
        self.assertIn("out_attr0[1] = uintBitsToFloat(r1);", tr.glsl)
        self.assertIn("layout(constant_id = 0) const float POINT_SIZE", tr.glsl)
        self.assertEqual(tr.builder.dropped, {0x5C})
        self.compiles(tr, "vertex")

    def test_carry_and_64_bit_shifts_without_int64(self) -> None:
        tr = glsl_of("compute", [
            word("iadd3_noimm__RRR_RRR", Rd=2, Pu=0, Pv=7, Ra=0, Rb=1, Rc=RZ),
            word("shf__RRR_RRR", dir="R", fmt="U64", hilo="LO", Rd=3, Ra=0, Rb=1, Rc=2),
            word("exit_"),
        ])  # fmt: skip
        self.assertIn("uaddCarry", tr.glsl)
        self.assertIn("shr64(uvec2(", tr.glsl)
        self.assertNotIn("int64", tr.glsl)
        self.compiles(tr, "compute")

    def test_fragment_w_fold(self) -> None:
        """IPA a[0x7c] (w), MUFU.RCP, IPA a[0x80] (attribute * w), FMUL by 1 / w: the attribute as interpolated."""
        header = _sm86.sph("fragment", w6=2, w18=0xF)
        tr = glsl_of("fragment", [
            word("ipa_", ipaop="PASS", Rd=0, attr=0x7C // 4),
            word("mufu__RRR_RR", mufuop="RCP", Rd=1, Rb=0),
            word("ipa_", ipaop="PASS", Rd=2, attr=0x80 // 4),
            word("fmul__RRR_RR", scale="noscale", Rd=3, Ra=2, Rb=1),
            word("exit_"),
        ], header)  # fmt: skip
        self.assertIn("r3 = floatBitsToUint(in_attr0[0]);", tr.glsl)
        self.compiles(tr, "fragment")

    def test_exit_predicate_operand(self) -> None:
        """`@!P0 EXIT P1`: the lane exits only when both hold (as BRA's operand); otherwise it goes on to the last
        EXIT."""
        header = _sm86.sph("fragment", w6=2, w18=0xF)
        tr = glsl_of("fragment", [
            word("mov__RI", Rd=0, Sb=0x3F800000),
            word("fsetp__RRR_RRR", fcomp="GT", bop="AND", Pu=0, Pv=7, Ra=0, Rb=RZ, Pp=7),
            word("fsetp__RRR_RRR", fcomp="LT", bop="AND", Pu=1, Pv=7, Ra=0, Rb=RZ, Pp=7),
            word("exit_", Pg=0, **{"Pg@not": 1}, Pp=1),
            word("mov__RI", Rd=0, Sb=0x3F000000),
            word("exit_"),
        ], header)  # fmt: skip
        self.assertIn("if (p1) { out_color0[0]", tr.glsl)
        self.compiles(tr, "fragment")

    def test_geometry_inputs_and_emit(self) -> None:
        header = _sm86.sph("geometry", w3=7 << 24, w4=3)
        tr = glsl_of("geometry", [
            word("isberd_", io="I", base="MAP", skew="noskew", sz="U8", Rd=1, Ra=RZ, Ra_offset=0),
            word("ald__LOGICAL_RaRZ_default", io="I", sz="32", Rd=2, Ra=RZ, Ra_offset=0x80, Rb=1),
            word("ast__LOGICAL_RaRZ", sz="32", Ra=RZ, Ra_offset=0x80, Rb=2, Rc=0),
            word("out__EMIT_Rb", type="EMIT", Rd=0, Ra=0, Rb=RZ),
            word("exit_"),
        ], header)  # fmt: skip
        self.assertIn("in_attr0[(r1 < uint(gl_in.length()) ? int(r1) : 0)][0]", tr.glsl)
        self.assertIn("EmitVertex();", tr.glsl)
        self.assertIn("layout(triangles) in;", tr.glsl)
        self.assertIn("layout(triangle_strip, max_vertices = 3) out;", tr.glsl)
        self.compiles(tr, "geometry")
        lines = glsl_of("geometry", [word("exit_")], header, Options(gs_input="lines")).glsl
        self.assertIn("layout(lines) in;", lines)

    def test_passthrough_geometry_writes_the_layer(self) -> None:
        header = _sm86.sph("geometry", w0=1 << 24)
        tr = glsl_of("geometry", [
            word("lepc_", Rd=0),
            word("bmov_dst64__R", Rb=0),
            word("mov__RI", Rd=1, Sb=3),
            word("ast__LOGICAL_RaRZ", sz="32", Ra=RZ, Ra_offset=0x64, Rb=1, Rc=0),
            word("exit_"),
            word("out__FINAL", type="FINAL", Rd=RZ, Ra=0, Rb=RZ),
            word("bmov_dst64__I", Sb=0),
            word("exit_"),
        ], header)  # fmt: skip
        self.assertEqual(tr.glsl.count("EmitVertex();"), 3)
        self.assertIn("gl_Layer = pt_layer;", tr.glsl)
        self.compiles(tr, "geometry")

    def test_passthrough_viewport_mask_without_layer_picks_the_viewports_layer(self) -> None:
        header = _sm86.sph("geometry", w0=1 << 24)
        tr = glsl_of("geometry", [
            word("lepc_", Rd=0),
            word("bmov_dst64__R", Rb=0),
            word("mov__RI", Rd=1, Sb=6),
            word("ast__LOGICAL_RaRZ", sz="32", Ra=RZ, Ra_offset=0x3A0, Rb=1, Rc=0),
            word("exit_"),
            word("out__FINAL", type="FINAL", Rd=RZ, Ra=0, Rb=RZ),
            word("bmov_dst64__I", Sb=0),
            word("exit_"),
        ], header)  # fmt: skip
        self.assertIn("layout(triangles, invocations = 16) in;", tr.glsl)
        self.assertEqual(tr.glsl.count("gl_Layer = gl_InvocationID % 16;"), 3)
        self.assertEqual(tr.glsl.count("gl_ViewportIndex = gl_InvocationID % 16;"), 3)
        self.compiles(tr, "geometry")

    def test_at_exit_handler_doing_more_is_refused(self) -> None:
        header = _sm86.sph("geometry", w0=1 << 24)
        with self.assertRaisesRegex(Unsupported, "at-exit handler runs MOV"):
            glsl_of("geometry", [
                word("exit_"), word("out__FINAL", type="FINAL", Rd=RZ, Ra=0, Rb=RZ),
                word("mov__RI", Rd=1, Sb=3), word("exit_"),
            ], header)  # fmt: skip

    def test_tessellation_control_levels_and_patch_outputs(self) -> None:
        header = _sm86.sph("tess_control", w2=4 << 24)
        tr = glsl_of("tess_control", [
            word("ast__PATCH_RaRZ", p="P", sz="128", Ra=RZ, Ra_offset=0x0, Rb=0, Rc=RZ),
            word("ast__PATCH_RaRZ", p="P", sz="64", Ra=RZ, Ra_offset=0x10, Rb=4, Rc=RZ),
            word("ast__PATCH_RaRZ", p="P", sz="32", Ra=RZ, Ra_offset=0x18, Rb=6, Rc=RZ),
            word("ast__LOGICAL_RaRZ", sz="32", Ra=RZ, Ra_offset=0x70, Rb=7, Rc=RZ),
            word("exit_"),
        ], header)  # fmt: skip
        self.assertIn("gl_TessLevelOuter[3] = uintBitsToFloat(r3);", tr.glsl)
        self.assertIn("gl_TessLevelInner[1] = uintBitsToFloat(r5);", tr.glsl)
        self.assertIn("layout(location = 31) patch out vec4 patch_attr0;", tr.glsl)
        self.assertIn("gl_out[gl_InvocationID].gl_Position[0]", tr.glsl)
        self.assertIn("layout(vertices = 4) out;", tr.glsl)
        self.compiles(tr, "tess_control")

    def test_tessellation_evaluation_coordinates(self) -> None:
        tr = glsl_of("tess_eval", [
            word("ald__LOGICAL_RaRZ_default", io="O", sz="64", Rd=0, Ra=RZ, Ra_offset=0x2F0, Rb=RZ),
            word("ast__LOGICAL_RaRZ", sz="64", Ra=RZ, Ra_offset=0x70, Rb=0, Rc=RZ),
            word("exit_"),
        ])  # fmt: skip
        self.assertIn("r1 = floatBitsToUint(gl_TessCoord[1]);", tr.glsl)
        self.assertIn("layout(quads, equal_spacing, ccw) in;", tr.glsl)
        self.compiles(tr, "tess_eval")

    def test_texture_handles(self) -> None:
        header = _sm86.sph("fragment", w18=0x1)

        def tex(dim: str) -> int:
            return word("tex_", lodlc="LZ", Rd=4, Rd2=RZ, Ra=0, Rb=RZ, bank5=2, tsPtrIdx=8, paramA=dim, wmsk=1)

        tr = glsl_of("fragment", [tex("2D"), word("exit_")], header)
        self.assertEqual(tr.builder.textures, {(2, 8): "sampler2D"})
        self.assertNotIn("maxPerStageDescriptorSampledImages>=1", tr.builder.needs)
        many = [word("tex_", lodlc="LZ", Rd=4, Rd2=RZ, Ra=0, Rb=RZ, bank5=2, tsPtrIdx=8 + k, paramA="2D", wmsk=1)
                for k in range(17)]  # fmt: skip
        tr = glsl_of("fragment", [*many, word("exit_")], header)
        self.assertLessEqual({"maxPerStageDescriptorSampledImages>=17", "maxPerStageDescriptorSamplers>=17"},
                             tr.builder.needs)  # fmt: skip
        self.compiles(tr, "fragment")
        with self.assertRaisesRegex(Unsupported, "sampled as sampler2D and as sampler3D"):
            glsl_of("fragment", [tex("2D"), tex("3D"), word("exit_")], header)
        urc = word("tex_scr_urc_", lodlc="LZ", Rd=4, Rd2=RZ, Ra=0, Rb=RZ, URc=4, paramA="2D", wmsk=1)
        with self.assertRaisesRegex(Unsupported, "texture handle in a register"):
            glsl_of("fragment", [urc, word("exit_")], header)

    def test_quad_butterfly_needs_quads_not_warps(self) -> None:
        def shfl(c: int) -> int:
            return word("shfl__RII", shflmd="BFLY", Pu=7, Rd=1, Ra=0, Sb=1, Sc=c)

        header = _sm86.sph("fragment", w18=0x1)
        quad = glsl_of("fragment", [shfl(0x1C03), word("exit_")], header)
        self.assertIn("subgroupQuadSwapHorizontal(r0)", quad.glsl)
        self.assertEqual(({"quad_lanes"} & quad.builder.needs, "warp32" in quad.builder.needs), ({"quad_lanes"}, False))
        self.compiles(quad, "fragment")
        warp = glsl_of("fragment", [shfl(0x1F), word("exit_")], header)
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


@unittest.skipUnless(_sm86.spec() and VALIDATOR is not None, NO_SDK or _sm86.NO_SPEC)
class PipelineTest(unittest.TestCase):
    def test_interface_of_a_vertex_program(self) -> None:
        from sm86.pipeline import Pipeline

        s = _sm86.shader("vertex", [
            word("ldc__RaRZ", sz="32", Rd=0, Ra=RZ, **{"ConstBankAddress0(Sa_bank,Ra_offset)": (3, 0x10)}),
            word("ast__LOGICAL_RaRZ", sz="32", Ra=RZ, Ra_offset=0x80, Rb=0, Rc=RZ),
            word("exit_"),
        ])  # fmt: skip
        p = Pipeline(_sm86.spec())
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
