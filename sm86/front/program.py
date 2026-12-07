"""One SM86 program as the translator sees it: its program header (SPH) and its decoded instructions.

Why: the GLSL back end reads instructions by field name and the header by meaning, never by bit position; this is the
one place both are read. Graphics stages start with a 0x80-byte SPH (Maxwell's layout, kept by Ampere); compute code
is bare. Decoding stops at the first word that decodes to no single class: the code area's data (c1) and padding are
never executed.

SPH fields (Ryujinx `ShaderHeader.cs`, MIT, facts): word 0 type, version, stage (bits 10..13), pixel kill (bit 15),
store (bit 16), passthrough geometry (bit 24); word 1 local memory bytes (bits 0..23) and per-patch attribute count
(bits 24..31); word 2 the geometry invocations (threads per input primitive, bits 24..31); word 3 the geometry output
topology (bits 24..27); word 4 the most vertices a geometry stage emits (bits 0..11); fragment input map, 2 bits per
component of each of 32 attributes, words 6..13; fragment output targets, 4 enable bits per target, word 18; sample
mask (bit 0) and depth (bit 1) word 19. Vertex, tessellation and geometry stages: the output map, one bit per
attribute word from 0x40 on, words 13..17 (mkw-recomp's mesh outputs: bit 12 is the position at 0x70, bit 16 generic
0 at 0x80).

Ported from mkw-recomp 6de36c19 `sm86/translate/frontend/program.py` (MIT); THIRD_PARTY_NOTICES.md. Changed here: the
decode cache belongs to one `ProgramDecoder`, the header reads the geometry and tessellation fields too, and an
instruction's fields come from the decoder's own map.
"""

from __future__ import annotations

import struct
from dataclasses import dataclass

from sm86.decode.decoder import Decoded, ItemValue, decode
from sm86.decode.spec import EncodingSpec

from .container import SPH_BYTES, SPH_TYPES, Shader

# doc: docs/dev/reference/sm86-translator.md#the-program-header
GS_TOPOLOGY = {1: "points", 6: "line_strip", 7: "triangle_strip"}


@dataclass(frozen=True)
class Sph:
    stage: str
    words: tuple[int, ...]

    @property
    def omap_targets(self) -> int:
        """Fragment: 4 bits (RGBA) per render target, 8 targets."""
        return self.words[18]

    @property
    def omap_sample_mask(self) -> bool:
        return bool(self.words[19] & 1)

    @property
    def omap_depth(self) -> bool:
        return bool(self.words[19] >> 1 & 1)

    @property
    def kills(self) -> bool:
        return bool(self.words[0] >> 15 & 1)

    @property
    def local_memory_bytes(self) -> int:
        return self.words[1] & 0xFFFFFF

    @property
    def patch_attributes(self) -> int:
        return self.words[1] >> 24

    @property
    def gs_passthrough(self) -> bool:
        return bool(self.words[0] >> 24 & 1)

    @property
    def gs_invocations(self) -> int:
        return (self.words[2] >> 24) or 1

    @property
    def gs_topology(self) -> str | None:
        return GS_TOPOLOGY.get((self.words[3] >> 24) & 0xF)

    @property
    def gs_max_vertices(self) -> int:
        return self.words[4] & 0xFFF

    def imap_mode(self, attr: int, comp: int) -> int:
        """Fragment: generic input attr (0..31) component comp: 0 unused, 1 constant (flat), 2 perspective, 3 linear."""
        bit = (attr * 4 + comp) * 2
        return self.words[6 + bit // 32] >> (bit % 32) & 3

    def omap_word(self, addr: int) -> bool:
        """Vertex, tessellation, geometry: whether the attribute word at byte `addr` (0x40 and up) is written."""
        bit = (addr - 0x40) // 4
        return 0 <= bit < 160 and bool(self.words[13 + bit // 32] >> (bit % 32) & 1)


@dataclass
class Insn:
    pc: int
    word: int
    d: Decoded

    @property
    def f(self) -> dict[str, ItemValue]:
        return self.d.fields

    @property
    def op(self) -> str:
        return self.d.mnemonic or ""

    @property
    def cls(self) -> str:
        return self.d.cls.name if self.d.cls else ""

    def v(self, name: str, default: int | None = None) -> int:
        iv = self.d.fields.get(name)
        if iv is None:
            if default is None:
                raise KeyError(f"{self.cls}: no field {name}")
            return default
        return iv.value if iv.value is not None else 0

    def sv(self, name: str) -> int:
        """A field as a signed integer of its encoded width (branch offsets, address offsets)."""
        iv = self.d.fields[name]
        width, v = iv.width, iv.value or 0
        return v - (1 << width) if width and v >> (width - 1) & 1 else v

    def sym(self, name: str) -> str:
        iv = self.d.fields.get(name)
        return iv.symbols[0] if iv is not None and iv.symbols else ""

    def has(self, name: str) -> bool:
        return name in self.d.fields


CACHE_WORDS = 20_000  # per process: mkw-recomp ran out of 6.7 GB with 200,000 words in each of 16 workers


class ProgramDecoder:
    """Decodes programs with one specification, keeping recent words' decodes (variants share most of their words)."""

    def __init__(self, spec: EncodingSpec) -> None:
        self.spec = spec
        self.cache: dict[int, Decoded] = {}

    def header(self, shader: Shader) -> Sph | None:
        if not shader.has_sph:
            return None
        words = struct.unpack_from("<32I", shader.code)
        return Sph(SPH_TYPES.get((words[0] >> 10) & 0xF, shader.stage), words)

    def program(self, shader: Shader) -> tuple[Sph | None, list[Insn], Decoded | None]:
        """(header, instructions, the decode of a word inside the instructions that decodes to no single class or
        None).
        The instructions end where control +0x38 says (header included) or where the code was cut, whichever is first:
        the bytes after them (padding, c1) are data."""
        sph = self.header(shader)
        end = min(len(shader.code), shader.word(0x38) or len(shader.code))
        code = shader.code[SPH_BYTES:end] if sph else shader.code[:end]
        out: list[Insn] = []
        for pc in range(0, len(code) - 15, 16):
            word = int.from_bytes(code[pc:pc + 16], "little")
            d = self.cache.get(word)
            if d is None:
                d = decode(self.spec, word)
                if len(self.cache) >= CACHE_WORDS:
                    self.cache.clear()
                self.cache[word] = d
            if d.cls is None:
                return sph, out, d
            out.append(Insn(pc, word, d))
        return sph, out, None
