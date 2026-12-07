"""Find the spin waits of a module: loops that only another thread can end, so the runtime must get a chance to run it.

Why: on the console a thread spinning on a flag shares the CPU through the kernel's scheduler and WFE; lifted to C,
the same loop is a tight host loop. Its back-edges get `rt_spin_gate` (recomp/patches.py `spin` lines), where the
runtime of a later phase yields or sleeps. This lists the candidates, by a rule written for this project from the
AArch64 semantics (no code or list taken from another project):

A spin wait is a loop [head, back-edge] inside one function (the back-edge a direct b, b.cond, cbz/cbnz or tbz/tbnz
to head) such that
  - nothing in it calls (bl, blr), returns, branches through a register, traps or makes an SVC;
  - nothing in it writes memory (stores, store-exclusives, CAS, SWP, LSE atomics, MTE tag stores): a loop that stores
    makes progress of its own (a CAS retry loop ends as soon as no other thread interferes);
  - nothing in it computes in FP/SIMD registers (those are not tracked here; a loop that does is not a wait);
  - every register it reads was either written earlier in the same pass or is not written by the loop at all: no value
    is carried from one pass to the next (no counter, no pointer walk), so a pass can only differ from the one before
    when another thread changes memory;
  - some branch out of it has a condition that depends, through registers and flags, on a load from memory another
    thread can change: not a literal and not a load based on SP or X29 (the thread's own stack).
The loop is the natural loop of the back-edge within [head, back-edge]: the instructions there on a path from the
head to the back-edge (a loop with blocks placed outside that range is not considered: a spin wait in compiled code is
a few contiguous instructions). Registers are read off the lifted C (recomp/regs.py), flags off recomp/flags.py,
classes off tools/cpu/insn_class.py.

Usage:
  uv run python tools/cpu/spin_waits.py --exefs build/game/1.1.1/exefs [--modules main,sdk] [--list N]
        [--write build/patches/1.1.1.txt]
  uv run python tools/cpu/spin_waits.py --module FILE [--base ADDR] [--name NAME] ...
--write replaces the `spin` lines of that patch file (other lines are kept; the file is created if missing); the
generator reads it by default from build/patches/<version>.txt.
"""

from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
for sub in ('recomp', 'tools/cpu'):
    sys.path.insert(0, str(ROOT / sub))

import branches  # noqa: E402
import flags  # noqa: E402
import gen  # noqa: E402
import regs  # noqa: E402
from insn_class import classify  # noqa: E402
from modules_cli import ModulesError, add_arguments, open_modules  # noqa: E402

# Classes that end the search at once (tools/cpu/insn_class.py names).
NOT_A_WAIT = frozenset({
    'bl', 'br/blr/ret', 'pac branch', 'svc', 'brk', 'exception other', 'udf', 'zero word', 'unallocated',
    'exclusive store', 'stlr', 'cas', 'casp', 'swp', 'lse atomic', 'mte tag', 'mte stgp', 'dc zva',
})
LOAD_STORE = frozenset({'ld/st', 'ld/st pair', 'simd ld/st', 'simd ld/st pair', 'simd ld/st structure',
                        'exclusive pair', 'ldapur/stlur (rcpc2)', 'pac load (ldraa/ldrab)'})
LOADS = frozenset({'ldar', 'ldapr', 'exclusive load', 'ld literal', 'simd ld literal', 'pac load (ldraa/ldrab)'})
WAIT_HINTS = frozenset({'hint yield/wfe/sev'})
FP_SIMD_COMPUTE = frozenset({'fp scalar', 'advsimd scalar', 'advsimd vector', 'crypto aes', 'crypto sha',
                             'crypto (sha512/sha3/sm)'})
WRITE_TARGET = re.compile(r'c->(?:x\[\d+\]|sp)\s*=(?!=)')


def is_load(w, cls):
    """True for a load, False for a store (the classes of LOAD_STORE hold both; tools/cpu/insn_class.py)."""
    if cls in LOADS:
        return True
    if cls == 'ldapur/stlur (rcpc2)':
        return (w >> 22) & 3 != 0          # opc 00 is STLUR
    if cls == 'simd ld/st structure':
        return bool(w >> 22 & 1)           # L
    if cls in ('ld/st pair', 'simd ld/st pair', 'exclusive pair'):
        return bool(w >> 22 & 1)           # L
    if cls in ('ld/st', 'simd ld/st'):
        size, opc = w >> 30, (w >> 22) & 3
        if cls == 'simd ld/st':
            return bool(opc & 1)           # opc<0>: LDR (SIMD&FP), including the 128-bit form opc 11
        return opc != 0 and not (size == 3 and opc == 2)   # opc 00 STR*, size 11 opc 10 is PRFM (no access)
    return False


def loop_body(lifted, i0, i1, head):
    """Indices (from i0) of the natural loop of the back-edge i1 -> i0: the instructions of [i0, i1] on some path from
    the head to the back-edge that stays in that range; None when no such path reaches the back-edge (a backward
    branch of straight-line code, not a loop). Also the successors of each instruction, in the same numbering."""
    n = i1 - i0 + 1
    succ = []
    for k in range(n):
        x = lifted[i0 + k]
        t = [] if x.kind in ('br', 'ret', 'trap') else [k + 1]
        if x.kind in ('b', 'bcond'):
            t = ([] if x.kind == 'b' else t) + [(x.target - head) // 4]
        succ.append(t)
    fwd, todo = set(), [0]
    while todo:
        k = todo.pop()
        if 0 <= k < n and k not in fwd:
            fwd.add(k)
            todo += succ[k]
    if n - 1 not in fwd:
        return None, succ
    pred = {k: [] for k in range(n)}
    for k, ts in enumerate(succ):
        for t in ts:
            if 0 <= t < n:
                pred[t].append(k)
    back, todo = set(), [n - 1]
    while todo:
        k = todo.pop()
        if k not in back:
            back.add(k)
            todo += pred[k]
    return sorted(fwd & back), succ


# doc: docs/dev/reference/lifter.md#spin-waits
def loop_verdict(mod, lifted, head, edge):
    """None when the loop of the back-edge edge -> head is a spin wait, else why it is not."""
    i0, i1 = (head - mod.lo) >> 2, (edge - mod.lo) >> 2
    body, succ = loop_body(lifted, i0, i1, head)
    if body is None:
        return 'not a loop (the back-edge is not reached from the head)'
    inside = set(body)
    written = set()
    for k in body:
        w, x = int(mod.words[i0 + k]), lifted[i0 + k]
        cls = classify(w)
        if x.kind in ('bl', 'blr', 'br', 'ret', 'trap'):
            return f'a {x.kind}'
        if cls in NOT_A_WAIT:
            return cls
        if cls in FP_SIMD_COMPUTE:
            return 'FP/SIMD arithmetic (vector registers are not tracked: a loop that computes there is not a wait)'
        if (cls in LOAD_STORE or cls in LOADS) and not is_load(w, cls):
            return f'a store ({cls})'
        written |= regs.written(x.code or '')
    return data_flow(mod, lifted, i0, body, inside, succ, written)


def data_flow(mod, lifted, i0, body, inside, succ, written):
    """The register rules of the module docstring over the loop body, in address order: no value carried from one
    pass to the next, and some way out whose condition depends on memory another thread can change (a load not
    based on SP or X29, followed through registers and flags)."""
    fresh, tainted, flags_tainted, exits = set(), set(), False, 0
    for k in body:
        w, x = int(mod.words[i0 + k]), lifted[i0 + k]
        cls = classify(w)
        code, cond = x.code or '', x.cond or ''
        reads = set(regs.refs(WRITE_TARGET.sub('', code + ' ' + cond)))
        if (reads & written) - fresh:
            return 'carries a register value from one pass to the next'
        outs = regs.written(code)
        fresh |= outs
        literal = cls in ('ld literal', 'simd ld literal')
        shared_load = (cls in LOAD_STORE or cls in LOADS) and not literal and (w >> 5) & 31 not in (29, 31)
        hot = shared_load or bool(reads & tainted)
        tainted = (tainted | outs) if hot else (tainted - outs)
        reads_flags, writes_flags = flags.effect(code) if x.kind == 'op' else (False, None)
        if writes_flags:
            flags_tainted = hot or (reads_flags and flags_tainted)
        if any(t not in inside for t in succ[k]) and x.kind == 'bcond':
            exits += bool(reads & tainted) or (flags.effect(cond)[0] and flags_tainted)
    if not exits:
        return 'no way out that depends on shared memory'
    return None


def find(mod):
    """([(head, [back-edges], words in the loop, wfe/yield in it)], rejected count by reason), absolute addresses."""
    starts, _ = gen.discover(mod)
    abs_starts = mod.lo + starts * 4
    src, tgt, is_call = branches.direct(mod.words)
    lifted = [mod.lift(mod.lo + 4 * i) for i in range(len(mod.words))]
    found, rejected = {}, {}
    for j, t in zip(src[~is_call].tolist(), tgt[~is_call].tolist(), strict=True):
        if t > j:
            continue
        edge, head = mod.lo + 4 * j, mod.lo + 4 * t
        f = int(abs_starts.searchsorted(edge, side='right')) - 1
        if f < 0 or head < int(abs_starts[f]):
            rejected['leaves its function'] = rejected.get('leaves its function', 0) + 1
            continue
        why = loop_verdict(mod, lifted, head, edge)
        if why is None:
            found.setdefault(head, []).append(edge)
        else:
            rejected[why] = rejected.get(why, 0) + 1
    out = []
    for head, edges in sorted(found.items()):
        body = mod.words[(head - mod.lo) >> 2:((max(edges) - mod.lo) >> 2) + 1].tolist()
        out.append((head, sorted(edges), len(body), any(classify(w) in WAIT_HINTS for w in body)))
    return out, rejected


def write_spins(path, found_by_module):
    """Replace the `spin` lines of the patch file at path with found_by_module {name: (base, [(head, edges, ...)])}."""
    path = Path(path)
    keep = []
    if path.is_file():
        keep = [ln for ln in path.read_text(encoding='utf-8').splitlines()
                if not ln.split('#', 1)[0].split()[:1] == ['spin'] and not ln.startswith('# spin_waits.py')]
    lines = keep + ['# spin_waits.py: spin waits found by tools/cpu/spin_waits.py (this block is rewritten by it)']
    for name, (base, loops) in found_by_module.items():
        for head, edges, _n, _wfe in loops:
            lines.append(f'spin {name} {head - base:x} ' + ' '.join(f'{e - base:x}' for e in edges))
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text('\n'.join(lines) + '\n', encoding='utf-8')


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    add_arguments(ap)
    ap.add_argument('--list', type=int, default=20, help='spin waits printed per module')
    ap.add_argument('--write', type=Path, help='patch file whose `spin` lines are replaced by what is found')
    args = ap.parse_args(argv)
    try:
        mods = open_modules(args)
    except ModulesError as e:
        print(f'spin_waits: {e}', file=sys.stderr)
        return 2
    found = {}
    for mod in mods:
        loops, rejected = find(mod)
        found[mod.name] = (mod.base, loops)
        wfe = sum(1 for lp in loops if lp[3])
        print(f'{mod.name}: {len(loops)} spin waits ({wfe} with WFE or YIELD), '
              f'{sum(len(lp[1]) for lp in loops)} back-edges; backward branches rejected: '
              + ', '.join(f'{v} {k}' for k, v in sorted(rejected.items(), key=lambda kv: -kv[1])))
        for head, edges, n, has_wfe in loops[:args.list]:
            print(f'  {mod.name}+{head - mod.base:#x}: {n} words, back-edges '
                  + ' '.join(f'+{e - mod.base:#x}' for e in edges) + (' (wfe/yield)' if has_wfe else ''))
    if args.write:
        write_spins(args.write, found)
        print(f'spin_waits: wrote the spin lines of {args.write}')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
