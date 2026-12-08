"""A module's code as the system-surface survey reads it: functions, who calls whom, which addresses a function
takes, which virtual slots it calls, and what a set of functions can reach.

Why: the game asks the console for something only through an SVC or an IPC message, and both are sent by the SDK's
own code in `sdk` (docs/dev/reference/system-surface.md#how-the-surface-is-recovered). To say which of them the game
can reach, the survey walks the SDK's code from the names the game imports. This file is that walk and nothing else:
it knows AArch64 and the module's relocations, not IPC.

What a function "reaches" here (the closure, deliberately generous: a function wrongly counted costs a row in a
table, one wrongly missed hides a service):
  - the targets of its direct branches (B, BL, conditional forms), through the module's PLT stubs;
  - every code address it takes (ADR; ADRP + ADD; ADRP + LDR of a GOT slot);
  - for every data address it takes, the run of relocated pointers found there (a vtable, a table of handlers, a
    static object's vtable pointer), followed into code and, once, into further data.
Not seen: a call through a pointer that no reached function takes (a callback the game itself passes in is the game's
code, outside this module), and addresses built by arithmetic the pairing below does not follow.

Usage: from sf_code import Code; code = Code.load(path, "sdk")
"""

from __future__ import annotations

import sys
from pathlib import Path

import numpy as np

ROOT = Path(__file__).resolve().parents[2]
if str(ROOT / "recomp") not in sys.path:
    sys.path.insert(0, str(ROOT / "recomp"))

import branches  # noqa: E402
from executable import load  # noqa: E402

R_ABS64, R_GLOB_DAT, R_JUMP_SLOT, R_RELATIVE = 257, 1025, 1026, 1027
PAIR_WINDOW = 12      # instructions after an ADRP in which its register is still followed
VCALL_WINDOW = 10     # instructions before an indirect call searched for the two loads of a virtual call
TABLE_LIMIT = 4096    # pointers read from one table


def sext(v: int, bits: int) -> int:
    return (v ^ (1 << (bits - 1))) - (1 << (bits - 1))


def is_indirect_call(w: int) -> int:
    """The register of BR / BLR and their pointer-authenticated forms (BRAA, BLRAAZ, ...), or -1."""
    if w & 0xFFFFFC1F in (0xD61F0000, 0xD63F0000):                # br, blr
        return (w >> 5) & 31
    if w & 0xFFFFF800 in (0xD61F0800, 0xD63F0800):                # braaz/brabz, blraaz/blrabz (rm = 31)
        return (w >> 5) & 31
    if w & 0xFFFFF800 in (0xD71F0800, 0xD73F0800):                # braa/brab, blraa/blrab
        return (w >> 5) & 31
    return -1


def writes_reg(w: int) -> int:
    """The general register an instruction writes, for the common classes (data processing, loads), or -1. Used only
    to stop following a register, so an unknown class answering -1 keeps a stale value alive for a few instructions:
    acceptable for a survey that prefers to count too much."""
    if w & 0x1C000000 == 0x10000000 or w & 0x0E000000 == 0x0A000000:   # data processing: immediate, register
        return w & 31
    if w & 0x3B000000 == 0x39000000 and w & 0x00400000:                 # load, unsigned offset (not SIMD: bit 26)
        return -1 if w & 0x04000000 else w & 31
    if w & 0x3B200000 == 0x38000000 and w & 0x00400000:                 # load, unscaled / pre / post
        return -1 if w & 0x04000000 else w & 31
    return -1


class Code:
    """One module at offset 0. Addresses are module offsets."""

    def __init__(self, exe, name: str):
        import gen  # noqa: PLC0415  (recomp's driver: the function discovery the lifter itself uses)
        from module import Module  # noqa: PLC0415

        self.name, self.exe = name, exe
        self.mod = Module(name, exe, 0)
        self.image = self.mod.image
        self.words = self.mod.words
        self.lo, self.hi = self.mod.lo, self.mod.hi
        starts, _ = gen.discover(self.mod)
        self.starts = starts * 4 + self.lo                     # sorted function starts, module offsets
        self.start_set = {int(a) for a in self.starts}
        self.rel: dict[int, int] = {}                          # slot offset -> the address a RELATIVE word holds
        self.symslot: dict[int, tuple[str, int | None]] = {}   # slot offset -> (symbol, its address here or None)
        for off, typ, sym, addend in exe.relocs:
            if typ == R_RELATIVE:
                self.rel[off] = addend
            elif typ in (R_GLOB_DAT, R_JUMP_SLOT, R_ABS64) and 0 < sym < len(exe.syms):
                sname, _info, shndx, value, _size = exe.syms[sym]
                self.symslot[off] = (sname, value + (addend if typ == R_ABS64 else 0) if shndx else None)
        self.exports = {n: v for n, i, sh, v, _ in exe.syms if n and sh}
        self.export_at: dict[int, str] = {}
        for n, info, sh, v, _ in exe.syms:
            if n and sh and info & 0xF == 2:
                self.export_at.setdefault(v, n)
        self.imports = sorted({n for n, _i, sh, _v, _s in exe.syms if n and not sh})
        self.plt = self._plt_stubs()
        self.calls: dict[int, set[int]] = {}
        self.import_calls: dict[int, set[str]] = {}
        self.takes: dict[int, set[int]] = {}
        self.vslots: dict[int, set[int]] = {}
        self._table_cache: dict[int, tuple[frozenset[int], frozenset[int]]] = {}
        self._direct_edges()
        self._taken_addresses()
        self._virtual_calls()

    @classmethod
    def load(cls, path: Path, name: str) -> Code:
        return cls(load(Path(path)), name)

    # ---- addressing

    def in_text(self, a: int) -> bool:
        return self.lo <= a < self.hi and a % 4 == 0

    def word(self, a: int) -> int:
        return int(self.words[(a - self.lo) >> 2])

    def func_of(self, a: int) -> int:
        """The start of the function holding code address a."""
        i = int(np.searchsorted(self.starts, a, side="right")) - 1
        return int(self.starts[max(i, 0)])

    def func_end(self, start: int) -> int:
        i = int(np.searchsorted(self.starts, start, side="right"))
        return int(self.starts[i]) if i < len(self.starts) else self.hi

    def cstr(self, a: int, limit: int = 4096) -> bytes | None:
        """The NUL-terminated bytes at a, or None when a is outside the image or no NUL follows within limit."""
        if not 0 <= a < len(self.image):
            return None
        end = self.image.find(b"\0", a, a + limit)
        return None if end < 0 else self.image[a:end]

    def slot_value(self, slot: int) -> int | None:
        """The address the 8-byte slot holds once the module is relocated (None: no relocation, or an import)."""
        if slot in self.rel:
            return self.rel[slot]
        got = self.symslot.get(slot)
        return got[1] if got else None

    def pointers(self) -> dict[int, int]:
        """slot offset -> address, for every relocated 8-byte slot that will hold an address of this module
        (RELATIVE words, and symbol relocations whose symbol the module defines: its exported weak objects, such
        as the vtables and type_infos of template classes, are bound that way)."""
        out = dict(self.rel)
        out.update({slot: value for slot, (_n, value) in self.symslot.items() if value is not None})
        return out

    def resolve(self, target: int) -> int | str:
        """A branch target through the PLT: the function it ends in, or the imported name."""
        return self.plt.get(target, target)

    # ---- construction

    # doc: docs/dev/reference/system-surface.md#how-the-surface-is-recovered
    def _plt_stubs(self) -> dict[int, int | str]:
        """stub address -> function address in this module, or the imported symbol's name. A stub is
        `adrp x16, P; ldr x17, [x16, #o]; add x16, x16, #o; br x17`; this SDK calls even its own exports through
        them, so every edge of the call graph is resolved here."""
        w = self.words.astype(np.int64)
        if len(w) < 4:
            return {}
        pcs = self.lo + 4 * np.arange(len(w), dtype=np.int64)
        m = np.flatnonzero(((w[:-3] & 0x9F00001F) == 0x90000010) & ((w[1:-2] & 0xFFC003FF) == 0xF9400211)
                           & ((w[2:-1] & 0xFFC003FF) == 0x91000210) & (w[3:] == 0xD61F0220))
        out: dict[int, int | str] = {}
        for i in m:
            v = int(w[i])
            page = (int(pcs[i]) & ~0xFFF) + (sext(((v >> 5) & 0x7FFFF) << 2 | ((v >> 29) & 3), 21) << 12)
            slot = page + (((int(w[i + 1]) >> 10) & 0xFFF) << 3)
            got = self.symslot.get(slot)
            if got is not None:
                out[int(pcs[i])] = got[1] if got[1] is not None else got[0]
            elif slot in self.rel:
                out[int(pcs[i])] = self.rel[slot]
        return out

    def _direct_edges(self) -> None:
        src, tgt, is_bl = branches.direct(self.words)
        src_a, tgt_a = src * 4 + self.lo, tgt * 4 + self.lo
        owner = self.starts[np.maximum(np.searchsorted(self.starts, src_a, side="right") - 1, 0)]
        for s, t, call, f in zip(src_a.tolist(), tgt_a.tolist(), is_bl.tolist(), owner.tolist(), strict=True):
            del s
            if not call and (t not in self.start_set or t == f):
                continue   # a branch inside the function
            r = self.resolve(t)
            if isinstance(r, str):
                self.import_calls.setdefault(f, set()).add(r)
            elif r != f:
                self.calls.setdefault(f, set()).add(r)

    def _taken_addresses(self) -> None:
        """takes[f]: every address f materialises. ADR gives one directly; an ADRP's register is followed for a few
        instructions through ADD (the address), LDR of a relocated slot (the pointer the slot will hold), and a
        further ADD on the result (`add x8, x8, #0x40`: a second vtable of the same object)."""
        w = self.words
        n = len(w)
        for i in np.flatnonzero((w & 0x9F000000) == 0x10000000).tolist():      # adr
            v = int(w[i])
            pc = self.lo + 4 * i
            self.takes.setdefault(self.func_of(pc), set()).add(pc + sext(((v >> 5) & 0x7FFFF) << 2 | (v >> 29) & 3, 21))
        for i in np.flatnonzero((w & 0x9F000000) == 0x90000000).tolist():      # adrp
            v = int(w[i])
            pc = self.lo + 4 * i
            f = self.func_of(pc)
            end = (self.func_end(f) - self.lo) >> 2
            vals = {v & 31: (pc & ~0xFFF) + (sext(((v >> 5) & 0x7FFFF) << 2 | (v >> 29) & 3, 21) << 12)}
            out = self.takes.setdefault(f, set())
            for j in range(i + 1, min(i + 1 + PAIR_WINDOW, end, n)):
                x = int(w[j])
                rn, rd = (x >> 5) & 31, x & 31
                if x & 0xFFC00000 == 0x91000000 and rn in vals:                 # add xd, xn, #imm
                    a = vals[rn] + ((x >> 10) & 0xFFF)
                    out.add(a)
                    vals[rd] = a
                    continue
                if x & 0xFFC00000 == 0xF9400000 and rn in vals:                 # ldr xt, [xn, #imm]
                    p = self.slot_value(vals[rn] + (((x >> 10) & 0xFFF) << 3))
                    vals.pop(rd, None)
                    if p is not None:
                        out.add(p)
                        vals[rd] = p
                    continue
                if x & 0x7C000000 == 0x14000000 or x & 0xFFFFFC1F == 0xD65F0000 or is_indirect_call(x) >= 0:
                    break                                                      # b, bl, ret, br, blr: stop following
                wr = writes_reg(x)
                if wr in vals:
                    del vals[wr]
                if not vals:
                    break

    def _virtual_calls(self) -> None:
        """vslots[f]: the vtable offsets f calls through, from `ldr xA, [xB]; ...; ldr xC, [xA, #off]; ...; blr xC`
        (also `br`, a virtual tail call). A call through a register loaded any other way is not a slot."""
        w = self.words
        cand = np.flatnonzero(((w & 0xFFFFFC1F) == 0xD61F0000) | ((w & 0xFFFFFC1F) == 0xD63F0000)
                              | ((w & 0xFEFFF800) == 0xD61F0800) | ((w & 0xFEFFF800) == 0xD63F0800))
        for i in cand.tolist():
            reg = is_indirect_call(int(w[i]))
            if reg < 0:
                continue
            pc = self.lo + 4 * i
            f = self.func_of(pc)
            first = (f - self.lo) >> 2
            off = base = None
            for j in range(i - 1, max(i - 1 - VCALL_WINDOW, first - 1), -1):
                x = int(w[j])
                if off is None:
                    if x & 0xFFC00000 == 0xF9400000 and x & 31 == reg:          # ldr xC, [xA, #off]
                        off, base = ((x >> 10) & 0xFFF) << 3, (x >> 5) & 31
                    elif writes_reg(x) == reg:
                        break
                elif x & 0xFFFFFC00 == 0xF9400000 and x & 31 == base:           # ldr xA, [xB]
                    self.vslots.setdefault(f, set()).add(off)
                    break
                elif writes_reg(x) == base:
                    break

    # ---- the closure

    def table(self, addr: int, depth: int = 2) -> tuple[frozenset[int], frozenset[int]]:
        """(functions, data addresses) the run of relocated pointers at data address addr leads to. A pointer into
        data is followed depth more times (an object, its vtable)."""
        key = addr
        if key in self._table_cache:
            return self._table_cache[key]
        self._table_cache[key] = (frozenset(), frozenset())   # a cycle ends here
        fns: set[int] = set()
        data: set[int] = {addr}
        a = addr & ~7
        for _ in range(TABLE_LIMIT):
            t = self.slot_value(a)
            if t is None:
                break
            if self.in_text(t):
                fns.add(self.func_of(t) if t not in self.start_set else t)
            elif depth > 0 and 0 <= t < len(self.image):
                f2, d2 = self.table(t, depth - 1)
                fns |= f2
                data |= d2
            a += 8
        self._table_cache[key] = (frozenset(fns), frozenset(data))
        return self._table_cache[key]

    def successors(self, f: int) -> tuple[set[int], set[int]]:
        """(functions, data addresses) one step from f: calls, taken code addresses, tables at taken data addresses."""
        fns = set(self.calls.get(f, ()))
        data: set[int] = set()
        for a in self.takes.get(f, ()):
            if self.in_text(a):
                fns.add(a if a in self.start_set else self.func_of(a))
            elif 0 <= a < len(self.image):
                f2, d2 = self.table(a)
                fns |= f2
                data |= d2
        return fns, data

    # doc: docs/dev/reference/system-surface.md#how-the-surface-is-recovered
    def reach(self, roots, stop=None) -> tuple[set[int], set[int]]:
        """(functions, data addresses) reachable from the root functions. stop(f) true keeps f in the result but does
        not walk past it (a library boundary)."""
        seen: set[int] = set()
        data: set[int] = set()
        todo = [r for r in roots if isinstance(r, int)]
        while todo:
            f = todo.pop()
            if f in seen:
                continue
            seen.add(f)
            if stop is not None and stop(f):
                continue
            fns, d = self.successors(f)
            data |= d
            todo.extend(fns - seen)
        return seen, data
