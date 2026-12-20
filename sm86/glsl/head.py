"""SM86 -> GLSL: the lines before main() (version, extensions, the stage's layout, helper functions, inputs and outputs,
resources) and the interface record of the same resources (interface.py reads Builder.bindings).

Why one place: a binding's GLSL declaration and its interface entry are written together, so the back end binds
exactly what the SPIR-V declares (docs/dev/reference/sm86-interface.md). Bindings are set 0, numbered from 0 in this
order: constant banks (and their word views), storage buffers, textures, images.

Ported in part from mkw-recomp 6de36c19 `sm86/translate/glsl/head.py` (MIT; THIRD_PARTY_NOTICES.md): the bank word
view and its bound, interpolation from the input map. Changed here: no support buffer (the point size is a
specialization constant), no task / mesh wrappers, the geometry and tessellation layouts, and the interface entries.
"""

from __future__ import annotations

from .attrs import GS_INPUT_VERTICES, PATCH_LOCATION_TOP
from .common import (
    HMMA_FN,
    LDSM_FN,
    LOP3_FN,
    MOVM_FN,
    NMINMAX_FN,
    PRMT_FN,
    SHFL4_FN,
    SHFL_FN,
    U64_FN,
    WARP_FN,
    Unsupported,
)

# Specialization constants every program of a stage may declare (docs/dev/reference/sm86-interface.md#specialization)
SPEC_POINT_SIZE = 0
GS_OUT = {"points": "points", "line_strip": "line_strip", "triangle_strip": "triangle_strip"}
TESS_DOMAINS = ("quads", "triangles", "isolines")
TESS_SPACINGS = ("equal_spacing", "fractional_even_spacing", "fractional_odd_spacing")
SAMPLER_DIMS = {"sampler1D": 1, "sampler2D": 2, "sampler3D": 3, "samplerCube": 2, "sampler2DArray": 3,
                "samplerCubeArray": 3, "sampler1DArray": 2, "sampler2DMS": 2, "sampler2DMSArray": 3}  # fmt: skip
# Per-stage descriptor counts Vulkan guarantees (the specification's "Required Limits" table): a program with more of a
# kind records the limit it needs (docs/dev/reference/sm86-interface.md#needs). A combined sampler counts as a sampler
# and as a sampled image; a bank's word view is a storage buffer.
STAGE_LIMITS = (("maxPerStageDescriptorUniformBuffers", ("uniform_bank", "viewport_fix"), 12),
                ("maxPerStageDescriptorStorageBuffers", ("storage", "bank_words"), 4),
                ("maxPerStageDescriptorSampledImages", ("texture",), 16),
                ("maxPerStageDescriptorSamplers", ("texture",), 16),
                ("maxPerStageDescriptorStorageImages", ("image",), 4))  # fmt: skip


def interp(b, attr: int) -> str:
    """A fragment input's interpolation from the program header's input map: constant -> flat, screen linear ->
    noperspective; a mix of modes in one attribute takes the default (smooth)."""
    modes = {b.sph.imap_mode(attr, c) for c in range(4)} - {0}
    return {1: "flat ", 3: "noperspective "}.get(modes.pop(), "") if len(modes) == 1 else ""


def stage_layout(b, opts) -> list[str]:
    st = b.stage
    if st == "compute":
        x, y, z, _ = b.shape
        return [f"layout(local_size_x = {x}, local_size_y = {y}, local_size_z = {z}) in;"]
    if st == "geometry":
        sph = b.sph
        invocations = sph.gs_invocations * (b.viewport_fanout or 1)
        if invocations > 32:
            raise Unsupported(f"geometry invocations {invocations} past the 32 Vulkan guarantees")
        inv = f", invocations = {invocations}" if invocations > 1 else ""
        out = [f"layout({opts.gs_input}{inv}) in;"]
        if sph.gs_passthrough:
            n = GS_INPUT_VERTICES[opts.gs_input]
            topo = {1: "points", 2: "line_strip", 4: "line_strip", 3: "triangle_strip", 6: "triangle_strip"}[n]
            return out + [f"layout({topo}, max_vertices = {min(n, 3)}) out;"]
        topo = sph.gs_topology
        if topo is None:
            raise Unsupported(f"geometry output topology {(sph.words[3] >> 24) & 15}")
        if not sph.gs_max_vertices:
            raise Unsupported("geometry program with no output vertex")
        return out + [f"layout({GS_OUT[topo]}, max_vertices = {sph.gs_max_vertices}) out;"]
    if st == "tess_control":
        n = b.sph.words[2] >> 24  # threads per input primitive: the output patch's control points (Ryujinx)
        if not n:
            raise Unsupported("tessellation control program with no output control point")
        return [f"layout(vertices = {n}) out;"]
    if st == "tess_eval":
        return [f"layout({opts.tess_domain}, {opts.tess_spacing}, {opts.tess_winding}) in;"]
    return []


def helpers(b) -> list[str]:
    out = []
    if b.uses_subgroup:
        out += ["#extension GL_KHR_shader_subgroup_basic : require",
                "#extension GL_KHR_shader_subgroup_ballot : require",
                "#extension GL_KHR_shader_subgroup_vote : require",
                "#extension GL_KHR_shader_subgroup_shuffle : require"]  # fmt: skip
        if b.uses_arith:
            out.append("#extension GL_KHR_shader_subgroup_arithmetic : require")
        if b.uses_quad:
            out.append("#extension GL_KHR_shader_subgroup_quad : require")
    if b.uses_nminmax:
        out.append("#extension GL_EXT_spirv_intrinsics : require")
    if b.images:
        out.append("#extension GL_EXT_shader_image_load_formatted : require")
    if b.uses_shadow_lod:
        out.append("#extension GL_EXT_texture_shadow_lod : require")
    if b.uses_demote:
        out.append("#extension GL_EXT_demote_to_helper_invocation : require")
    if b.uses_subgroup:
        out.append(WARP_FN)
    if b.uses_shfl4:
        out.append(SHFL4_FN)
    if b.uses_shared:
        words = (b.shape[3] + 3) // 4 if b.shape[3] else 0
        if not words:
            raise Unsupported("shared memory access with no shared size in the control section")
        # doc: docs/dev/reference/sm86-translator.md#shared-memory
        # One spare word takes every access past the end (an index below the start wraps past it too): the console
        # lets a program read past its shared window without stopping (the SDF font's compute reads a row beyond
        # each edge of its tile), Vulkan leaves it undefined and NVIDIA with shader error reporting stops the GPU.
        out += [f"const uint SMEM_WORDS = {words}u;", "shared uint smem[SMEM_WORDS + 1u];",
                "#define SMEM(i) smem[min(uint(i), SMEM_WORDS)]"]
        if b.uses_ldsm:
            out.append(LDSM_FN)
    for used, fn in ((b.uses_hmma, HMMA_FN), (b.uses_movm, MOVM_FN), (b.uses_lop3, LOP3_FN), (b.uses_shfl, SHFL_FN),
                     (b.uses_prmt, PRMT_FN), (b.uses_nminmax, NMINMAX_FN), (b.uses_u64, U64_FN)):  # fmt: skip
        if used:
            out.append(fn)
    if b.lmem_bytes:
        sph_bytes = b.sph.local_memory_bytes if b.sph else 0
        out += [f"const uint LMEM_WORDS = {(max(b.lmem_bytes, sph_bytes) + 3) // 4}u;", "uint lmem[LMEM_WORDS];"]
    return out


def stage_io(b) -> list[str]:
    """Inputs and outputs. Generic attribute g is location g; per-patch generic k is PATCH_LOCATION_TOP - k."""
    st, out = b.stage, []
    arr_in = "[]" if st in ("geometry", "tess_control", "tess_eval") else ""
    for a in sorted(b.in_attrs):
        q = interp(b, a) if st == "fragment" and b.sph else ""
        out.append(f"layout(location = {a}) {q}in vec4 in_attr{a}{arr_in};")
    if st == "fragment":
        out += [f"layout(location = {t}) out vec4 out_color{t};" for t in sorted(b.out_attrs)]
        return out
    arr_out = "[]" if st == "tess_control" else ""
    out += [f"layout(location = {a}) out vec4 out_attr{a}{arr_out};" for a in sorted(b.out_attrs)]
    for k in sorted(b.patch_in | b.patch_out):
        loc = PATCH_LOCATION_TOP - k
        if loc in b.in_attrs | b.out_attrs or loc < 0:
            raise Unsupported(f"per-patch generic {k} collides with generic {loc} (location rule, attrs.py)")
        out.append(f"layout(location = {loc}) patch {'out' if k in b.patch_out else 'in'} vec4 patch_attr{k};")
    if b.clip and st != "tess_control":
        out.append(f"out float gl_ClipDistance[{b.clip}];")
    if st == "vertex":
        out.append(f"layout(constant_id = {SPEC_POINT_SIZE}) const float POINT_SIZE = 1.0;")
    return out


def resources(b) -> list[str]:
    """Bindings, and b.bindings: their interface entries (interface.py)."""
    head, nb, binds = [], 0, []
    for n in sorted(b.cbufs):
        head.append(f"layout(std140, binding = {nb}) uniform CB{n} {{ uvec4 d[4096]; }} cb{n};")
        binds.append({"binding": nb, "kind": "uniform_bank", "bank": n,
                      "fixed_bytes": sorted(b.cb_fixed.get(n, ()))})  # fmt: skip
        nb += 1
        if n in b.cbufs_w:
            # The same bank as words for computed addresses, through a read-only storage view of its own binding and
            # bounded by that range: a word past it reads 0, as the console's constant bank does.
            head.append(f"layout(std430, binding = {nb}) readonly buffer CB{n}W {{ uint w[]; }} cb{n}w;")
            head.append(f"uint cb{n}w_at(uint i) {{ return i < uint(cb{n}w.w.length()) ? cb{n}w.w[i] : 0u; }}")
            binds.append({"binding": nb, "kind": "bank_words", "bank": n})
            nb += 1
    if b.bank_indexed:
        # All indexed loads in the checked set select among these bounded word views.
        head.append("uint bank_load(uint slot, uint byte_addr) { switch (slot) {")
        for n in sorted(b.cbufs_w):
            head.append(f"case {n}u: return cb{n}w_at(byte_addr >> 2);")
        head.append("default: return 0u; } }")
    for o in sorted(b.ssbos):
        head.append(f"layout(std430, binding = {nb}) buffer SB{o:x} {{ uint d[]; }} sb{o:x};")
        binds.append({"binding": nb, "kind": "storage", "address": {"bank": 0, "byte": o},
                      "written": o in b.ssbos_written})  # fmt: skip
        nb += 1
    for (bank, idx), t in sorted(b.textures.items()):
        head.append(f"layout(binding = {nb}) uniform {t} t{bank}_{idx};")
        binds.append({"binding": nb, "kind": "texture", "type": t, "handle": {"bank": bank, "byte": idx * 4},
                      "bindless": bank >= 3})  # fmt: skip
        nb += 1
    for (bank, idx), t in sorted(b.images.items()):
        fmt = "r32ui, " if t.startswith("uimage") else ""
        head.append(f"layout({fmt}binding = {nb}) uniform {t} i{bank}_{idx};")
        binds.append({"binding": nb, "kind": "image", "type": t, "handle": {"bank": bank, "byte": idx * 4},
                      "format": "r32ui" if fmt else None, "atomic": bool(fmt), "bindless": bank >= 3,
                      "written": (bank, idx) in b.images_written})  # fmt: skip
        nb += 1
    if b.viewport_fix:
        # the back end's own 16 vec4: per viewport, the clip-space correction of one past the device's limits
        # (docs/dev/reference/vk-caps.md#viewport-limits); identity (1, 1, 0, 0) for one inside them
        head.append(f"layout(std140, binding = {nb}) uniform VPFIX {{ vec4 k[16]; }} vpfix;")
        binds.append({"binding": nb, "kind": "viewport_fix"})
        nb += 1
    for bank, idx in sorted(b.txq_tex):
        n = SAMPLER_DIMS.get(b.textures[(bank, idx)].replace("Shadow", ""), 2)
        sz = f"textureSize(t{bank}_{idx}, l)"
        v = sz if n == 3 else f"ivec3({sz}, 1)" if n == 2 else f"ivec3({sz}, 1, 1)"
        head.append(f"ivec3 txqsz_{bank}_{idx}(int l) {{ return {v}; }}")
    b.bindings = binds
    for limit, kinds, guaranteed in STAGE_LIMITS:
        n = sum(1 for x in binds if x["kind"] in kinds)
        if n > guaranteed:
            b.needs.add(f"{limit}>={n}")
    return head


def declarations(b, opts, extra: list[str]) -> list[str]:
    """Every line before main(); extra: functions the body needs that read the resources (global search, ipa_dyn)."""
    cap = "0x10000u" if b.stage == "compute" else "0x1000u"
    # LOOP_CAP: jumps or loop passes before giving up, so a wrongly structured loop cannot hang the GPU (mkw-recomp:
    # 65536 passes in every pixel took the GPU past the driver's timeout; 4096 is a bound, not a measured need)
    lines = ["#version 460", *helpers(b), f"#define LOOP_CAP {cap}", *stage_layout(b, opts), *stage_io(b),
             *resources(b), *extra]  # fmt: skip
    # extensions must come before anything else but #version
    exts = [x for x in lines if x.startswith("#extension")]
    return [lines[0], *exts, *[x for x in lines[1:] if not x.startswith("#extension")]]
