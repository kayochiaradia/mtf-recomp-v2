"""SPIR-V validation for Vulkan 1.3: the validator spirv-val runs (SPIRV-Tools), called in the process through its C
API (spvValidateBinary), with the same default options as `spirv-val --target-env vulkan1.3`. Validator.cli runs the
spirv-val program itself, for checking that the two agree (tests) and where the library is missing: Ubuntu 24.04's
`spirv-tools` package ships the program and static libraries only (seen in WSL, 2026-12-07).
"""

from __future__ import annotations

import ctypes
import subprocess
import tempfile
from pathlib import Path

from . import sdk

SPV_ENV_VULKAN_1_3 = 25  # libspirv.h spv_target_env, counted from SPV_ENV_UNIVERSAL_1_0 = 0


class _Position(ctypes.Structure):
    _fields_ = [("line", ctypes.c_size_t), ("column", ctypes.c_size_t), ("index", ctypes.c_size_t)]


class _Diagnostic(ctypes.Structure):
    _fields_ = [("position", _Position), ("error", ctypes.c_char_p), ("isTextSource", ctypes.c_bool)]


class Validator:
    def __init__(self, path: str | None = None) -> None:
        try:
            self.lib: ctypes.CDLL | None = ctypes.CDLL(path or sdk.library("spirv-tools"))
        except sdk.SdkMissing:
            sdk.spirv_val()  # SdkMissing, with what to install, when the program is missing too
            self.lib = None
            return
        self.lib.spvContextCreate.restype = ctypes.c_void_p
        self.lib.spvContextCreate.argtypes = [ctypes.c_int]
        self.lib.spvValidateBinary.restype = ctypes.c_int
        self.lib.spvValidateBinary.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t,
                                               ctypes.POINTER(ctypes.POINTER(_Diagnostic))]  # fmt: skip
        self.lib.spvDiagnosticDestroy.argtypes = [ctypes.POINTER(_Diagnostic)]
        self.ctx = self.lib.spvContextCreate(SPV_ENV_VULKAN_1_3)

    def check(self, spv: bytes) -> str:
        """"" when valid, else the validator's message."""
        if len(spv) % 4:
            return f"SPIR-V of {len(spv)} bytes is not whole words"
        if self.lib is None:
            return self.cli(spv)
        buf = ctypes.create_string_buffer(spv, len(spv))
        diag = ctypes.POINTER(_Diagnostic)()
        res = self.lib.spvValidateBinary(self.ctx, buf, len(spv) // 4, ctypes.byref(diag))
        try:
            if res == 0:
                return ""
            text = diag.contents.error.decode(errors="replace") if diag else ""
            return text.strip() or f"spvValidateBinary returned {res}"
        finally:
            if diag:
                self.lib.spvDiagnosticDestroy(diag)

    @staticmethod
    def cli(spv: bytes) -> str:
        """The same check through the spirv-val program."""
        with tempfile.TemporaryDirectory() as d:
            p = Path(d) / "x.spv"
            p.write_bytes(spv)
            r = subprocess.run([sdk.spirv_val(), "--target-env", "vulkan1.3", str(p)], capture_output=True, text=True,
                               check=False)  # fmt: skip
            return "" if r.returncode == 0 else (r.stderr or r.stdout).strip() or f"spirv-val exit {r.returncode}"
