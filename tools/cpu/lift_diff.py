"""Differential test of the generated C against Unicorn (QEMU's AArch64, CPU model "max"), one table row per class.

Why: the lifter must give each instruction the console's result. This runs random cases of each class twice, as the
C that recomp/gen.py writes (the whole pipeline: lifter, function-local flags and registers, spills at the return)
and in Unicorn, from the same registers, flags, FPCR, vector registers and memory, and compares every general
register, SP, every vector register and the memory window. Flags are compared through `cset` of all 14 conditions
and `mrs nzcv` appended to the flag-setting cases (a function's flags are not published at its return, as AAPCS64
allows). FPSR is not compared: runtime/cpu/simd.h does not model its cumulative bits (a known gap, see the report).

Where Unicorn is not the reference, the row says so and uses the Arm ARM pseudocode: the MTE tag instructions
(Unicorn's "max" has no MTE: STG raises an exception there). Pointer authentication: Unicorn's keys are disabled, so
PAC*/AUT*/XPAC* leave registers unchanged there, which is what the lifter does on purpose (pointers are never signed
on the host); the cases use canonical pointers, the only kind the game holds.

Usage: uv run python tools/cpu/lift_diff.py [--n 40] [--seed 1] [--classes lse,cas,...] [--keep DIR]
                                           [--variant avx2|noavx2] [--code-opts NAME=0|1,...]
  --n is the number of cases per class. Prints the cases per class and every mismatch (case words, register or byte
  that differs). --variant compiles the C for that CPU variant (docs/dev/reference/build.md#cpu-variants): noavx2
  is x86-64-v2, where clang calls fma/fmaf and runtime/cpu/fma.c supplies them; its results must be bit-identical
  to the reference too. --code-opts changes code options of the compile from their defaults, as the game's build
  takes them (docs/dev/reference/build.md#code-options). Exit status 1 on any mismatch, 2 without clang or Unicorn.
"""

from __future__ import annotations

import argparse
import ctypes
import random
import struct
import subprocess
import sys
import tempfile
from dataclasses import dataclass, field
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
for sub in ('recomp', 'tools/cpu'):
    sys.path.insert(0, str(ROOT / sub))

import gen  # noqa: E402
from insn_class import classify  # noqa: E402
from lifter import Lifter, Unsupported  # noqa: E402
from module import Module  # noqa: E402
from toolchain import FMA_C, NO_CLANG, RUNTIME_INCLUDE, VARIANTS, code_opts, find_clang, opt_defines, opt_flags  # noqa: E402,E501

MEM = 0x10000          # bytes of guest memory, the same on both sides, at the same address
CODE = 0x100000        # where the case words sit (guest address of the synthetic module)
RET = 0xD65F03C0
SPECIAL = (0, 1, 0x7F, 0x80, 0xFFFF, 0x80000000, 0xFFFFFFFF, 1 << 63, (1 << 64) - 1, (1 << 63) - 1)
FP_SPECIAL = (0x7FC00000, 0x7F800001, 0xFF800000, 0x00000001, 0x80000000, 0x3F800000, 0x7F7FFFFF, 0x00800000,
              0x7FF8000000000000, 0x7FF0000000000001, 0x0000000000000001, 0x8000000000000000, 0x3FF0000000000000)


@dataclass
class Case:
    cls: str
    words: list[int]
    base: int | None = None     # register that holds the memory address (None: no memory operand)
    align: int = 1
    ret: int = RET              # the word that ends the case (RETAA / RETAB cases end with those)
    canonical: bool = False     # registers hold canonical pointers (below 2^39), as the game's do
    reference: object = None    # fn(case, regs, mem, off) -> (regs, mem) when Unicorn is not the reference
    entry: int = 0              # guest address, set when the module is built


# ------------------------------------------------------------------------------------------------ case generators

def distinct(rng, n, lo=0, hi=31):
    out = []
    while len(out) < n:
        r = rng.randrange(lo, hi)
        if r not in out:
            out.append(r)
    return out


def with_flags(words):
    """The flag-setting words, then cset of each condition into x10..x23 (csinc xd, xzr, xzr, cond) and
    mrs x24, nzcv: what the flags were, both as conditions and packed."""
    return [*words, *(0x9A9F07E0 | c << 12 | (10 + c) for c in range(14)), 0xD53B4218]


# doc: docs/dev/reference/lifter.md#differential-test
def signed_minmax_reference(case, regs, mem, off):
    """LDSMAX/LDSMIN of a byte, halfword or word (Arm ARM, LDSMAX: the comparison is signed at the access size;
    Rt gets the old value zero-extended). Unicorn 2.1.4 compares these sizes unsigned: measured, LDSMAXB with
    memory 0x80 and Rs 1 leaves 0x80 there (the 64-bit form is right)."""
    w = case.words[0]
    size, rs, opc, rt = w >> 30, w >> 16 & 31, w >> 12 & 7, w & 31
    n = 1 << size
    bits = 8 * n
    old = int.from_bytes(mem[off:off + n], 'little')
    def sx(v):
        return v - (1 << bits) if v >> (bits - 1) & 1 else v
    b = regs[rs] & ((1 << bits) - 1)
    new = max(sx(old), sx(b)) if opc == 4 else min(sx(old), sx(b))
    regs, mem = list(regs), bytearray(mem)
    mem[off:off + n] = (new & ((1 << bits) - 1)).to_bytes(n, 'little')
    if rt != 31:
        regs[rt] = old
    return regs, bytes(mem)


def lse(rng):
    size, a, r, o3 = rng.randrange(4), rng.randrange(2), rng.randrange(2), rng.randrange(2)
    opc = 0 if o3 else rng.randrange(8)
    rn, rs, rt = distinct(rng, 3, 0, 10)
    if rng.random() < 0.2 and not o3:
        rt = 31          # ST<op>: the alias without a result
    w = size << 30 | 0b111000 << 24 | a << 23 | r << 22 | 1 << 21 | rs << 16 | o3 << 15 | opc << 12 | rn << 5 | rt
    ref = signed_minmax_reference if not o3 and opc in (4, 5) and size < 3 else None
    return Case('swp' if o3 else 'lse atomic', [w], rn, 1 << size, reference=ref)


def ldapr(rng):
    size = rng.randrange(4)
    rn, rt = distinct(rng, 2, 0, 10)
    return Case('ldapr', [size << 30 | 0x38BFC000 | rn << 5 | rt], rn, 1 << size)


def cas(rng):
    size, l_, o0 = rng.randrange(4), rng.randrange(2), rng.randrange(2)
    rn, rs, rt = distinct(rng, 3, 0, 10)
    return Case('cas', [size << 30 | 0x08A07C00 | l_ << 22 | rs << 16 | o0 << 15 | rn << 5 | rt], rn, 1 << size)


def casp(rng):
    sz, l_, o0 = rng.randrange(2), rng.randrange(2), rng.randrange(2)
    while True:
        rn, rs, rt = rng.randrange(0, 12), rng.randrange(0, 12, 2), rng.randrange(0, 12, 2)
        if len({rn, rs, rs + 1, rt, rt + 1}) == 5:
            break
    w = sz << 30 | 0x08207C00 | l_ << 22 | rs << 16 | o0 << 15 | rn << 5 | rt
    return Case('casp', [w], rn, 16 if sz else 8)


def ordered(rng):
    """LDAR/STLR of every size (one thread: the value; the order is in the C11 mapping, tests/test_lifter.py)."""
    size, load = rng.randrange(4), rng.randrange(2)
    rn, rt = distinct(rng, 2, 0, 10)
    base = 0x08DFFC00 if load else 0x089FFC00
    return Case('ldar' if load else 'stlr', [size << 30 | base | rn << 5 | rt], rn, 1 << size)


def exclusive(rng):
    """LDXR/LDAXR, an add, STXR/STLXR to the same address: one thread, so the store succeeds on both."""
    size, acq, rel = rng.randrange(4), rng.randrange(2), rng.randrange(2)
    rn, rt, rs = distinct(rng, 3, 0, 10)
    ld = size << 30 | (0x085FFC00 if acq else 0x085F7C00) | rn << 5 | rt
    add = (0x91000400 if size == 3 else 0x11000400) | rt << 5 | rt
    st = size << 30 | (0x0800FC00 if rel else 0x08007C00) | rs << 16 | rn << 5 | rt
    return Case('exclusive', [ld, add, st], rn, 1 << size)


def exclusive_pair(rng):
    """LDXP/LDAXP, an add, STXP/STLXP: two W registers (one 64-bit access) or two X registers (128-bit)."""
    sz, acq, rel = rng.randrange(2), rng.randrange(2), rng.randrange(2)
    rn, rt, rt2, rs = distinct(rng, 4, 0, 10)
    ld = (0xC87F0000 if sz else 0x887F0000) | acq << 15 | rt2 << 10 | rn << 5 | rt
    add = (0x91000400 if sz else 0x11000400) | rt << 5 | rt
    st = (0xC8200000 if sz else 0x88200000) | rs << 16 | rel << 15 | rt2 << 10 | rn << 5 | rt
    return Case('exclusive pair', [ld, add, st], rn, 16 if sz else 8)


def rcpc2(rng):
    """LDAPUR*/STLUR* (ARMv8.4): every size and sign, a signed unscaled offset."""
    size = rng.randrange(4)
    opc = rng.choice([0, 1] + ([2] if size < 3 else []) + ([3] if size < 2 else []))
    rn, rt = distinct(rng, 2, 0, 10)
    imm = (rng.randrange(-32, 32) << size) & 0x1FF     # aligned: an ordered access must be (no FEAT_LSE2 assumed)
    return Case('ldapur/stlur (rcpc2)', [size << 30 | 0x19000000 | opc << 22 | imm << 12 | rn << 5 | rt], rn,
                1 << size)


PAC_DATA = (0xDAC10000, 0xDAC10400, 0xDAC10800, 0xDAC10C00, 0xDAC11000, 0xDAC11400, 0xDAC11800, 0xDAC11C00)
PAC_Z = (0xDAC123E0, 0xDAC127E0, 0xDAC12BE0, 0xDAC12FE0, 0xDAC133E0, 0xDAC137E0, 0xDAC13BE0, 0xDAC13FE0,
         0xDAC143E0, 0xDAC147E0)
PAC_HINT = (0xD503233F, 0xD503237F, 0xD50323BF, 0xD50323FF, 0xD503231F, 0xD503235F, 0xD503239F, 0xD50323DF,
            0xD503211F, 0xD503215F, 0xD503219F, 0xD50321DF, 0xD50320FF)


def pac(rng):
    """Sign and authenticate (PAC*/AUT* register and hint forms), XPAC*, ending with RET, RETAA or RETAB."""
    words = []
    for _ in range(rng.randrange(1, 4)):
        k = rng.randrange(3)
        if k == 0:
            rd, rn = rng.randrange(31), rng.randrange(32)
            words.append(rng.choice(PAC_DATA) | rn << 5 | rd)
        elif k == 1:
            words.append(rng.choice(PAC_Z) | rng.randrange(31))
        else:
            words.append(rng.choice(PAC_HINT))
    return Case('pac', words, ret=rng.choice((RET, 0xD65F0BFF, 0xD65F0FFF)), canonical=True)


# doc: docs/dev/reference/lifter.md#memory-tagging-mte
def mte_reference(case, regs, mem, off):
    """STG/STZG/ST2G/STZ2G/LDG on a CPU without tag checking (Arm ARM: the tag stores write only the allocation tag;
    the Z forms also zero the granules; LDG inserts the address's tag, 0 here, into bits 56-59)."""
    w = case.words[0]
    opc, imm, mode, rn, rt = w >> 22 & 3, ((w >> 12 & 0x1FF) ^ 0x100) - 0x100, w >> 10 & 3, w >> 5 & 31, w & 31
    regs, mem = list(regs), bytearray(mem)
    base = regs[rn] if rn != 31 else regs[31]
    if mode == 0:   # LDG
        regs[rt] &= ~(0xF << 56) & ((1 << 64) - 1)
        return regs, bytes(mem)
    ea = (base + (0 if mode == 1 else imm * 16)) & ((1 << 64) - 1)
    zero = {1: 16, 3: 32}.get(opc, 0)
    if zero:
        o = (ea & ~15) - (base - off)
        mem[o:o + zero] = bytes(zero)
    if mode in (1, 3):
        regs[rn] = (base + imm * 16) & ((1 << 64) - 1)
    return regs, bytes(mem)


def mte(rng):
    opc, mode = rng.randrange(4), rng.choice((1, 2, 3))
    if rng.random() < 0.2:
        opc, mode = 1, 0    # LDG
    rn, rt = distinct(rng, 2, 0, 10)
    imm = rng.randrange(-4, 4) & 0x1FF
    w = 0xD9200000 | opc << 22 | imm << 12 | mode << 10 | rn << 5 | rt
    return Case('mte tag', [w], rn, 64, reference=mte_reference)


def barrier(rng):
    return Case('barrier', [rng.choice((0xD5033BBF, 0xD50339BF, 0xD5033ABF, 0xD5033FBF, 0xD503399F, 0xD5033F9F,
                                        0xD5033FDF, 0xD503305F))])


# Flag-setting forms: (word with the register fields zero, uses Rm, reads the carry or the flags).
FLAG_OPS = (
    0x31000000, 0x71000000, 0xB1000000, 0xF1000000,            # ADDS/SUBS imm (32, 64): imm12 random below
    0x2B000000, 0x6B000000, 0xAB000000, 0xEB000000,            # ADDS/SUBS shifted register
    0x6A000000, 0xEA000000, 0x6A200000, 0xEA200000,            # ANDS, BICS
    0x3A000000, 0xBA000000, 0x7A000000, 0xFA000000,            # ADCS, SBCS
    0x7A400000, 0xFA400000, 0x3A400000, 0xBA400000,            # CCMP, CCMN (register)
    0x7A400800, 0xFA400800, 0x3A400800, 0xBA400800,            # CCMP, CCMN (immediate)
    0x2B200000, 0xEB200000,                                    # ADDS/SUBS extended register
)


def flags(rng):
    op = rng.choice(FLAG_OPS)
    rd, rn, rm = rng.randrange(0, 10), rng.randrange(0, 10), rng.randrange(0, 10)
    if op & 0x1F000000 == 0x11000000:          # add/sub imm: Rn may be SP, imm12 and shift random
        w = op | rng.randrange(2) << 22 | rng.randrange(4096) << 10 | rng.choice((rn, 31)) << 5 | rng.choice((rd, 31))
    elif op & 0x1FE00000 == 0x1A400000:        # conditional compare: cond, nzcv
        w = op | rm << 16 | rng.randrange(14) << 12 | rn << 5 | rng.randrange(16)
    elif op & 0x1FE00000 == 0x0B200000:        # extended register: option, shift 0-4
        w = op | rm << 16 | rng.randrange(8) << 13 | rng.randrange(5) << 10 | rn << 5 | rd
    elif op & 0x1F000000 in (0x0A000000, 0x0B000000):   # shifted register: shift type (not ROR for add/sub), amount
        sh = rng.randrange(4 if op & 0x1F000000 == 0x0A000000 else 3)
        amt = rng.randrange(64 if op >> 31 else 32)
        w = op | sh << 22 | rm << 16 | amt << 10 | rn << 5 | rd
    else:                                       # ADCS / SBCS
        w = op | rm << 16 | rn << 5 | rd
    return Case('flags', with_flags([w]))


# FP / AdvSIMD / crypto / CRC32 and integer data processing: standard encodings of the forms the game uses (the
# census of tools/cpu/lift_coverage.py), with Rd and Rn random, and Rm too where bits 16-20 are a register.
SIMD_RM = (
    0x1E202800, 0x1E602800, 0x1E203800, 0x1E200800, 0x1E201800, 0x1E604800, 0x1E205800, 0x1E206800, 0x1E607800,
    0x1E208800, 0x4E20D400, 0x6E20DC00, 0x4E20CC00, 0x4EA0CC00, 0x6E20FC00, 0x4E20F400, 0x4EA0F400, 0x4E20C400,
    0x4EA0C400, 0x6E20D400, 0x6EA0D400, 0x4E20E400, 0x6E20E400, 0x6EA0E400, 0x4E20FC00, 0x4EA0FC00, 0x4EA08400,
    0x6EA08400, 0x4EA09C00, 0x4EA09400, 0x4EA0BC00, 0x6EA08C00, 0x4EA03400, 0x6EA03400, 0x4EA08C00, 0x4E201C00,
    0x4EA01C00, 0x6E201C00, 0x4E601C00, 0x6E601C00, 0x6EA01C00, 0x6EE01C00, 0x4E803800, 0x4E807800, 0x4E801800,
    0x4E805800, 0x4E802800, 0x4E806800, 0x4E000000, 0x4EA00C00, 0x6EA00C00, 0x4EA02C00, 0x4EA0B400, 0x6EA0B400,
    0x0EA0C000, 0x2EA0C000, 0x0EA08000, 0x4EA00400, 0x6EA00400, 0x4EA04400, 0x6EA04400, 0x4EA06400, 0x6EA06C00,
    0x0E20E000, 0x0EE0E000, 0x6E002000, 0x5E000000, 0x5E001000, 0x5E002000, 0x5E003000, 0x5E004000, 0x5E005000,
    0x5E006000, 0x1F000000, 0x1F008000, 0x1F200000, 0x1F208000, 0x1F400000, 0x1E200400, 0x1E200C00, 0x1E202000,
    0x1E602010, 0x0E60B400, 0x6F80D000,
)
SIMD_RD_RN = (
    0x1E21C000, 0x1E20C000, 0x1E214000, 0x1E22C000, 0x1E624000, 0x1E244000, 0x1E24C000, 0x1E254000, 0x1E25C000,
    0x1E264000, 0x1E274000, 0x1E27C000, 0x1E380000, 0x9E780000, 0x1E390000, 0x1E220000, 0x1E230000, 0x9E620000,
    0x1E240000, 0x1E300000, 0x1E280000, 0x9E660000, 0x9E670000, 0x4EA1D800, 0x6EA1D800, 0x4EA1B800, 0x4E21D800,
    0x4E219800, 0x0E217800, 0x0E216800, 0x6EA1F800, 0x6EA0F800, 0x4EA0F800, 0x4EB1B800, 0x6EB0A800, 0x4E040C00,
    0x4E040400, 0x0E043C00, 0x4E041C00, 0x4F000400, 0x2F046400, 0x4F205400, 0x4F3F0400, 0x2F3F0400, 0x0F20A400,
    0x2F08A400, 0x0E212800, 0x0E614800, 0x2E214800, 0x2E212800, 0x4EA02800, 0x6EB03800, 0x4E205800, 0x4EA00800,
    0x6E200800, 0x4E201800, 0x4EA0B800, 0x6EA0B800, 0x0F108C00, 0x0F109C00, 0x4F287400, 0x4F392400, 0x4F323400,
    0x6F375400, 0x4E284800, 0x4E285800, 0x4E286800, 0x4E287800, 0x5E280800, 0x5E281800, 0x5E282800, 0x0E31B800,
    0x2E303800, 0x4E61B800, 0x1E201000, 0x0F02F400, 0x1E60C000, 0x1E61C000, 0x1E634000, 0x1E22C000, 0x1EE24000,
)
INT_RM = (
    0x1B000000, 0x1B008000, 0x9B000000, 0x9B200000, 0x9BA00000, 0x9B218000, 0x9BA08000, 0x9B407C00, 0x9BC07C00,
    0x1AC00800, 0x1AC00C00, 0x9AC00800, 0x9AC00C00, 0x1AC02000, 0x1AC02400, 0x1AC02800, 0x1AC02C00, 0x9AC02C00,
    0x93C00000, 0x13800000, 0x9A800000, 0x9A800400, 0xDA800000, 0xDA800400, 0x1A000000, 0x5A000000, 0xBA000000,
    0x8A000000, 0xAA200000, 0xCA400000, 0x8B200000, 0x8B204000, 0xCB20E000, 0x1AC04000, 0x1AC04400, 0x1AC04800,
    0x9AC04C00, 0x1AC05000, 0x1AC05400, 0x1AC05800, 0x9AC05C00, 0x0A000000, 0x4A2002E0, 0x2A200000,
)
INT_RD_RN = (
    0x5AC00000, 0x5AC00400, 0x5AC00800, 0xDAC00C00, 0xDAC00800, 0x5AC01000, 0x5AC01400, 0xDAC01000, 0xDAC01400,
    0xDAC00000, 0x33081C00, 0x33000000, 0x13000000, 0x53010400, 0x53101C00, 0x13113C00, 0x93407C00, 0x13001C00,
    0x13017C00, 0x92401C00, 0x320003E0, 0xF2A00000, 0xD2800000, 0x92800000, 0x72A00000, 0x11000000, 0x91400000,
    0x51000000, 0xD1000000, 0x10000000, 0x90000000,
)


def templated(cls, rm_forms, rdrn_forms):
    def make(rng):
        if rng.random() < len(rm_forms) / (len(rm_forms) + len(rdrn_forms)):
            w = rng.choice(rm_forms) & ~0x1F03FF | rng.randrange(32) << 16
        else:
            w = rng.choice(rdrn_forms) & ~0x3FF
        w |= rng.randrange(32) << 5 | rng.randrange(32)
        if w >> 24 & 0x1F == 0x1F:                 # FMADD family: Ra too
            w = w & ~(0x1F << 10) | rng.randrange(32) << 10
        fccmp, fcsel = w & 0x5F200C00 == 0x1E200400, w & 0x5F200C00 == 0x1E200C00
        if fccmp or fcsel or w & 0x1FE00000 in (0x1A400000, 0x1A800000):    # a random condition, AL and NV too
            w = w & ~(0xF << 12) | rng.randrange(16) << 12
        sets_flags = fccmp or w & 0x5F203C00 == 0x1E202000          # FCCMP(E), FCMP(E)
        return Case(cls, with_flags([w]) if sets_flags else [w])
    return make


SIMD_MEM = (0x4C407800, 0x4C007800, 0x3DC00000, 0x3D800000, 0xAD400000, 0xAD000000, 0x4C408800, 0x4C008800,
            0x4D40C800, 0x0D408000, 0x0D008000, 0x4CDF7800, 0x4C9F7800, 0x3CC10C00, 0x3C810C00, 0xBD400000,
            0xFD400000, 0x6D400000)


def simd_mem(rng):
    """FP/SIMD loads and stores (single, pair, structures, post-index): the base register holds the address."""
    rn = rng.randrange(0, 10)
    w = rng.choice(SIMD_MEM) & ~0x3FF | rn << 5 | rng.randrange(28)
    if w & 0x3F000000 == 0x2D000000 or w & 0x3F000000 == 0x2C000000:   # pair: Rt2 random, distinct from Rt
        w = w & ~(0x1F << 10) | ((w & 31) + 1) << 10
    return Case('simd ld/st', [w], rn, 16)


# The table: one row per class (name, generator). A new class is a new row.
CLASSES = {
    'lse': lse, 'ldapr': ldapr, 'cas': cas, 'casp': casp, 'ordered': ordered, 'exclusive': exclusive,
    'exclusive-pair': exclusive_pair, 'rcpc2': rcpc2, 'pac': pac, 'mte': mte, 'barrier': barrier, 'flags': flags,
    'simd': templated('fp/simd', SIMD_RM, SIMD_RD_RN), 'simd-mem': simd_mem,
    'int': templated('integer', INT_RM, INT_RD_RN),
}


def draw(make, rng, tries=50):
    """A case of the generator make whose words the lifter accepts, and how many were redrawn: the templated
    generators can hit an unallocated encoding (a reserved field value), which the lifter rightly traps on and which
    has no result to compare."""
    lift = Lifter(CODE)
    for k in range(tries):
        case = make(rng)
        try:
            if all(lift.lift(w, CODE).kind != 'trap' for w in case.words):
                return case, k
        except Unsupported:
            pass
    raise RuntimeError(f'{make.__name__}: no encoding the lifter accepts in {tries} draws')


# ------------------------------------------------------------------------------------------------ building

class SyntheticExecutable:
    """The test words as an in-memory module (recomp/executable.py Executable): text only, no symbols."""

    kind, build_id, eh_start, syms, relocs, init, fini = 'nso', 'lift-diff', 0, [], [], 0, 0

    def __init__(self, words):
        self.image = bytearray(b''.join(struct.pack('<I', w) for w in words))
        pad = -len(self.image) % 0x1000
        self.image += bytes(pad)
        self.text = (0, len(self.image))
        self.rodata = self.data = (len(self.image), 0)
        self.size = len(self.image)


HARNESS = r'''
#include "cpu.h"
#if defined(_WIN32)
#define EXPORT __declspec(dllexport)
#else
#define EXPORT __attribute__((visibility("default")))
#endif
EXPORT _Alignas(4096) uint8_t lift_mem[%(mem)d];
volatile int g_fnprof;
uint8_t rt_patch_on[1];
EXPORT int lift_trapped;
void fnprof_hit(uint64_t a, uint64_t lr, uint64_t x0) { (void)a; (void)lr; (void)x0; }
void rt_dispatch(Cpu *c) { (void)c; lift_trapped = 1; }
void rt_svc(Cpu *c, uint32_t imm, uint64_t pc) { (void)c; (void)imm; (void)pc; lift_trapped = 2; }
void rt_udf(Cpu *c, uint64_t pc) { (void)c; (void)pc; __builtin_trap(); }
void rt_brk(Cpu *c, uint32_t imm, uint64_t pc) { (void)c; (void)imm; (void)pc; __builtin_trap(); }
void rt_spin_gate(Cpu *c, uint64_t head) { (void)c; (void)head; }
void rt_sj_owner(Cpu *c, GuestFn body, uint64_t lo, uint64_t hi) { (void)lo; (void)hi; body(c); }
uint64_t rt_ticks(void) { return 0; }

%(body)s

static void (*const cases[])(Cpu *) = { %(table)s };
EXPORT int lift_count(void) { return (int)(sizeof cases / sizeof cases[0]); }
EXPORT int lift_cpu_size(void) { return (int)sizeof(Cpu); }
// Runs case k on the Cpu with the host FP state the generated code expects (cpu.h rt_fpcr_sync), restored after.
EXPORT void lift_run(Cpu *c, int k) {
    unsigned old = __builtin_ia32_stmxcsr();
    rt_fpcr_sync(c);
    cases[k](c);
    __builtin_ia32_ldmxcsr(old);
}
'''


def build(cases, tmp: Path, clang: str, variant: str = 'avx2', opts: dict | None = None):
    """Lays the cases out as functions of a synthetic module, generates their C with recomp/gen.py's Emitter (the
    pipeline the game's code goes through) and compiles it into a shared library, with the code options opts
    (tools/cpu/toolchain.py; the defaults when None) as the game's build compiles it."""
    opts = code_opts() if opts is None else opts
    words, entries = [], []
    for c in cases:
        while len(words) % 4:          # 16-byte aligned starts
            words.append(0)
        c.entry = CODE + 4 * len(words)
        entries.append(c.entry)
        words += [*c.words, c.ret]
    mod = Module('liftdiff', SyntheticExecutable(words), CODE)
    em = gen.Emitter(mod, set(entries))
    body = []
    for c in cases:
        lines, _ = em.function(c.entry, c.entry + 4 * (len(c.words) + 1))
        body.append('\n'.join(lines))
    protos = ''.join(f'void {gen.fname(e)}(Cpu *c);\n' for e in entries)
    src = tmp / 'liftdiff.c'
    src.write_text(HARNESS % {'mem': MEM, 'body': protos + '\n\n'.join(body),
                              'table': ', '.join(gen.fname(e) for e in entries)}, encoding='utf-8')
    lib = tmp / ('liftdiff.dll' if sys.platform == 'win32' else 'liftdiff.so')
    cmd = [clang, '-std=gnu11', '-O1', '-fno-strict-aliasing', *opt_flags(opts, [clang]), *opt_defines(opts),
           VARIANTS[variant], '-shared', f'-I{RUNTIME_INCLUDE}', '-o', str(lib), str(src), str(FMA_C)]
    if sys.platform != 'win32':
        cmd.insert(1, '-fPIC')
    r = subprocess.run(cmd, capture_output=True, text=True, check=False)
    if r.returncode:
        raise RuntimeError(f'clang failed on the generated cases:\n{r.stderr[-4000:]}')
    return ctypes.CDLL(str(lib)), words


# ------------------------------------------------------------------------------------------------ running

@dataclass
class State:
    x: list[int]
    sp: int
    nzcv: int
    fpcr: int
    v: list[int]
    mem: bytes
    off: int = 0
    extra: dict = field(default_factory=dict)


def random_state(rng, case, mem_addr):
    x = [rng.getrandbits(64) for _ in range(31)]
    for k in range(31):
        if rng.random() < 0.3:
            x[k] = rng.choice(SPECIAL)
        if case.canonical:
            x[k] &= (1 << 39) - 1
    v = []
    for _ in range(32):
        lanes = rng.getrandbits(128)
        if rng.random() < 0.4:
            for lane in range(4):
                if rng.random() < 0.3:
                    val = rng.choice(FP_SPECIAL) & 0xFFFFFFFF
                    lanes = lanes & ~(0xFFFFFFFF << 32 * lane) | val << 32 * lane
        if rng.random() < 0.3:      # small floats: ordinary arithmetic paths
            lanes = sum(struct.unpack('<I', struct.pack('<f', rng.uniform(-100, 100)))[0] << 32 * k for k in range(4))
        v.append(lanes)
    mem = bytes(rng.getrandbits(8) for _ in range(MEM))
    align = max(case.align, 1)
    off = MEM // 2 + rng.randrange(-64, 64) * align
    if case.base is not None:
        x[case.base] = mem_addr + off
    fpcr = rng.choice((0, 0, 1 << 22, 2 << 22, 3 << 22, 1 << 24, 1 << 25, (1 << 24) | (1 << 25)))
    return State(x, mem_addr + MEM - 0x1000, rng.randrange(16) << 28, fpcr, v, mem, off)


class Reference:
    """Unicorn with the synthetic module mapped at CODE and the memory window at the host's address."""

    def __init__(self, words, mem_addr):
        import unicorn.arm64_const as uca
        from unicorn import UC_ARCH_ARM64, UC_MODE_ARM, Uc
        self.uca = uca
        self.uc = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
        self.uc.ctl_set_cpu_model(uca.UC_CPU_ARM64_MAX)
        size = (4 * len(words) + 0xFFF) & ~0xFFF
        self.uc.mem_map(CODE, size)
        self.uc.mem_write(CODE, b''.join(struct.pack('<I', w) for w in words))
        self.uc.mem_map(mem_addr, MEM)
        self.mem_addr = mem_addr
        self.X = [getattr(uca, f'UC_ARM64_REG_X{i}') for i in range(31)]
        self.Q = [getattr(uca, f'UC_ARM64_REG_Q{i}') for i in range(32)]

    def run(self, case, s: State):
        uca, uc = self.uca, self.uc
        uc.mem_write(self.mem_addr, s.mem)
        x = list(s.x)
        end = case.entry + 4 * len(case.words)
        if case.ret != RET:
            x[30] = end + 4      # RETAA / RETAB return there; emulation stops
            end += 4
        for i in range(31):
            uc.reg_write(self.X[i], x[i])
        uc.reg_write(uca.UC_ARM64_REG_SP, s.sp)
        uc.reg_write(uca.UC_ARM64_REG_NZCV, s.nzcv)
        uc.reg_write(uca.UC_ARM64_REG_FPCR, s.fpcr)
        uc.reg_write(uca.UC_ARM64_REG_FPSR, 0)
        for i in range(32):
            uc.reg_write(self.Q[i], s.v[i])
        uc.emu_start(case.entry, end if case.ret == RET else 0, count=0 if case.ret == RET else len(case.words) + 1)
        return ([uc.reg_read(self.X[i]) for i in range(31)], uc.reg_read(uca.UC_ARM64_REG_SP),
                [uc.reg_read(self.Q[i]) for i in range(32)], bytes(uc.mem_read(self.mem_addr, MEM)), x)


def run_c(lib, k, case, s: State, mem_addr):
    ctypes.memmove(mem_addr, s.mem, MEM)
    n = lib.lift_cpu_size() // 8
    cpu = (ctypes.c_uint64 * n)()
    x = list(s.x)
    if case.ret != RET:
        x[30] = case.entry + 4 * len(case.words) + 4
    for i in range(31):
        cpu[i] = x[i]
    cpu[32], cpu[34], cpu[40] = s.sp, s.nzcv, s.fpcr
    for i in range(32):
        cpu[64 + 2 * i], cpu[65 + 2 * i] = s.v[i] & ((1 << 64) - 1), s.v[i] >> 64
    lib.lift_trapped = 0
    lib.lift_run(ctypes.byref(cpu), k)
    return ([cpu[i] for i in range(31)], cpu[32], [cpu[64 + 2 * i] | cpu[65 + 2 * i] << 64 for i in range(32)],
            ctypes.string_at(mem_addr, MEM))


def compare(got, ref, off):
    (gx, gsp, gv, gm), (rx, rsp, rv, rm) = got, ref
    bad = [f'x{i} {gx[i]:#x} != {rx[i]:#x}' for i in range(31) if gx[i] != rx[i]]
    bad += [f'sp {gsp:#x} != {rsp:#x}'] if gsp != rsp else []
    bad += [f'v{i} {gv[i]:032x} != {rv[i]:032x}' for i in range(32) if gv[i] != rv[i]]
    if gm != rm:
        bad += [f'mem+{j - off:#x} {gm[j]:#04x} != {rm[j]:#04x}' for j in range(MEM) if gm[j] != rm[j]][:4]
    return bad


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('--n', type=int, default=40, help='cases per class')
    ap.add_argument('--seed', type=int, default=1)
    ap.add_argument('--classes', default=','.join(CLASSES), help=f'comma-separated, of: {", ".join(CLASSES)}')
    ap.add_argument('--keep', type=Path, help='keep the generated C and library in this folder')
    ap.add_argument('--show', type=int, default=20, help='mismatches printed at most')
    ap.add_argument('--variant', default='avx2', choices=list(VARIANTS))
    ap.add_argument('--code-opts', default='', metavar='NAME=0|1,...',
                    help='code options changed from their defaults (tools/cpu/toolchain.py CODE_OPTS)')
    args = ap.parse_args(argv)
    clang = find_clang()
    if not clang:
        print(f'lift_diff: {NO_CLANG}', file=sys.stderr)
        return 2
    try:
        import unicorn  # noqa: F401
    except ImportError:
        print('lift_diff: Unicorn is missing: uv sync --group dev (or uv run --with unicorn ...)', file=sys.stderr)
        return 2
    names = [c for c in args.classes.split(',') if c]
    unknown = [c for c in names if c not in CLASSES]
    if unknown:
        print(f'lift_diff: unknown classes {unknown}; known: {", ".join(CLASSES)}', file=sys.stderr)
        return 2
    rng = random.Random(args.seed)
    cases, redrawn = [], 0
    for name in names:
        for _ in range(args.n):
            case, r = draw(CLASSES[name], rng)
            cases.append(case)
            redrawn += r
    tmpdir = args.keep or Path(tempfile.mkdtemp(prefix='liftdiff-'))
    tmpdir.mkdir(parents=True, exist_ok=True)
    try:
        lib, words = build(cases, tmpdir, clang, args.variant, code_opts(args.code_opts))
    except RuntimeError as e:
        print(f'lift_diff: {e}', file=sys.stderr)
        return 1
    mem_addr = ctypes.addressof(ctypes.c_uint8.in_dll(lib, 'lift_mem'))
    ref = Reference(words, mem_addr)
    per, fails, shown = {}, {}, 0
    for k, case in enumerate(cases):
        s = random_state(rng, case, mem_addr)
        got = run_c(lib, k, case, s, mem_addr)
        if case.reference is not None:
            rx, rmem = case.reference(case, s.x + [s.sp], s.mem, s.off)
            want = (rx[:31], s.sp, s.v, rmem)
        else:
            try:
                rx, rsp, rv, rmem, _ = ref.run(case, s)
            except Exception as e:  # noqa: BLE001  (Unicorn raises UcError for an exception in the guest)
                rx, rsp, rv, rmem = None, None, None, None
                bad = [f'Unicorn: {e}']
            want = (rx, rsp, rv, rmem)
        bad = compare(got, want, s.off) if want[0] is not None else bad
        key = case.cls
        per[key] = per.get(key, 0) + 1
        if bad:
            fails[key] = fails.get(key, 0) + 1
            if shown < args.show:
                shown += 1
                ws = ' '.join(f'{w:08x}' for w in case.words) + (f' (ends {case.ret:08x})' if case.ret != RET else '')
                print(f'MISMATCH {key} [{ws}] {classify(case.words[0])}: {"; ".join(bad[:4])}')
    total, failed = sum(per.values()), sum(fails.values())
    print('cases: ' + ', '.join(f'{n} {c}' + (f' ({fails[n]} differ)' if n in fails else '')
                                for n, c in sorted(per.items())))
    print(f'{redrawn} drawn encodings were unallocated (the lifter traps on them) and were redrawn')
    print(f'{total - failed} of {total} agree with the reference ({args.variant}; Unicorn '
          f'{__import__("unicorn").__version__}; MTE and the B/H/W LDSMAX/LDSMIN against the Arm ARM pseudocode)')
    return 1 if failed else 0


if __name__ == '__main__':
    raise SystemExit(main())
