"""GLSL to SPIR-V inside the calling process, through libshaderc (the library glslc is built on), loaded with ctypes.

Why in-process: one glslc per program spends most of its time setting up glslang's built-in declarations again;
mkw-recomp measured 240 programs at 40.3 s that way and 11.7 s in one process, with byte-identical SPIR-V
(11/11/2026). Ported from mkw-recomp 6de36c19 `tools/shaders/shaderc_lib.py` (MIT; THIRD_PARTY_NOTICES.md); changed:
the library comes from sdk.py, stage names are this project's, no glslc fallback.

Optimised for performance (glslc -O), as mkw-recomp shipped, except a program kept as a `switch (pc)` (flow.py could
not structure it), which is compiled without optimisation. Measured 07/12/2026: on a third of the 686 dumped shaders,
-O0 wrote 7.23 MB in 1.8 s of compile and validation, -Os 3.16 MB in 4.8 s, -O 3.13 MB in 5.8 s, all valid; but the
largest switch programs of the whole game came out larger and far slower with -O (FS b373d8cb..., 8,112 instructions:
-O0 1.09 MB in 0.25 s, -O 2.13 MB in 25 s, 95 s in a 16-worker run; VS 6f98ea89...: 0.36 MB in 0.08 s against
1.26 MB in 3.9 s). A failure is read in the GLSL (translate_all.py --glsl), not in the SPIR-V.
"""

from __future__ import annotations

import ctypes

from . import sdk

# shaderc.h shaderc_shader_kind
KIND = {"vertex": 0, "fragment": 1, "compute": 2, "geometry": 3, "tess_control": 4, "tess_eval": 5}
VULKAN, VULKAN_1_3 = 0, (1 << 22) | (3 << 12)  # env.h: shaderc_target_env_vulkan, shaderc_env_version_vulkan_1_3
ZERO, PERFORMANCE = 0, 2  # shaderc_optimization_level_zero, _performance

_P = ctypes.c_void_p
_API = {
    "shaderc_compiler_initialize": (_P, []),
    "shaderc_compile_options_initialize": (_P, []),
    "shaderc_compile_options_set_target_env": (None, [_P, ctypes.c_int, ctypes.c_uint32]),
    "shaderc_compile_options_set_optimization_level": (None, [_P, ctypes.c_int]),
    "shaderc_compile_into_spv": (_P, [_P, ctypes.c_char_p, ctypes.c_size_t, ctypes.c_int, ctypes.c_char_p,
                                      ctypes.c_char_p, _P]),  # fmt: skip
    "shaderc_result_get_compilation_status": (ctypes.c_int, [_P]),
    "shaderc_result_get_length": (ctypes.c_size_t, [_P]),
    "shaderc_result_get_bytes": (_P, [_P]),
    "shaderc_result_get_error_message": (ctypes.c_char_p, [_P]),
    "shaderc_result_release": (None, [_P]),
}


class Shaderc:
    """One compiler and its options, for one process (a translate_all.py worker)."""

    def __init__(self, path: str | None = None) -> None:
        self.lib = ctypes.CDLL(path or sdk.library("shaderc"))
        for name, (res, args) in _API.items():
            fn = getattr(self.lib, name)
            fn.restype, fn.argtypes = res, args
        self.comp = self.lib.shaderc_compiler_initialize()
        self.opts = {}
        for optimise, level in ((True, PERFORMANCE), (False, ZERO)):
            o = self.opts[optimise] = self.lib.shaderc_compile_options_initialize()
            self.lib.shaderc_compile_options_set_target_env(o, VULKAN, VULKAN_1_3)
            self.lib.shaderc_compile_options_set_optimization_level(o, level)

    def compile(self, src: str, stage: str, name: str, optimise: bool = True) -> tuple[bytes, str]:
        """(SPIR-V, "") or (b"", the error text as glslc prints it)."""
        data = src.encode()
        r = self.lib.shaderc_compile_into_spv(self.comp, data, len(data), KIND[stage], name.encode(), b"main",
                                              self.opts[optimise])  # fmt: skip
        try:
            if self.lib.shaderc_result_get_compilation_status(r):
                return b"", (self.lib.shaderc_result_get_error_message(r) or b"").decode(errors="replace")
            return ctypes.string_at(self.lib.shaderc_result_get_bytes(r), self.lib.shaderc_result_get_length(r)), ""
        finally:
            self.lib.shaderc_result_release(r)
