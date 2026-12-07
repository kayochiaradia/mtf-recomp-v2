"""The game's own evidence for the rows of the own SM86 table (sm86/table/) that no published encoder gives: every
number a row's `source` cites as "game: ... (evidence.py <check>)", measured again from the shaders with the own
table and no specification, each with the claim the row rests on and whether it holds.

Why: decision 0010's round-2 method. A row written from the game's words (which bits vary, their values, how they
co-vary with the neighbouring instructions' registers, predicates and targets) is only auditable if the measurement
can be rerun; this is that rerun. It reads the words the same way census.py does (after the SPH, up to the size the
header gives, every 16 bytes) and each program's own constants (bank 1) where the extraction kept them.

Usage: uv run python tools/sm86table/evidence.py [--shaders build/shaders-static] [--jobs 12]
Writes build/sm86-table/evidence-<folder>.json; exits 1 when a claim does not hold.
"""

from __future__ import annotations

import argparse
import json
import math
import os
import struct
import sys
import time
from collections import Counter
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from sm86.decode.decoder import Decoded, decode  # noqa: E402
from sm86.decode.table import OwnTable  # noqa: E402
from sm86.front.container import SPH_BYTES  # noqa: E402
from sm86.front.store import ShaderStore  # noqa: E402

OUT = ROOT / "build" / "sm86-table"
JOBS = 12  # the round-2 brief's limit: at most 12 worker processes
RZ, URZ, PT = 255, 63, 7
HALF = {"HADD2", "HFMA2", "HMUL2", "HSETP2", "HSET2", "HMNMX2"}
F32 = {"FADD", "FMUL", "FFMA", "FMNMX", "FSEL", "MUFU", "FRND", "I2F", "I2FP", "IPA", "FSWZADD", "F2F", "FSET"}
SETP_FROM = ("Pu", "Pv")
USETP_FROM = ("UPu", "UPv")
BRANCH_FAMILY = (0x941, 0x942, 0x944, 0x945, 0x947, 0x949, 0x94D, 0x950, 0x1958)

_T: OwnTable | None = None
_S: ShaderStore | None = None


def _init(shaders: str) -> None:
    global _T, _S
    _T, _S = OwnTable(), ShaderStore(shaders)


def op13(w: int) -> int:
    return (w & 0xFFF) | ((w >> 91) & 1) << 12


def bits(w: int, lo: int, hi: int) -> int:
    return w >> lo & ((1 << (hi - lo)) - 1)


class Prog:
    """One program: its words, their decodes with the own table, its stage and its bank-1 constants."""

    def __init__(self, key: str, stage: str, words: list[int], c1: bytes) -> None:
        assert _T is not None
        self.key, self.stage, self.w, self.c1 = key, stage, words, c1
        self.d: list[Decoded] = [decode(_T, x) for x in words]
        self.ops = [op13(x) for x in words]

    def v(self, k: int, name: str, default: int | None = None) -> int | None:
        f = self.d[k].fields.get(name) if self.d[k].cls is not None else None
        return f.value if f is not None else default

    def sym(self, k: int, name: str) -> str:
        f = self.d[k].fields.get(name) if self.d[k].cls is not None else None
        return f.symbols[0] if f is not None and f.symbols else ""

    def mn(self, k: int) -> str:
        return self.d[k].cls.mnemonic[-1] if self.d[k].cls is not None else f"?{self.ops[k]:#x}"

    def writes(self, k: int, reg: int, uniform: bool = False) -> bool:
        return self.v(k, "URd" if uniform else "Rd") == reg

    def reads(self, k: int, reg: int, uniform: bool = False) -> bool:
        names = ("URa", "URb", "URc") if uniform else ("Ra", "Rb", "Rc")
        return any(self.v(k, n) == reg for n in names)

    def last_writer(self, k: int, reg: int, uniform: bool = False) -> int | None:
        return next((j for j in range(k - 1, -1, -1) if self.writes(j, reg, uniform)), None)

    def first_use(self, k: int, reg: int, uniform: bool = False) -> tuple[str, int | None]:
        for j in range(k + 1, len(self.w)):
            if self.reads(j, reg, uniform):
                return "read", j
            if self.writes(j, reg, uniform):
                return "rewritten", j
        return "unused", None

    def preds_written(self, k: int, uniform: bool = False) -> set[int]:
        """The predicates instruction k writes: its Pu / Pv (UPu / UPv), or R2P's mask."""
        out = {self.v(k, n) for n in (USETP_FROM if uniform else SETP_FROM)} - {None, PT}
        if not uniform and self.ops[k] == 0x804:
            out |= {n for n in range(7) if bits(self.w[k], 32, 64) >> n & 1}
        return out  # type: ignore[return-value]

    def pred_written_before(self, k: int, p: int, uniform: bool = False) -> bool:
        return any(p in self.preds_written(j, uniform) for j in range(k))

    def targets(self) -> set[int]:
        """Indices a BRA, BSSY or CALL (offset at 34..82) names: where paths join."""
        out = set()
        for k, (w, o) in enumerate(zip(self.w, self.ops, strict=True)):
            if o in (0x947, 0x945, 0x944):
                off = bits(w, 34, 82)
                off -= (1 << 48) if off >> 47 else 0
                out.add(k + 1 + off // 4)
        return out


def imad(p: Prog, c: Counter) -> None:
    """imad-negation / imad-x: IMAD's (0x024) negation bits by operand, and .X's carry predicate."""
    neg = {  # form -> (B's negation bit, C's negation bit); A's is 72 in every form; None: an immediate there
        1: (63, 75),
        2: (75, None),
        3: (75, 63),
        4: (None, 75),
        5: (63, 75),
        6: (63, 75),
        7: (75, 63),
    }
    for k, w in enumerate(p.w):
        if w & 0x1FF != 0x024:
            continue
        form = w >> 9 & 7
        b_bit, c_bit = neg[form]
        c["imad-negation:words"] += 1
        c["imad-negation:A set"] += w >> 72 & 1
        c["imad-negation:B set"] += bool(b_bit and w >> b_bit & 1)
        c["imad-negation:C set"] += bool(c_bit and w >> c_bit & 1 and not w >> 74 & 1)
        if w >> 74 & 1:
            rd, cin = bits(w, 16, 24), bits(w, 87, 91)
            j = p.last_writer(k, rd - 1)
            pu = p.v(j, "Pu") if j is not None else None
            c["imad-x:words"] += 1
            c["imad-x:carry = Pu of the low half's writer"] += int(pu is not None and cin == pu)


def tex(p: Prog, c: Counter) -> None:
    """tex-f16 / tex-urc / surface."""
    for k, (w, o) in enumerate(zip(p.w, p.ops, strict=True)):
        if o == 0xB60:
            how, j = p.first_use(k, bits(w, 16, 24))
            if how == "read" and j is not None:
                half = p.mn(j) in HALF
                c[
                    f"tex-f16:bit 79 {'set' if w >> 79 & 1 else 'clear'}, first reader {'half' if half else 'other'}"
                ] += 1
        elif o == 0x1F60:
            j = next((j for j in range(k - 1, -1, -1) if p.writes(j, bits(w, 40, 46), True)), None)
            c["tex-urc:words"] += 1
            c["tex-urc:40..46 = URd of an earlier 0x1abb"] += int(j is not None and p.ops[j] == 0x1ABB)
        elif o == 0xB97:
            c["surface:0xb97 words"] += 1
            c["surface:0xb97 Rd read later"] += int(p.first_use(k, bits(w, 16, 24))[0] == "read")
            c[f"surface:0xb97 72..76 = {bits(w, 72, 76):#x}"] += 1
            c["surface:0xb97 handle word in bank 0"] += int(bits(w, 54, 59) == 0)
        elif o == 0xB9B:
            c["surface:0xb9b words"] += 1
            c["surface:0xb9b 16..24 zero"] += int(bits(w, 16, 24) == 0)
            c["surface:0xb9b handle word in bank 0"] += int(bits(w, 54, 59) == 0)
            c[f"surface:0xb9b 72..76 = {bits(w, 72, 76):#x}"] += 1
            j = p.last_writer(k, bits(w, 32, 40))
            c["surface:0xb9b Rb written by TEX"] += int(j is not None and p.ops[j] == 0xB60)


def exit_stub(p: Prog, c: Counter) -> None:
    """exit-stub: LEPC, MOV imm, 64-bit add, 0x357; at pc + imm: OUT type 0, 0x957, EXIT."""
    finals = [k for k, w in enumerate(p.w) if w & 0x1FF == 0x124 and bits(w, 78, 80) == 0]
    c["exit-stub:OUT type 0 words"] += len(finals)
    if p.stage == "geometry":
        c["exit-stub:geometry programs"] += 1
    lepc = [k for k, o in enumerate(p.ops) if o == 0x34E]
    if not lepc:
        return
    c["exit-stub:programs with LEPC"] += 1
    k = lepc[0]
    c["exit-stub:LEPC at pc 0"] += int(k == 0)
    rd = bits(p.w[k], 16, 24)
    mov = next((j for j in range(k + 1, min(len(p.w), k + 6)) if p.mn(j) == "MOV" and p.v(j, "Sb") is not None), None)
    add = next((j for j in range(k + 1, min(len(p.w), k + 6)) if p.mn(j) == "IADD3"), None)
    b357 = next((j for j in range(k + 1, min(len(p.w), k + 8)) if p.ops[j] == 0x357), None)
    if mov is None or add is None or b357 is None:
        c["exit-stub:pattern broken"] += 1
        return
    r, imm = p.v(mov, "Rd"), p.v(mov, "Sb")
    srcs = {p.v(add, n) for n in ("Ra", "Rb", "Rc")}
    hi = next((j for j in range(add + 1, b357) if p.writes(j, rd + 1)), None)
    c["exit-stub:add reads LEPC's Rd and the MOV's"] += int(rd in srcs and r in srcs and p.writes(add, rd))
    c[f"exit-stub:high half by {p.mn(hi) if hi is not None else 'none'}"] += 1
    c["exit-stub:0x357's 32..40 = LEPC's Rd"] += int(bits(p.w[b357], 32, 40) == rd)
    t = (16 * k + imm) // 16
    ok = 16 * k + imm == 16 * t and t + 2 < len(p.w) and t in finals
    ok = ok and p.ops[t + 1] == 0x957 and p.ops[t + 2] == 0x94D
    c["exit-stub:target is OUT type 0, 0x957, EXIT"] += int(ok)
    c["exit-stub:0x957 operand bits zero"] += sum(bits(p.w[j], 16, 92) == 0 for j, o in enumerate(p.ops) if o == 0x957)


def vote_u(p: Prog, c: Counter) -> None:
    for w, o in zip(p.w, p.ops, strict=True):
        if o == 0x886:
            c[f"voteu:81..84 = {bits(w, 81, 84)}"] += 1


def _f32_constant(v: int) -> bool:
    """A word that reads as an F32 constant: 0, or finite with a magnitude between 2^-64 and 2^64 (an integer below
    2^23 would be a denormal; the game's smallest FSEL immediate is -1e-12, 0xab8cbccc)."""
    f = struct.unpack("<f", struct.pack("<I", v))[0]
    return v & 0x7FFFFFFF == 0 or (math.isfinite(f) and 2.0**-64 <= abs(f) <= 2.0**64)


def fsel(p: Prog, c: Counter) -> None:
    for k, w in enumerate(p.w):
        if w & 0x1FF != 0x008 or w >> 91 & 1:
            continue
        form = w >> 9 & 7
        c[f"fsel:form {form}"] += 1
        c["fsel:words"] += 1
        c["fsel:abs bits 73 / 62 set"] += (w >> 73 & 1) | (w >> 62 & 1 if form in (1, 5) else 0)
        if form == 4:
            c["fsel:immediates"] += 1
            c["fsel:immediates that read as F32 constants"] += int(_f32_constant(bits(w, 32, 64)))
        pp = bits(w, 87, 90)
        if pp != PT:
            c["fsel:condition not PT"] += 1
            c["fsel:condition written before"] += int(p.pred_written_before(k, pp))
        j = p.last_writer(k, bits(w, 24, 32))
        c[f"fsel:A from {'F32 op' if j is not None and p.mn(j) in F32 else 'other'}"] += 1
        how, j = p.first_use(k, bits(w, 16, 24))
        if how == "read" and j is not None:
            c[f"fsel:Rd read by {'F32 op' if p.mn(j) in F32 else 'other'}"] += 1


def r2p_p2r(p: Prog, c: Counter) -> None:
    seen: dict[int, list[tuple[int, int]]] = {}
    for k, (w, o) in enumerate(zip(p.w, p.ops, strict=True)):
        if o == 0x804:
            ra, mask, sel = bits(w, 24, 32), bits(w, 32, 64), bits(w, 76, 78)
            c["r2p:words"] += 1
            c[f"r2p:byte select {sel}"] += 1
            prior = seen.setdefault(ra, [])
            if prior:
                h0 = any(mask & m for _, m in prior)
                h1 = any((mask << 8 * sel) & (m << 8 * s) for s, m in prior)
                which = "both" if h0 and h1 else "H0 only" if h0 else "H1 only" if h1 else "none"
                c[f"r2p:re-read of one value, overlap {which}"] += 1
            prior.append((sel, mask))
        rd = p.v(k, "Rd")
        if rd is not None and o != 0x804:
            seen.pop(rd, None)
        if o in (0x803, 0x1883):
            u = o == 0x1883
            tag = "up2ur" if u else "p2r"
            mask = bits(w, 32, 64)
            c[f"{tag}:words"] += 1
            c[f"{tag}:mask one bit"] += int(mask != 0 and mask & (mask - 1) == 0)
            c[f"{tag}:predicate written before"] += int(
                mask != 0 and p.pred_written_before(k, mask.bit_length() - 1, u)
            )
            c[f"{tag}:A is zero register"] += int(bits(w, 24, 30 if u else 32) == (URZ if u else RZ))
            c[f"{tag}:76..77 zero"] += int(bits(w, 76, 78) == 0)
            how, j = p.first_use(k, bits(w, 16, 22 if u else 24), u)
            if how == "read" and j is not None:
                zero = URZ if u else RZ
                vs_zero = p.v(j, "URb" if u else "Rb") == zero or p.v(j, "Sb") == 0
                cmp = "." + p.sym(j, "icmp") if p.sym(j, "icmp") else ""
                c[f"{tag}:read by {p.mn(j)}{cmp}{' vs zero' if vs_zero else ''}"] += 1
            else:
                c[f"{tag}:{how}"] += 1


def uldc_index(p: Prog, c: Counter) -> None:
    banks = Counter()
    for k in range(len(p.w)):
        for n, iv in p.d[k].fields.items() if p.d[k].cls is not None else ():
            if n.startswith("ConstBankAddress"):
                banks[iv.slot_values[0][1]] += 1
    for k, (w, o) in enumerate(zip(p.w, p.ops, strict=True)):
        if o != 0x1ABB:
            continue
        ura, bank, sz = bits(w, 24, 30), bits(w, 54, 59), p.sym(k, "sz")
        c["uldc-index:words"] += 1
        c[f"uldc-index:URa = UR{ura}"] += 1
        j = p.last_writer(k, ura, True)
        c[f"uldc-index:URa written by {p.mn(j) if j is not None else 'none'}"] += 1
        c[f"uldc-index:size {sz}"] += 1
        if sz == "64":
            c["uldc-index:64-bit into an even URd"] += int(bits(w, 16, 22) % 2 == 0)
        c["uldc-index:bank also read by another instruction"] += int(banks[bank] > 1)


def i2fp(p: Prog, c: Counter) -> None:
    for k, w in enumerate(p.w):
        if w & 0x1FF != 0x045:
            continue
        c["i2fp:words"] += 1
        c["i2fp:76 and 85 set (F32 from 32-bit)"] += int(w >> 76 & 1 and w >> 85 & 1 and not w >> 84 & 1)
        c["i2fp:60..62 zero"] += int(bits(w, 60, 62) == 0)
        c[f"i2fp:signed bit 74 = {w >> 74 & 1}"] += 1
        c[f"i2fp:78..80 = {bits(w, 78, 80)}"] += 1
        how, j = p.first_use(k, bits(w, 16, 24))
        if how == "read" and j is not None:
            c[f"i2fp:Rd read by {'F32 op or F2I' if p.mn(j) in F32 | {'F2I', 'FSETP'} else 'other'}"] += 1


def flow(p: Prog, c: Counter) -> None:
    """call-ret / brx / bit 86 in the branch family."""
    pcs = {16 * k for k in range(len(p.w))}
    c1 = struct.unpack_from(f"<{len(p.c1) // 4}I", p.c1) if p.c1 else ()
    calls = []
    for k, (w, o) in enumerate(zip(p.w, p.ops, strict=True)):
        if o in BRANCH_FAMILY:
            c[f"bit86:{o:#x} {'set' if w >> 86 & 1 else 'clear'}"] += 1
        if o not in (0x944, 0x950, 0x949, 0x1958):
            continue
        off = bits(w, 34, 82)
        off -= (1 << 48) if off >> 47 else 0
        base = 16 * k + 16 + 4 * off
        if o == 0x944:
            calls.append(k)
            c["call-ret:CALL words"] += 1
            c["call-ret:CALL target is an instruction"] += int(base in pcs)
            guarded = bits(w, 12, 16) != PT
            stored = any(p.mn(j) == "MOV" and p.v(j, "Sb") == 16 * k + 16 for j in range(max(0, k - 8), k))
            c[f"call-ret:CALL {'guarded' if guarded else 'unguarded'}, return address stored {stored}"] += 1
        elif o == 0x950:
            c["call-ret:RET words"] += 1
            c["call-ret:RET base pc + 16 + 4 * offset is 0"] += int(base & 0xFFFFFFFF == 0)
            # Ra's value along the path a CALL takes to this RET (its body [target, RET), then the code before the
            # CALL), following MOV copies back to an immediate
            back = 0
            for q in calls:
                qo = bits(p.w[q], 34, 82)
                t = q + 1 + (qo - ((1 << 48) if qo >> 47 else 0)) // 4
                if not t <= k:
                    continue
                path = list(range(k - 1, t - 1, -1)) + list(range(q - 1, -1, -1))
                r, at, val = bits(w, 24, 32), 0, None
                for _ in range(8):
                    j = next((path[i] for i in range(at, len(path)) if p.writes(path[i], r)), None)
                    if j is None or p.mn(j) != "MOV":
                        break
                    if p.v(j, "Sb") is not None:
                        val = p.v(j, "Sb")
                        break
                    r, at = p.v(j, "Rb"), path.index(j) + 1
                back += int(val == 16 * q + 16)
            c["call-ret:RET Ra holds its CALL's pc + 16"] += int(back > 0)
        else:
            tag = "BRX" if o == 0x949 else "BRXU"
            c[f"brx:{tag} words"] += 1
            c[f"brx:{tag} base is 0"] += int(base & 0xFFFFFFFF == 0)
            u = o == 0x1958
            j = p.last_writer(k, bits(w, 24, 30 if u else 32), u)
            if j is None:
                continue
            if not u and p.mn(j) != "LDC":  # a shift of the loaded value may sit between (translate.py does not)
                j = next((q for q in range(j - 1, max(-1, j - 4), -1) if p.mn(q) == "LDC"), j)
            src = p.d[j].fields if p.d[j].cls is not None else {}
            cb = next((iv for n, iv in src.items() if n.startswith("ConstBankAddress")), None)
            bank = cb.slot_values[0][1] if cb else None
            c[f"brx:{tag} index loaded by {p.mn(j)} from bank {bank}"] += 1
            if bank == 1 and c1:
                start = cb.slot_values[1][1] // 4 if p.ops[j] == 0x1ABB else 0
                table = c1[start:]
                hits = sum(((x + base) & 0xFFFFFFFF) in pcs for x in table)
                c[f"brx:{tag} table words that are instruction pcs"] += hits
                c[f"brx:{tag} table words read"] += len(table)


def depbar(p: Prog, c: Counter) -> None:
    """depbar: operations issued on each scoreboard since the last wait on it, in program order; a path that joins
    (a branch target) since that wait may bring more, so a count above the pending ones is told apart there."""
    pending = [0] * 6
    joined = [False] * 6
    joins = p.targets()
    for k, (w, o) in enumerate(zip(p.w, p.ops, strict=True)):
        if k in joins:
            joined = [True] * 6
        if o == 0x91A:
            count, sb = bits(w, 38, 43), bits(w, 44, 47)
            c["depbar:words"] += 1
            c[f"depbar:44..48 = {bits(w, 44, 48)}"] += 1
            n = pending[sb] if sb < 6 else -1
            rel = ">" if n > count else "=" if n == count else "<"
            joined_note = " (a path joined since its last wait)" if rel == "<" and joined[sb] else ""
            c[f"depbar:pending on its scoreboard {rel} count{joined_note}"] += 1
            c["depbar:another scoreboard's pending > count"] += int(
                any(pending[s] > count for s in range(6) if s != sb)
            )
            if sb < 6:
                pending[sb] = min(pending[sb], count)
        wait = bits(w, 116, 122)
        for s in range(6):
            if wait >> s & 1:
                pending[s], joined[s] = 0, False
        for s in {bits(w, 110, 113), bits(w, 113, 116)} - {7}:
            if s < 6:
                pending[s] += 1


CHECKS = (imad, tex, exit_stub, vote_u, fsel, r2p_p2r, uldc_index, i2fp, flow, depbar)


def one(key: str) -> Counter:
    assert _S is not None
    s = _S.load(key)
    end = min(len(s.code), s.word(0x38) or len(s.code))
    code = s.code[SPH_BYTES:end] if s.has_sph else s.code[:end]
    words = [int.from_bytes(code[pc : pc + 16], "little") for pc in range(0, len(code) - 15, 16)]
    p = Prog(key, s.stage, words, s.c1 or b"")
    c: Counter = Counter()
    for check in CHECKS:
        check(p, c)
    return c


def claims(t: Counter) -> list[tuple[str, bool]]:
    """The claim each row rests on, over the totals."""
    k = t.get
    return [
        (
            "imad-negation: A's and B's negation bits never set, C's set",
            k("imad-negation:A set", 0) == 0 and k("imad-negation:B set", 0) == 0 and k("imad-negation:C set", 0) > 0,
        ),
        (
            "imad-x: every .X carry names the low half's carry-out",
            k("imad-x:words", 0) > 0 and k("imad-x:carry = Pu of the low half's writer") == k("imad-x:words"),
        ),
        (
            "tex-f16: bit 79 set only where a half instruction reads first",
            k("tex-f16:bit 79 set, first reader other", 0) == 0
            and k("tex-f16:bit 79 clear, first reader half", 0) == 0,
        ),
        (
            "tex-urc: the handle register is one 0x1abb loaded",
            k("tex-urc:words", 0) > 0 and k("tex-urc:40..46 = URd of an earlier 0x1abb") == k("tex-urc:words"),
        ),
        (
            "surface: 0xb97 writes a read register; 0xb9b writes none",
            k("surface:0xb97 Rd read later") == k("surface:0xb97 words")
            and k("surface:0xb9b 16..24 zero") == k("surface:0xb9b words"),
        ),
        (
            "exit-stub: every geometry program, every OUT type 0 at a stub target",
            k("exit-stub:programs with LEPC")
            == k("exit-stub:geometry programs")
            == k("exit-stub:LEPC at pc 0")
            == k("exit-stub:target is OUT type 0, 0x957, EXIT")
            == k("exit-stub:OUT type 0 words")
            == k("exit-stub:add reads LEPC's Rd and the MOV's")
            == k("exit-stub:0x357's 32..40 = LEPC's Rd")
            and not k("exit-stub:pattern broken"),
        ),
        ("voteu: 81..84 is PT in every word", set(n for n in t if n.startswith("voteu:")) <= {"voteu:81..84 = 7"}),
        (
            "fsel: forms 1, 4, 5; F32 immediates; condition written before; no abs bit",
            {n for n in t if n.startswith("fsel:form")} <= {"fsel:form 1", "fsel:form 4", "fsel:form 5"}
            and k("fsel:immediates that read as F32 constants") == k("fsel:immediates")
            and k("fsel:condition written before") == k("fsel:condition not PT")
            and k("fsel:abs bits 73 / 62 set", 0) == 0,
        ),
        (
            "r2p: the byte select removes overlapping re-reads and adds none",
            k("r2p:re-read of one value, overlap H1 only", 0) == 0
            and k("r2p:re-read of one value, overlap H0 only", 0) > 0,
        ),
        (
            "p2r / up2ur: one predicate bit, written before, from a zero register, no insert bits",
            all(
                k(f"{x}:mask one bit")
                == k(f"{x}:predicate written before")
                == k(f"{x}:A is zero register")
                == k(f"{x}:76..77 zero")
                == k(f"{x}:words")
                for x in ("p2r", "up2ur")
            ),
        ),
        (
            "uldc-index: 64-bit loads into even registers; banks read elsewhere too",
            k("uldc-index:64-bit into an even URd") == k("uldc-index:size 64")
            and k("uldc-index:bank also read by another instruction") == k("uldc-index:words"),
        ),
        (
            "i2fp: F32 from a 32-bit integer in every word, no byte select",
            k("i2fp:76 and 85 set (F32 from 32-bit)") == k("i2fp:60..62 zero") == k("i2fp:words"),
        ),
        (
            "call-ret: CALL targets are instructions; RET returns after a CALL",
            k("call-ret:CALL target is an instruction") == k("call-ret:CALL words")
            and k("call-ret:RET base pc + 16 + 4 * offset is 0")
            == k("call-ret:RET Ra holds its CALL's pc + 16")
            == k("call-ret:RET words"),
        ),
        (
            "bit86: set in every CALL and RET word and in no other branch-family word",
            all(
                (n.split()[0] in ("bit86:0x944", "bit86:0x950")) == n.endswith("set")
                for n in t
                if n.startswith("bit86:")
            ),
        ),
        (
            "brx: base 0; the bank-1 tables (where the folder keeps them) hold instruction pcs",
            k("brx:BRX base is 0") == k("brx:BRX words")
            and k("brx:BRXU base is 0") == k("brx:BRXU words")
            and all(
                k(f"brx:{x} table words that are instruction pcs", 0) > 0 or not k(f"brx:{x} table words read")
                for x in ("BRX", "BRXU")
            ),
        ),
        (
            "depbar: scoreboard field 5, bit 47 set, pending on it never below the count",
            set(n for n in t if n.startswith("depbar:44..48")) <= {"depbar:44..48 = 13"}
            and k("depbar:pending on its scoreboard < count", 0) == 0,
        ),
    ]


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--shaders", default=str(ROOT / "build" / "shaders-static"))
    ap.add_argument("--jobs", type=int, default=JOBS)
    args = ap.parse_args(argv)
    folder = Path(args.shaders)
    keys = ShaderStore(folder).keys()
    jobs = max(1, min(args.jobs, JOBS, os.cpu_count() or 1))
    t0 = time.time()
    total: Counter = Counter()
    with ProcessPoolExecutor(jobs, initializer=_init, initargs=(str(folder),)) as pool:
        for c in pool.map(one, keys, chunksize=64):
            total.update(c)
    result = claims(total)
    report = {
        "date": time.strftime("%Y-%m-%d %H:%M"),
        "shaders": len(keys),
        "jobs": jobs,
        "seconds": round(time.time() - t0, 1),
        "claims": {name: "holds" if ok else "FAILS" for name, ok in result},
        "measured": dict(sorted(total.items())),
    }
    OUT.mkdir(parents=True, exist_ok=True)
    path = OUT / f"evidence-{folder.name}.json"
    path.write_text(json.dumps(report, indent=1), encoding="utf-8")
    for name, ok in result:
        print(f"{'holds' if ok else 'FAILS'}  {name}")
    print(f"-> {path}")
    return 0 if all(ok for _, ok in result) else 1


if __name__ == "__main__":
    raise SystemExit(main())
