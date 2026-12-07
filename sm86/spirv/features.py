"""What a SPIR-V module asks of the device: its capabilities and extensions read from the binary, as the Vulkan
features or properties (and the 1.3 core facts) a back end must check before it creates the pipeline.

Why a table: the needs are a fact of the module, not of the translator's intentions, so they are read from what
glslang wrote. A capability the table does not know fails the shader (Unknown), so a new one is looked up in the Vulkan
specification ("SPIR-V Environment" appendix, "Capabilities" table) rather than passed on silently. Forbidden by this
project's rules (docs/dev/reference/sm86-interface.md#needs): any vendor extension, float64, int64.
"""

from __future__ import annotations

import struct

OP_CAPABILITY, OP_EXTENSION = 17, 10
# SPIR-V capability number -> the need it names; None: core in Vulkan 1.3 with nothing to check. Numbers from the
# SPIR-V specification's Capability table; the needs are the Vulkan 1.3 specification's names for the feature (or
# property, for subgroups) that enables the capability.
CAPABILITIES = {
    0: None, 1: None,  # Matrix, Shader
    2: "geometryShader", 3: "tessellationShader",
    23: "shaderTessellationAndGeometryPointSize", 24: "shaderTessellationAndGeometryPointSize",
    25: "shaderImageGatherExtended", 27: "shaderStorageImageMultisample", 32: "shaderClipDistance",
    33: "shaderCullDistance", 34: "imageCubeArray", 35: "sampleRateShading",
    41:"shaderResourceResidency", 42: "shaderResourceMinLod", 43: None, 44: None,  # Sampled1D, Image1D
    45: "imageCubeArray", 46: None, 47: None,  # SampledBuffer, ImageBuffer
    48: "shaderStorageImageMultisample", 49: "shaderStorageImageExtendedFormats", 50: None,  # ImageQuery
    51: None,  # DerivativeControl
    52: "sampleRateShading", 55: "shaderStorageImageReadWithoutFormat",
    56: "shaderStorageImageWriteWithoutFormat", 57: "multiViewport",
    61: "subgroup:basic", 62: "subgroup:vote", 63: "subgroup:arithmetic", 64: "subgroup:ballot",
    65: "subgroup:shuffle", 66: "subgroup:shuffle_relative", 67: "subgroup:clustered", 68: "subgroup:quad",
    69: "shaderOutputLayer", 70: "shaderOutputViewportIndex",
    4427: "shaderDrawParameters", 5379: "shaderDemoteToHelperInvocation",
    5254: "shaderOutputViewportIndex+shaderOutputLayer",  # ShaderViewportIndexLayerEXT
}  # fmt: skip
FORBIDDEN_CAPABILITIES = {10: "Float64", 11: "Int64", 12: "Int64Atomics"}
# Extensions glslang writes that are core in SPIR-V 1.6 / Vulkan 1.3 or carry no device need
NEUTRAL_EXTENSIONS = {"SPV_KHR_non_semantic_info", "SPV_KHR_shader_draw_parameters",
                      "SPV_EXT_demote_to_helper_invocation", "SPV_KHR_storage_buffer_storage_class",
                      "SPV_EXT_shader_viewport_index_layer"}  # fmt: skip


class Unknown(ValueError):
    pass


def _words(spv: bytes) -> tuple[int, ...]:
    return struct.unpack_from(f"<{len(spv) // 4}I", spv)


def read(spv: bytes) -> tuple[set[int], set[str]]:
    """(capabilities, extensions) declared by the module."""
    w = _words(spv)
    caps, exts, k = set(), set(), 5
    while k < len(w):
        op, n = w[k] & 0xFFFF, w[k] >> 16
        if n == 0:
            raise Unknown(f"SPIR-V word {k} has length 0")
        if op == OP_CAPABILITY:
            caps.add(w[k + 1])
        elif op == OP_EXTENSION:
            raw = struct.pack(f"<{n - 1}I", *w[k + 1 : k + n])
            exts.add(raw.split(b"\0", 1)[0].decode())
        elif op not in (11, 14, 15, 16, 3, 5, 6, 7, 8):  # past the preamble (ExtInstImport, MemoryModel, EntryPoint...)
            break
        k += n
    return caps, exts


def needs(spv: bytes) -> list[str]:
    """The device needs of a module, sorted; Unknown for a capability not in the table or one the rules forbid."""
    caps, exts = read(spv)
    out: set[str] = set()
    for c in caps:
        if c in FORBIDDEN_CAPABILITIES:
            raise Unknown(f"capability {FORBIDDEN_CAPABILITIES[c]} is not allowed (no float64 / int64)")
        if c not in CAPABILITIES:
            raise Unknown(f"SPIR-V capability {c} has no entry in sm86/spirv/features.py: look up its Vulkan feature")
        if CAPABILITIES[c]:
            out.update(CAPABILITIES[c].split("+"))
    for e in exts - NEUTRAL_EXTENSIONS:
        if not e.startswith(("SPV_KHR_", "SPV_EXT_")):
            raise Unknown(f"vendor extension {e} is not allowed")
        out.add(e)
    return sorted(out)
