"""One NVN2 shader as the game stores it: the 0xd8-byte control section and the code, the key the runtime gives it, the
stage, and the shader's own constants (bank 1).

Why: one definition of the container for the translator, the extraction tool, the census and the runtime's dump
reader (`tools/survey/shader_census.py`, `tools/gfx/shader_stats.py` import these functions), so the key a translated
shader is filed under is exactly the key the runtime looks up (runtime/gfx/nvn/nvn_shader.c `code_length`).

Control section fields (measured on the 686 shaders a run dumped, 2026-12-07; NVN1's layout, which mkw-recomp checked
on another NVN2 game): +0x00 magic 0x98761234; +0x38 the instruction bytes (program header included); +0x3c the bytes
of the shader's own constants (c1, 0 in most); +0x40 where they start in the code area; +0x44 the code area's size
(instructions, padding, c1); +0x56 the stage (u16). Compute: +0x58 the workgroup size x, y, z and +0x64 the shared
memory bytes (mkw-recomp `compute_shape`; all 44 compute shaders of the run hold a size there: 32x1x1 39 times,
16x16x1 4, 32x32x1 once).
"""

from __future__ import annotations

import hashlib
import struct
from dataclasses import dataclass, field

CONTROL_BYTES = 0xD8
CONTROL_MAGIC = 0x98761234
SPH_BYTES = 0x80
INSN_BYTES = 16
NOP_LOW16 = 0x7918
# control +0x56: the stage as NVN2 numbers it (docs/dev/reference/sm86-shaders.md#the-container)
STAGES = ("vertex", "fragment", "geometry", "tess_control", "tess_eval", "compute", "task", "mesh")
# the program header's type field (word 0 bits 10..13) for the graphics stages, as the control section names them
SPH_TYPES = {1: "vertex", 2: "tess_control", 3: "tess_eval", 4: "geometry", 5: "fragment"}


# doc: docs/dev/reference/sm86-shaders.md#the-key
def sph_stage(code: bytes) -> int:
    """The program header's type (0 vertex, 1 tess control, 2 tess eval, 3 geometry, 4 fragment), -1 when the code
    does not start with one. Mirrors runtime/gfx/nvn/nvn_shader.c sph_stage."""
    if len(code) < 4:
        return -1
    w = struct.unpack_from("<I", code)[0]
    if (w & 0x1F) not in (1, 2) or ((w >> 5) & 0x1F) != 4:
        return -1
    t = (w >> 10) & 0xF
    return t - 1 if 1 <= t <= 5 else -1


def code_length(code: bytes) -> int:
    """Where the game's padding starts in a stage's code: a zero 16-byte word, or the next program's header right after
    a NOP (runtime/gfx/nvn/nvn_shader.c code_length: the key's trim)."""
    size = len(code)
    first = SPH_BYTES if size >= SPH_BYTES and sph_stage(code) >= 0 else 0
    for at in range(first, size - 15, 16):
        if code[at:at + 16] == bytes(16):
            return at
        if at > first and struct.unpack_from("<H", code, at - 16)[0] == NOP_LOW16 and sph_stage(code[at:]) >= 0:
            return at
    return size


def shader_key(control: bytes, code: bytes) -> str:
    """The runtime's name for a shader: SHA-256 of the control section and the code cut at its padding."""
    return hashlib.sha256(control[:CONTROL_BYTES] + code[:code_length(code)]).hexdigest()


class ContainerError(Exception):
    """The bytes are not an NVN2 shader the translator can read; the message says which check failed."""


@dataclass
class Shader:
    """A shader ready to translate: its key, the control section, the trimmed code and its own constants (c1)."""

    key: str
    control: bytes
    code: bytes
    c1: bytes = b""
    problems: list[str] = field(default_factory=list)

    @property
    def stage(self) -> str:
        n = struct.unpack_from("<H", self.control, 0x56)[0]
        return STAGES[n] if n < len(STAGES) else f"stage{n}"

    @property
    def has_sph(self) -> bool:
        return self.stage not in ("compute",) and sph_stage(self.code) >= 0

    def word(self, offset: int) -> int:
        return struct.unpack_from("<I", self.control, offset)[0]

    @property
    def compute_shape(self) -> tuple[int, int, int, int]:
        """Workgroup size x, y, z (0 read as 1) and shared memory bytes of a compute shader."""
        x, y, z, smem = struct.unpack_from("<4I", self.control, 0x58)
        return x or 1, y or 1, z or 1, smem

    # doc: docs/dev/reference/sm86-translator.md#indexed-compute-textures
    @property
    def compute_textures(self) -> range:
        """Byte offsets of combined handles in the C0 layout populated by vk_exec_bind.c compute_bank."""
        if self.stage != "compute":
            return range(0)
        ub, sb, count, separate, samplers, images = self.control[0xB1:0xB7]
        push = (self.control[0xA9] * 4 + 15) & ~15
        start = 16 + push + (ub + sb) * 16
        end = start + count * 8
        total = struct.unpack_from("<H", self.control, 0xBA)[0]
        if count > 32 or end + 8 * (separate + samplers + images) != total:
            return range(0)
        return range(start, end, 8)


def from_area(control: bytes, area: bytes) -> Shader:
    """A shader from its control section and the whole code area the control section declares (instructions, padding,
    c1): the extraction's view. The runtime takes c1 the same way (runtime/gfx/nvn/nvn_shader.c own_constants)."""
    check_control(control)
    size = struct.unpack_from("<I", control, 0x44)[0]
    if len(area) < size:
        raise ContainerError(f"code area of {len(area)} bytes, the control section declares {size}")
    c1_size, c1_at = struct.unpack_from("<2I", control, 0x3C)
    c1 = area[c1_at:c1_at + c1_size] if c1_size and c1_at + c1_size <= size else b""
    code = area[:size]
    return Shader(shader_key(control, code), control[:CONTROL_BYTES], code[:code_length(code)], c1)


def from_dump(control: bytes, code: bytes, c1: bytes = b"") -> Shader:
    """A shader as a run dumped it (`<key>.ctl`, `<key>.code` already cut at the padding, `<key>.c1` when it has
    constants)."""
    check_control(control)
    return Shader(shader_key(control, code), control[:CONTROL_BYTES], code, c1)


def check_control(control: bytes) -> None:
    if len(control) < CONTROL_BYTES:
        raise ContainerError(f"control section of {len(control)} bytes, not {CONTROL_BYTES}")
    magic = struct.unpack_from("<I", control)[0]
    if magic != CONTROL_MAGIC:
        raise ContainerError(f"control section magic {magic:#x}, not {CONTROL_MAGIC:#x}")
