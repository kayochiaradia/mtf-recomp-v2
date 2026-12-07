"""Helpers of the SM86 tests: the project's own encoding table (sm86/table/, the model every tool decodes with),
instruction words built from field names through it, shaders built from those words, control sections and BNSH files
holding them; and the encoding specification when this machine has one (decision 0010: never in the repository), for
the tests of its reader. Every word is synthetic: no game shader is read or kept by a test. Used by the tests only.
"""

from __future__ import annotations

import struct
from functools import cache

from sm86.decode import locate
from sm86.decode.spec import EncodingSpec, InstructionClass
from sm86.decode.table import OwnTable
from sm86.front.bnsh import BNSH_MAGIC
from sm86.front.container import CONTROL_BYTES, CONTROL_MAGIC, SPH_BYTES, STAGES, Shader, from_dump

NO_SPEC = (
    "no SM86 encoding specification on this machine (decision 0010; sm86/decode/locate.py says how to point at one): "
    "these tests check the specification's reader on a real one; every other SM86 test runs on the project's own table"
)
# Fields left out of encode(): unpredicated, and the predicate operands true
DEFAULTS = {"Pg": 7, "UPg": 7, "Pp": 7, "Pu": 7, "Pv": 7, "Pq": 7, "Pr": 7, "UPp": 7, "UPu": 7}
SPH_STAGE = {"vertex": 1, "tess_control": 2, "tess_eval": 3, "geometry": 4, "fragment": 5}


@cache
def table() -> OwnTable:
    """The project's own table: the model the tests build words with (by its class names) and decode them with."""
    return OwnTable()


@cache
def spec() -> EncodingSpec | None:
    """The developer's specification when this machine has one (locate.find), else None: only the tests of its reader
    need it, and they skip without it."""
    path = locate.find()
    return EncodingSpec(path) if path is not None else None


def cls_named(s: EncodingSpec, name: str) -> InstructionClass:
    return next(c for c in s.classes if c.name == name)


def _value(s: EncodingSpec, item, given) -> int:
    if isinstance(given, str):
        return int(s.enum_tables[item.format_type]["values"][given])
    return int(given)


def encode(s: EncodingSpec, name: str, **fields) -> int:
    """A word of class `name`: constants from the class, the given fields (an int, an enum name, or for a pair-form
    call a tuple), DEFAULTS, else the smallest value the field allows (0 when it allows any). Field names with
    characters Python keywords cannot hold are passed as a dict: encode(s, n, **{"Ra@negate": 1})."""
    cls = cls_named(s, name)
    word = 0
    for item in cls.items:
        if item.kind == "constant":
            values = [int(item.value)] * len(item.slots)
        elif item.name in fields:
            given = fields[item.name]
            values = list(given) if isinstance(given, tuple) else [_value(s, item, given)]
        elif item.name in DEFAULTS:
            values = [DEFAULTS[item.name]]
        else:
            values = [min(item.allowed) if item.allowed else 0] * len(item.slots)
        for slot, v in zip(item.slots, values, strict=False):
            word = slot.deposit(word, v)
    unknown = set(fields) - {i.name for i in cls.items}
    if unknown:
        raise KeyError(f"{name} has no field {sorted(unknown)}")
    return word


def sph(stage: str, **words: int) -> list[int]:
    """A program header: type (1 = VTG, 2 = pixel), version 4, the stage; words given as w<n>=value are ORed in."""
    w = [0] * 32
    w[0] = (2 if stage == "fragment" else 1) | (4 << 5) | (SPH_STAGE[stage] << 10)
    for k, v in words.items():
        w[int(k[1:])] |= v
    return w


def control(code_size: int, stage: int = 1, c1: tuple[int, int] = (0, 0), insn_bytes: int = 0) -> bytes:
    """A control section: magic, instruction bytes (+0x38), c1 size and offset (+0x3c), code area size (+0x44),
    the stage number (+0x56)."""
    c = bytearray(CONTROL_BYTES)
    struct.pack_into("<I", c, 0, CONTROL_MAGIC)
    struct.pack_into("<I", c, 0x38, insn_bytes or code_size)
    struct.pack_into("<2I", c, 0x3C, *c1)
    struct.pack_into("<I", c, 0x44, code_size)
    struct.pack_into("<H", c, 0x56, stage)
    return bytes(c)


def bnsh_file(stages: list[tuple[bytes, bytes]]) -> bytes:
    """A BNSH with one variation whose program points at the given (control, code area) per stage slot."""
    out = bytearray(0x200)
    out[0:8] = BNSH_MAGIC
    out[0x60:0x64] = b"grsc"
    struct.pack_into("<IQ", out, 0x7C, 1, 0x100)  # one variation at +0x100
    struct.pack_into("<Q", out, 0x110, 0x140)  # its program at +0x140
    for k, (ctl, area) in enumerate(stages):
        sc = len(out)
        out += bytes(0x20)
        c = len(out)
        out += ctl
        d = len(out)
        out += area + bytes(-len(area) % 8)
        struct.pack_into("<QQII", out, sc + 8, c, d, len(area), len(ctl))
        struct.pack_into("<Q", out, 0x140 + 8 + 8 * k, sc)
    return bytes(out)


def shader(stage: str, insns: list[int], header: list[int] | None = None, shape=(1, 1, 1, 0),
           c1: bytes = b"") -> Shader:
    """A shader of these instruction words: the control section (magic, instruction bytes at +0x38, code size at
    +0x44, stage at +0x56, compute shape at +0x58) and the code (the header for a graphics stage, then the words)."""
    body = b"".join(w.to_bytes(16, "little") for w in insns)
    code = (struct.pack("<32I", *(header or sph(stage))) if stage != "compute" else b"") + body
    ctl = bytearray(control(len(code), STAGES.index(stage)))
    if stage == "compute":
        struct.pack_into("<4I", ctl, 0x58, *shape)
    assert stage == "compute" or len(code) >= SPH_BYTES
    return from_dump(bytes(ctl), code, c1)
