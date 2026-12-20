"""Finding NVN2 shaders in the game's bytes: the BNSH files' stage descriptors, each pairing a control section with its
code area, and the control sections no descriptor names.

Why here: the census (tools/survey/shader_census.py) and the extraction (tools/shaders/extract.py) must find exactly the
same shaders, so both call `records`. A BNSH (magic `BNSH\\0\\0\\0\\0`, 8-aligned) is walked as its tables say, every
pointer relative to the BNSH's start: the `grsc` block at +0x60, the variation count (u32) at +0x7c and the variation
table (u64) at +0x80; a variation is 0x40 bytes with its program's pointer at +0x10; a program holds 6 stage pointers
from +0x08 (vertex, hull, domain, geometry, pixel, compute), and NVN2 task and mesh ones at +0x40 / +0x48 (taken only
when they point at a control section of that stage); a stage descriptor holds the control section's pointer at +0x08,
the code area's at +0x10, the code area's length (u32) at +0x18 and the control section's (u32) at +0x1c. These are
facts read in nxnative's dm/gfx/tools/shader_split.py `bnsh_shaders` (no code taken).

Until 07/12/2026 the census searched instead for any three words that looked like a descriptor (a control section's
offset, then a code offset and a length equal to its +0x44): that also matched 98 places that are no descriptor, 75
of them code areas with no program header where they start (docs/dev/game/rendering.md#shaders).
"""

from __future__ import annotations

import struct

from .container import CONTROL_BYTES, CONTROL_MAGIC

MAGIC = struct.pack("<I", CONTROL_MAGIC)
BNSH_MAGIC = b"BNSH\0\0\0\0"
STAGE_POINTERS = 6  # vertex, hull, domain, geometry, pixel, compute
TASK_MESH = ((0x40, 6), (0x48, 7))  # program offset, control +0x56 stage


class BnshError(ValueError):
    """A BNSH whose tables point outside the buffer or at no control section; the message names where."""


def controls(blob: bytes) -> list[int]:
    """The offsets of the control sections in a buffer: the magic at an 8-aligned offset, room for 0xd8 bytes, a
    non-zero code size."""
    out, at = [], blob.find(MAGIC)
    while at >= 0:
        if at % 8 == 0 and at + CONTROL_BYTES <= len(blob) and struct.unpack_from("<I", blob, at + 0x44)[0]:
            out.append(at)
        at = blob.find(MAGIC, at + 4)
    return out


def _u(fmt: str, blob: bytes, at: int, what: str) -> tuple:
    if at < 0 or at + struct.calcsize(fmt) > len(blob):
        raise BnshError(f"{what} at {at:#x} is outside the buffer ({len(blob):#x} bytes)")
    return struct.unpack_from(fmt, blob, at)


def _descriptor(blob: bytes, base: int, sc: int, where: str) -> tuple[int, int, int]:
    pctl, pcode, ncode, nctl = _u("<QQII", blob, base + sc + 8, where)
    c, d = base + pctl, base + pcode
    if nctl < CONTROL_BYTES or blob[c:c + 4] != MAGIC or c + CONTROL_BYTES > len(blob):
        raise BnshError(f"{where}: no control section at {c:#x}")
    if d + ncode > len(blob) or ncode != struct.unpack_from("<I", blob, c + 0x44)[0]:
        raise BnshError(f"{where}: code area {d:#x}+{ncode:#x} does not match its control section")
    return c, d, ncode


Stage = tuple[int, int, int]  # control offset, code area offset and length


def bnsh_programs(blob: bytes, base: int) -> list[list[Stage]]:
    """Keep each program's stages together. Flattening first loses the exact vertex and fragment pairs."""
    where = f"BNSH at {base:#x}"
    if blob[base + 0x60:base + 0x64] != b"grsc":
        raise BnshError(f"{where} has no grsc block at +0x60")
    nvar, pvar = _u("<IQ", blob, base + 0x7C, f"{where} variation table")
    out = []
    for v in range(nvar):
        (prog,) = _u("<Q", blob, base + pvar + 0x40 * v + 0x10, f"{where} variation {v}")
        if not prog:
            continue
        stages = []
        for s in range(STAGE_POINTERS):
            (sc,) = _u("<Q", blob, base + prog + 8 + 8 * s, f"{where} variation {v} program")
            if sc:
                stages.append(_descriptor(blob, base, sc, f"{where} variation {v} stage {s}"))
        for off, stage in TASK_MESH:  # an older program ends before these: only a task / mesh control section counts
            sc = struct.unpack_from("<Q", blob, base + prog + off)[0] if base + prog + off + 8 <= len(blob) else 0
            if not sc or base + sc + 0x20 > len(blob):
                continue
            pctl = struct.unpack_from("<Q", blob, base + sc + 8)[0]
            c = base + pctl
            if blob[c:c + 4] == MAGIC and c + CONTROL_BYTES <= len(blob) and blob[c + 0x56] == stage:
                stages.append(_descriptor(blob, base, sc, f"{where} variation {v} stage {stage}"))
        if stages:
            out.append(stages)
    return out


def bnsh_records(blob: bytes, base: int) -> list[Stage]:
    """Every stage of the BNSH, repeated when another variation shares it."""
    return [stage for stages in bnsh_programs(blob, base) for stage in stages]


def programs(blob: bytes) -> list[tuple[int, list[Stage]]]:
    """All variations in the buffer, each with its BNSH base for the enclosing archive's attribute dictionary."""
    out = []
    base = blob.find(BNSH_MAGIC)
    while base >= 0:
        if base % 8 == 0:
            out.extend((base, stages) for stages in bnsh_programs(blob, base))
        base = blob.find(BNSH_MAGIC, base + 8)
    return out


def records(blob: bytes) -> tuple[list[Stage], list[int]]:
    """The descriptors of every BNSH and the control sections no descriptor names."""
    out = [stage for _, stages in programs(blob) for stage in stages]
    named = {c for c, _, _ in out}
    return out, [c for c in controls(blob) if c not in named]
