"""Differential test of the translator's register instructions: random words of each class through sm86/glsl, their
GLSL compiled as C++ by the clang of tools/cpu/toolchain.py and run on random registers, against a model of the
instruction in Python written from NVIDIA's PTX description and Mesa's NAK (MIT), not from the translator.

Why: the validator accepts a wrong expression as readily as a right one. Every register and predicate is compared, so
a result in the wrong place shows too (ULOP3 wrote its uniform predicate to a plain one until 2026-12-31). The C++
traps on a conversion or a shift GLSL leaves undefined. What the model leaves out: docs/dev/reference/
sm86-translator.md#the-expression-test.
"""

from __future__ import annotations

import math
import random
import re
import struct
import subprocess
import sys
import tempfile
import unittest
from fractions import Fraction
from pathlib import Path

import _sm86
from _load import load

from sm86.front.program import ProgramDecoder
from sm86.glsl.builder import Builder
from sm86.glsl.common import LOP3_FN, PRMT_FN, U64_FN

toolchain = load("tools/cpu/toolchain.py", "toolchain")

M = 0xFFFFFFFF
WORDS, STATES = 30, 16  # words per class, register states per word
REGS = 10  # r0..r9 and ur0..ur9, then p0..p6 and up0..up6

PRELUDE = (
    """#include <cstdint>
#include <cstdio>
#include <cstring>
typedef uint32_t uint;
struct uvec2 { uint x, y; uvec2(uint a) : x(a), y(a) {} uvec2(uint a, uint b) : x(a), y(b) {} };
static float uintBitsToFloat(uint v) { float f; memcpy(&f, &v, 4); return f; }
static uint floatBitsToUint(float f) { uint v; memcpy(&v, &f, 4); return v; }
static float abs(float x) { return __builtin_fabsf(x); }
static float fma(float a, float b, float c) { return __builtin_fmaf(a, b, c); }
static float roundEven(float x) { return __builtin_roundevenf(x); }
static float floor(float x) { return __builtin_floorf(x); }
static float ceil(float x) { return __builtin_ceilf(x); }
static float trunc(float x) { return __builtin_truncf(x); }
static float nmin(float a, float b) { return a != a ? b : b != b ? a : a < b ? a : b; }
static float nmax(float a, float b) { return a != a ? b : b != b ? a : a > b ? a : b; }
static float nclamp(float x, float lo, float hi) { return nmin(nmax(x, lo), hi); }
static uint min(uint a, uint b) { return a < b ? a : b; }
static uint max(uint a, uint b) { return a > b ? a : b; }
static int min(int a, int b) { return a < b ? a : b; }
static int max(int a, int b) { return a > b ? a : b; }
static uint uaddCarry(uint a, uint b, uint &c) { uint s = a + b; c = s < a; return s; }
static int findMSB(uint v) { return v ? 31 - __builtin_clz(v) : -1; }
static int findMSB(int v) { return findMSB(uint(v < 0 ? ~v : v)); }
static uint bitfieldExtract(uint v, int o, int n) { return n ? v << (32 - o - n) >> (32 - n) : 0u; }
static int bitfieldExtract(int v, int o, int n) { return n ? int(uint(v) << (32 - o - n)) >> (32 - n) : 0; }
"""
    + LOP3_FN + "\n" + PRMT_FN + "\n" + U64_FN + "\n"
)  # fmt: skip

MAIN = """
int main(int argc, char **argv) {
    FILE *in = fopen(argv[1], "rb"), *out = fopen(argv[2], "wb");
    for (auto &one : cases) for (int s = 0; s < %d; s++) {
        uint w[34]; bool b[14];
        if (fread(w, 4, 34, in) != 34) return 2;
        for (int k = 0; k < 14; k++) b[k] = w[20 + k];
        fprintf(stderr, "%%d\\n", int(&one - cases)), fflush(stderr);
        one(w, w + 10, b, b + 7);
        for (int k = 0; k < 14; k++) w[20 + k] = b[k];
        fwrite(w, 4, 34, out);
    }
    return fclose(out);
}
"""


# ---- numbers
def f32(w: int) -> float:
    return struct.unpack("<f", struct.pack("<I", w))[0]


def bits(x: float) -> int:
    """x rounded to the nearest float (ties to even), as its word."""
    try:
        return struct.unpack("<I", struct.pack("<f", x))[0]
    except OverflowError:
        return 0x7F800000 if x > 0 else 0xFF800000


def s32(w: int) -> int:
    return w - (1 << 32) if w >> 31 else w


def fused(a: float, b: float, c: float) -> int:
    """a * b + c with one rounding."""
    near = a * b + c
    if not math.isfinite(near) or near == 0:
        return bits(near)
    exact, got = Fraction(a) * Fraction(b) + Fraction(c), bits(near)
    if got & 0x7FFFFFFF >= 0x7F800000:
        return got
    around = [w for w in (got - 1, got, got + 1) if w & 0x7FFFFFFF < 0x7F800000 and w >= 0]
    return min(around, key=lambda w: (abs(Fraction(f32(w)) - exact), w & 1))


ROUND = {
    "RN": lambda x: math.copysign(round(x), x), "RM": math.floor, "RP": math.ceil, "RZ": math.trunc,
}  # fmt: skip


def rounded(x: float, mode: str) -> float:
    return math.copysign(ROUND[mode](x), x) if math.isfinite(x) else x


def compare(op: str, a, b) -> bool:
    nan = a != a or b != b
    if op == "NE":
        return not nan and a != b
    if op.endswith("U"):
        return nan or compare(op[:-1], a, b)
    return {"LT": a < b, "EQ": a == b, "LE": a <= b, "GT": a > b, "GE": a >= b}[op]


def combine(op: str, a: bool, b: bool) -> bool:
    return {"AND": a and b, "OR": a or b, "XOR": a != b}[op.lstrip("P") if op != "PXOR" else "XOR"]


class Machine:
    """One instruction's view of a register state: operands by slot letter, results into `after`. A uniform
    instruction (its destination or predicates are U...) reads and writes the uniform registers and predicates."""

    def __init__(self, insn, state: list[int]) -> None:
        self.i, self.before, self.after = insn, state, list(state)
        self.u = "U" if any(insn.has(k) for k in ("URd", "UPu", "UPp")) and not insn.has("Pp") else ""

    def sym(self, name: str) -> str:
        return self.i.sym(name)

    def raw(self, slot: str) -> int:
        i = self.i
        if i.has(f"R{slot}"):
            return 0 if i.v(f"R{slot}") == 255 else self.before[i.v(f"R{slot}")]
        if i.has(f"UR{slot}"):
            return 0 if i.v(f"UR{slot}") == 63 else self.before[REGS + i.v(f"UR{slot}")]
        return i.v(f"S{slot}") & M

    def flag(self, slot: str, name: str) -> int:
        return next(self.i.v(f"{k}{slot}@{name}", 0) for k in ("R", "UR", "S") if self.i.has(f"{k}{slot}"))

    def int(self, slot: str) -> int:
        w = self.raw(slot)
        return ~w & M if self.flag(slot, "invert") else -w & M if self.flag(slot, "negate") else w

    def flt(self, slot: str, flush: bool = False) -> float:
        w = self.raw(slot)
        w = w & 0x7FFFFFFF if self.flag(slot, "absolute") else w
        x = f32(w ^ (0x80000000 if self.flag(slot, "negate") else 0))
        return 0.0 if flush and abs(x) < 2.0**-126 else x

    def pred(self, name: str) -> bool:
        k = name if self.i.has(name) else f"U{name}"
        n = self.i.v(k)
        value = n == 7 or bool(self.before[2 * REGS + (7 if k[0] == "U" else 0) + n])
        return value != bool(self.i.v(f"{k}@not"))

    def put(self, w: int) -> None:
        u = self.i.has("URd")
        n = self.i.v("URd" if u else "Rd")
        if n != (63 if u else 255):
            self.after[(REGS if u else 0) + n] = w & M

    def putf(self, w: int) -> None:
        x = f32(w)
        self.put(bits(min(max(x, 0.0), 1.0) if x == x else 0.0) if self.sym("sat") == "SAT" else w)

    def setp(self, name: str, value: bool) -> None:
        n = self.i.v(f"{self.u}{name}")
        if n != 7:
            self.after[2 * REGS + (7 if self.u else 0) + n] = int(value)


# ---- the model: one function per instruction
def iadd3(m: Machine) -> None:
    total = m.int("a") + m.int("b") + m.int("c")
    if m.sym("X") == "X":
        total += m.pred("Pp") + m.pred("Pq")
    m.put(total)
    m.setp("Pu", total >> 32 & 1), m.setp("Pv", total >> 33 & 1)


def imad(m: Machine) -> None:
    m.put(m.raw("a") * m.raw("b") + m.int("c") + (m.pred("Pp") if m.sym("X") == "X" else 0))


def lea(m: Machine) -> None:
    a, b, s = m.int("a"), m.int("b"), m.i.v("scaleU5")
    if m.sym("hilo") == "HI":
        m.put(((m.raw("c") << 32 | a) << s >> 32) + b)
        return
    total = (a << s & M) + b
    m.put(total), m.setp("Pu", total >> 32)


def table3(lut: int, a: int, b: int, c: int) -> int:
    return lut >> (a << 2 | b << 1 | c) & 1


def lop3(m: Machine) -> None:
    a, b, c = (m.raw(k) for k in "abc")
    r = sum(table3(m.i.v("imm8"), a >> k & 1, b >> k & 1, c >> k & 1) << k for k in range(32))
    m.put(r), m.setp("Pu", combine(m.sym("pop"), r != 0, m.pred("Pp")))


def plop3(m: Machine) -> None:
    p = [m.pred(k) for k in ("Pp", "Pq", "Pr")]
    m.setp("Pu", table3(m.i.v("uimm8"), *p)), m.setp("Pv", table3(m.i.v("vimm8"), *p))


def shf(m: Machine) -> None:
    wide, signed = m.sym("fmt")[1:] == "64", m.sym("fmt")[0] == "S"
    size, n, v = 64 if wide else 32, m.raw("b"), m.raw("c") << 32 | m.raw("a")
    n = min(n, size) if m.sym("cw") == "C" else n % size
    if m.sym("dir") == "L":
        v <<= n
    else:
        v = (v - (1 << 64) if signed and v >> 63 else v) >> n
    m.put(v >> 32 if m.sym("hilo") == "HI" else v)


def sel(m: Machine) -> None:
    m.put(m.raw("a") if m.pred("Pp") else m.raw("b"))


def iabs(m: Machine) -> None:
    m.put(abs(s32(m.raw("b"))))


def imnmx(m: Machine) -> None:
    key = s32 if m.sym("fmt") == "S32" else int
    m.put((min if m.pred("Pp") else max)(m.raw("a"), m.raw("b"), key=key))


def prmt(m: Machine) -> None:
    pool, r = m.raw("a") | m.raw("c") << 32, 0
    for k in range(4):
        n = m.raw("b") >> 4 * k & 15
        byte = pool >> 8 * (n & 7) & 0xFF
        r |= (0xFF * (byte >> 7) if n & 8 else byte) << 8 * k
    m.put(r)


def flo(m: Machine) -> None:
    v = m.int("b")
    if m.sym("fmt") == "S32" and v >> 31:
        v = ~v & M
    top = v.bit_length() - 1
    m.put(M if top < 0 else 31 - top if m.sym("sh") == "SH" else top)


def isetp(m: Machine) -> None:
    a, b = m.raw("a"), m.raw("b")
    if m.sym("fmt") == "S32":
        a, b = s32(a), s32(b)
    c = m.pred("Pr") if m.sym("ex") == "EX" and a == b else compare(m.sym("icmp"), a, b)
    m.setp("Pu", combine(m.sym("bop"), c, m.pred("Pp"))), m.setp("Pv", combine(m.sym("bop"), not c, m.pred("Pp")))


def fcompare(m: Machine) -> bool:
    ftz = m.sym("ftz") == "FTZ"
    return compare(m.sym("fcomp"), m.flt("a", ftz), m.flt("b", ftz))


def fsetp(m: Machine) -> None:
    c = fcompare(m)
    m.setp("Pu", combine(m.sym("bop"), c, m.pred("Pp"))), m.setp("Pv", combine(m.sym("bop"), not c, m.pred("Pp")))


def fset(m: Machine) -> None:
    m.put(0x3F800000 if combine(m.sym("bop"), fcompare(m), m.pred("Pp")) else 0)


def fmnmx(m: Machine) -> None:
    v = [x for x in (m.flt("a"), m.flt("b")) if x == x]
    m.put(bits((min if m.pred("Pp") else max)(v)) if v else 0x7FC00000)


def fadd(m: Machine) -> None:
    m.putf(bits(m.flt("a") + m.flt("c")))


def fmul(m: Machine) -> None:
    scale = m.sym("scale")
    k = float(scale[1:]) if scale[:1] in ("D", "M") else 1.0
    m.putf(bits(f32(bits(m.flt("a") * m.flt("b"))) * (1 / k if scale[:1] == "D" else k)))


def ffma(m: Machine) -> None:
    m.putf(fused(m.flt("a"), m.flt("b"), m.flt("c")))


def fsel(m: Machine) -> None:
    m.put(bits(m.flt("a") if m.pred("Pp") else m.flt("b")))


def f2i(m: Machine) -> None:
    x, fmt = rounded(m.flt("b"), m.sym("rnd")), m.sym("dstfmt")
    n = int(fmt[1:])
    lo, hi = (-(1 << n - 1), (1 << n - 1) - 1) if fmt[0] == "S" else (0, (1 << n) - 1)
    m.put(0 if x != x else lo if x <= lo else hi if x >= hi else int(x))


def i2f(m: Machine) -> None:
    fmt = m.sym("srcfmt")
    n, at = int(fmt[1:]), int((m.sym("bsel") or "B0")[1:])
    v = m.raw("b") >> (8 * at if n < 32 else 0) & (1 << n) - 1
    m.putf(bits(v - (1 << n) if fmt[0] == "S" and v >> n - 1 else v))


def frnd(m: Machine) -> None:
    m.putf(bits(rounded(m.flt("b"), m.sym("rnd"))))


def p2r(m: Machine) -> None:
    first = 2 * REGS + (7 if m.i.has("URd") else 0)
    mask, now = m.i.v("Sb") & 0xFF, sum(m.before[first + k] << k for k in range(7))
    m.put(now & mask | m.raw("a") & ~mask)


def r2p(m: Machine) -> None:
    for k in range(7):
        if m.i.v("Sb") >> k & 1:
            m.after[2 * REGS + k] = m.raw("a") >> 8 * int(m.sym("a_bsel")[1:]) + k & 1


ICMPS = ("LT", "EQ", "LE", "GT", "NE", "GE")
FCMPS = (*ICMPS, "LTU", "EQU", "LEU", "GTU", "NEU", "GEU")
INTS = ("U8", "U16", "U32", "S8", "S16", "S32")
ARITH = {"rnd": ("RN",), "ftz": (0,), "fmz": (0,)}  # what the translator leaves to the host GPU
# Class name without its operand form -> the model, and the values its fields are drawn from (else every one).
MODEL = {
    "iadd3": (iadd3, {}), "iadd3_x": (iadd3, {}), "uiadd3": (iadd3, {}), "uiadd3_x": (iadd3, {}),
    "imad": (imad, {"Pu": (7,)}), "imad_x": (imad, {"Pu": (7,)}), "uimad": (imad, {"UPu": (7,)}),
    "lea": (lea, {}), "ulea": (lea, {}), "lop3": (lop3, {}), "ulop3": (lop3, {}),
    "plop3": (plop3, {}), "uplop3": (plop3, {}), "shf": (shf, {}), "ushf": (shf, {}), "sel": (sel, {}),
    "usel": (sel, {}), "iabs": (iabs, {}), "imnmx": (imnmx, {}), "prmt": (prmt, {"pmode": ("IDX",)}),
    "flo": (flo, {"Pu": (7,)}), "isetp": (isetp, {"icmp": ICMPS}), "uisetp": (isetp, {"icmp": ICMPS}),
    "fsetp": (fsetp, {"fcomp": FCMPS}), "fset": (fset, {"fcomp": FCMPS}), "fmnmx": (fmnmx, ARITH),
    "fadd": (fadd, ARITH), "fmul": (fmul, ARITH), "ffma": (ffma, ARITH), "fsel": (fsel, {}),
    "f2i": (f2i, {"dstfmt": INTS, "srcfmt": ("F32",), "ftz": (0,), "ntz": (0,)}),
    "i2f": (i2f, {"srcfmt": INTS, "dstfmt": ("F32",), "rnd": ("RN",)}),
    "i2fp": (i2f, {"srcfmt": ("U32", "S32"), "dstfmt": ("F32",), "rnd": ("RN",)}),
    "frnd": (frnd, {"dstfmt": ("F32",), "fmt": ("F32",), "ftz": (0,)}),
    "p2r": (p2r, {"insert": (0,)}), "up2ur": (p2r, {"insert": (0,)}), "r2p": (r2p, {}),
}  # fmt: skip
HOUSEKEEPING = {"Pg", "Pg@not", "UPg", "UPg@not", "stall", "yield", "wr_sb", "rd_sb", "wait_sb", "reuse", "carry0"}
SPECIAL = (0, 1, 2, 31, 32, 33, 63, 64, 0x7F, 0x80, 0xFF, 0x7FFF, 0x8000, 0xFFFF, 0x7FFFFFFF, 0x80000000, M,
           0x3F800000, 0xBF800000, 0x3F000000, 0x3FC00000, 0x40200000, 0x7F800000, 0xFF800000, 0x7FC00000, 0x00000001,
           0x007FFFFF, 0x4EFFFFFF, 0x4F000000, 0x4F800000, 0xCF000000, 0xCF000001, 0x42FE0000, 0x43000000)  # fmt: skip


def number(rng: random.Random) -> int:
    kind = rng.randrange(3)
    return rng.choice(SPECIAL) if kind == 0 else rng.getrandbits(32) if kind == 1 else bits(rng.uniform(-300, 300))


def draw(rng: random.Random, cls, fixed: dict) -> int:
    """A word of cls with random operands and modifiers."""
    fields = {}
    for item in cls.items:
        name = item.name
        if item.kind == "constant" or name in HOUSEKEEPING or name in fields:
            continue
        width = sum(slot.width for slot in item.slots)
        if name in fixed:
            fields[name] = rng.choice(fixed[name])
        elif item.allowed:
            fields[name] = rng.choice(sorted(item.allowed))
        elif re.fullmatch(r"U?R[abcd]", name):
            fields[name] = rng.choice((*range(REGS), 63 if name[0] == "U" else 255))
        elif re.fullmatch(r"U?P[pqruv]", name):
            fields[name] = rng.randrange(8)
        elif width >= 32:
            fields[name] = number(rng)
        else:
            fields[name] = rng.getrandbits(width)
    if cls.name.startswith("i2f_") and fields["srcfmt"] in ("U16", "S16"):
        fields["bsel"] = 0
    if fields.get("hilo") == 1 and "scaleU5" in fields:  # LEA.HI has no carry out
        fields["UPu" if "UPu" in fields else "Pu"] = 7
    return _sm86.encode(_sm86.table(), cls.name, **fields)


def as_cpp(glsl: str) -> str:
    """A statement of the translation as C++: the registers as array elements, the literals as floats."""
    glsl = re.sub(r"\b(up|ur|p|r)(\d)\b", r"\1[\2]", glsl)
    return re.sub(r"(?<![\w.])(\d+\.\d+(?:e-?\d+)?)", r"\1f", glsl)


def same(cls: str, either_zero: bool, got: int, want: int) -> bool:
    if got == want:
        return True
    if cls[0] != "f" or cls in ("flo", "f2i"):
        return False
    x, y = f32(got), f32(want)
    return (x != x and y != y) or (either_zero and x == y == 0)


@unittest.skipUnless(toolchain.find_clang(), toolchain.NO_CLANG)
class ExpressionTests(unittest.TestCase):
    def test_every_modelled_instruction_against_its_model(self) -> None:
        rng, table = random.Random(20261231), _sm86.table()
        classes = [c for c in table.classes if c.name.split("__")[0] in MODEL and "C" not in c.name.split("__")[-1]]
        self.assertEqual({c.name.split("__")[0] for c in classes}, set(MODEL))
        cases, body = [], []
        for cls in classes:
            model, fixed = MODEL[cls.name.split("__")[0]]
            for _ in range(WORDS):
                word = draw(rng, cls, fixed)
                shader = _sm86.shader("compute", [word, _sm86.encode(table, "exit")])
                insn = ProgramDecoder(table).program(shader)[1][0]
                self.assertEqual((insn.word, insn.cls), (word, cls.name))
                glsl = Builder(None, "compute").insn(insn)
                states = [[number(rng) for _ in range(2 * REGS)] + [rng.randrange(2) for _ in range(14)]
                          for _ in range(STATES)]  # fmt: skip
                cases.append((insn, model, glsl, states))
                body.append(f"static void c{len(body)}(uint *r, uint *ur, bool *p, bool *up) {{ {as_cpp(glsl)} }}")
        table_of = "static void (*const cases[])(uint *, uint *, bool *, bool *) = {" + ", ".join(
            f"c{k}" for k in range(len(cases))) + "};"  # fmt: skip
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            exe, src = d / ("expr.exe" if sys.platform == "win32" else "expr"), d / "expr.cpp"
            src.write_text("\n".join((PRELUDE, *body, table_of, MAIN % STATES)), encoding="utf-8")
            (d / "in").write_bytes(b"".join(struct.pack("<34I", *s) for _, _, _, states in cases for s in states))
            r = subprocess.run(
                [toolchain.find_clang(), "-x", "c++", "-std=c++17", "-O0", "-w", toolchain.MARCH, "-ffp-contract=off",
                 "-fno-exceptions", "-fno-rtti", "-fsanitize=float-cast-overflow,shift-exponent",
                 "-fsanitize-trap=all", str(src), "-o", str(exe)],
                capture_output=True, text=True, check=False)  # fmt: skip
            self.assertEqual(r.returncode, 0, r.stderr[-4000:])
            r = subprocess.run([str(exe), str(d / "in"), str(d / "out")], capture_output=True, text=True, check=False)
            if r.returncode:
                last = int(r.stderr.split()[-1])
                self.fail(f"{cases[last][0].cls}: a result GLSL leaves undefined, or a stop: {cases[last][2]}")
            out = struct.iter_unpack("<34I", (d / "out").read_bytes())
        wrong: dict[str, str] = {}
        for insn, model, glsl, states in cases:
            for state in states:
                got, m = next(out), Machine(insn, state)
                model(m)
                # the minimum of the two zeros, or .SAT of -0, is either of them
                zeros = insn.op == "FMNMX" or insn.sym("sat") == "SAT"
                bad = [k for k in range(34) if not same(insn.cls, zeros, got[k], m.after[k])]
                if bad and insn.cls not in wrong:
                    name = lambda k: f"{('r', 'ur')[k // REGS]}{k % REGS}" if k < 20 else (  # noqa: E731
                        f"{('p', 'up')[(k - 20) // 7]}{(k - 20) % 7}")  # fmt: skip
                    wrong[insn.cls] = (f"{insn.word:#034x} {glsl}\n    before " + " ".join(
                        f"{name(k)}={v:x}" for k, v in enumerate(state)) + "".join(
                        f"\n    {name(k)}: {got[k]:#x}, the model {m.after[k]:#x}" for k in bad))  # fmt: skip
        self.assertEqual(wrong, {}, "\n".join(f"{k}: {v}" for k, v in wrong.items()))


if __name__ == "__main__":
    unittest.main()
