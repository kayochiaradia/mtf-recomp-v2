"""Lifter coverage of a module: what it decodes, what it cannot, and whether any of that is reachable code.

Why: every instruction the game's modules hold must be lifted with the console's semantics, or shown to be data that
never runs (notes/plano-1, phase 2). This counts, per module: the functions the generator finds, every word of .text
by class (tools/cpu/insn_class.py), the words the lifter cannot translate (recomp/lifter.py raises Unsupported:
"unhandled"), and the words it lifts to a trap on purpose (UDF, zero words and other undefined encodings become
rt_udf, the console's undefined-instruction exception; BRK becomes rt_brk). For each trap word it decides whether a
path from a function start reaches it, with the evidence: the walk follows every direct branch, fall-through and,
in the functions that hold such a word, the jump tables recomp/jumptables.py resolves; a function with an unresolved
computed `br` counts every word as reachable.

Usage:
  uv run python tools/cpu/lift_coverage.py --exefs build/game/1.1.1/exefs [--modules main,sdk] [--json FILE]
        [--max-unhandled N] [--list N]
  uv run python tools/cpu/lift_coverage.py --module FILE --base ADDR [--name NAME] ...
Exit status 1 when more than --max-unhandled (default 0) words are unhandled in any module, 2 on bad input.
"""

from __future__ import annotations

import argparse
import json
import sys
import time
from collections import Counter
from pathlib import Path

import numpy as np

ROOT = Path(__file__).resolve().parents[2]
for sub in ('recomp', 'tools/cpu'):
    sys.path.insert(0, str(ROOT / sub))

import branches  # noqa: E402
import gen  # noqa: E402
import jumptables  # noqa: E402
import layout as layout_mod  # noqa: E402
from insn_class import classify  # noqa: E402
from lifter import Lifter, Unsupported  # noqa: E402
from modules_cli import ModulesError, add_arguments, open_modules  # noqa: E402

# Instruction kinds after lifting (recomp/lifter.py Insn.kind) that end a path: nothing falls through them.
NO_FALL = ('b', 'br', 'ret', 'trap')


def lift_words(words):
    """{word: (kind, reason or '')} for the distinct words: the lifter's verdict does not depend on the address (only
    the C it writes does), so each distinct word is lifted once. kind 'unhandled' when the lifter raises."""
    lifter = Lifter(0)
    out = {}
    for w in np.unique(words).tolist():
        try:
            ins = lifter.lift(w, 0x1000)
            out[w] = (ins.kind, '')
        except Unsupported as e:
            out[w] = ('unhandled', str(e))
    return out


def walk(kinds, targets, roots, extra=None):
    """Indices reachable from roots: fall-through except after NO_FALL kinds, direct branch targets (targets[i] >= 0)
    and extra {index: [successor indices]} (jump tables)."""
    n = len(kinds)
    seen = np.zeros(n, dtype=bool)
    todo = [r for r in roots if 0 <= r < n]
    extra = extra or {}
    while todo:
        i = todo.pop()
        while 0 <= i < n and not seen[i]:
            seen[i] = True
            k = kinds[i]
            t = int(targets[i])
            if t >= 0 and k in ('b', 'bcond', 'bl'):
                if k == 'bl':
                    todo.append(t)   # a call: the callee is a function of its own, reached as well
                elif not seen[t]:
                    todo.append(t)
            for s in extra.get(i, ()):
                todo.append(s)
            if k in NO_FALL or k == 'unhandled':
                break
            i += 1
    return seen


def start_sources(mod, starts):
    """{word index: [why it is a function start]} for the starts that come from the module's seeds
    (recomp/module.py seed_sources) or a BL; the others are code addresses materialised by ADR / ADRP+ADD or targets of
    a branch from another function (recomp/gen.py discover)."""
    start_set = set(starts.tolist())
    out = {(a - mod.lo) >> 2: list(why) for a, why in mod.seed_sources().items()}
    src, tgt, is_call = branches.direct(mod.words)
    for j, t in zip(src[is_call].tolist(), tgt[is_call].tolist(), strict=True):
        if t in start_set and len(out.get(t, [])) < 3:
            out.setdefault(t, []).append(f'bl from {mod.name}+{mod.lo + 4 * j - mod.base:#x}')
    return {k: v for k, v in out.items() if k in start_set}


def reach_tables(mod, kinds, targets, starts, seen, special):
    """The walk again, for the functions holding an unreached trap or unhandled word: their jump tables resolved
    (recomp/jumptables.py) and walked from the tables' targets; a computed br that does not resolve makes the whole
    function count as reached. Returns (seen, {br index: target indices}, functions counted whole)."""
    n = len(kinds)
    extra, all_reach = {}, set()
    for i in special:
        if seen[i]:
            continue
        f = int(np.searchsorted(starts, i, side='right')) - 1
        if f < 0 or f in all_reach:
            continue
        entry = mod.lo + 4 * int(starts[f])
        end = mod.lo + 4 * int(starts[f + 1]) if f + 1 < len(starts) else mod.hi
        for a in range(entry, end, 4):
            j = (a - mod.lo) >> 2
            if kinds[j] != 'br' or not seen[j]:
                continue
            jt = jumptables.resolve(mod, a, entry, end)
            if jt:
                extra[j] = [(x - mod.lo) >> 2 for x in jt]
            elif jumptables.is_computed(mod, a, entry):
                all_reach.add(f)
    if extra:
        seen = walk(kinds, targets, starts.tolist(), extra)
    for f in all_reach:
        lo_i = int(starts[f])
        hi_i = int(starts[f + 1]) if f + 1 < len(starts) else n
        seen[lo_i:hi_i] = True
    return seen, extra, all_reach


# doc: docs/dev/reference/lifter.md#coverage-tool
def coverage(mod, list_max=50):
    """The report of one module (a dict, see main())."""
    t0 = time.perf_counter()
    words = mod.words
    n = len(words)
    starts, dstats = gen.discover(mod)
    verdict = lift_words(words)
    kinds = [verdict[w][0] for w in words.tolist()]
    classes = {w: classify(w) for w in verdict}
    by_class = Counter()
    uniq, counts = np.unique(words, return_counts=True)
    for w, c in zip(uniq.tolist(), counts.tolist(), strict=True):
        by_class[classes[w]] += c
    targets = branches.target_array(mod.words)
    seen = walk(kinds, targets, starts.tolist())

    special = [i for i, k in enumerate(kinds) if k in ('trap', 'unhandled')]
    seen, extra, all_reach = reach_tables(mod, kinds, targets, starts, seen, special)

    start_set = set(starts.tolist())
    sources = start_sources(mod, starts)

    def site(i):
        a = mod.lo + 4 * i
        w = int(words[i])
        prev = kinds[i - 1] if i else None
        k, why = verdict[w]
        if seen[i]:
            ways = []
            if i in start_set:
                ways.append(f'a function start ({", ".join(sources.get(i, ["branch target from another function"]))})')
            ways += [f'branch from {mod.name}+{mod.lo + 4 * int(j) - mod.base:#x}'
                     for j in np.flatnonzero(targets == i)]
            if i and seen[i - 1] and prev not in NO_FALL and prev != 'unhandled':
                ways.append(f'falls through a {prev} at {mod.name}+{a - 4 - mod.base:#x}'
                            + (' (a call that does not return: alignment padding)' if prev == 'bl' else ''))
            if not ways:
                f = int(np.searchsorted(starts, i, side='right')) - 1
                ways = ['inside a function with an unresolved computed br, counted whole' if f in all_reach
                        else 'a jump table target']
            how = 'reached as ' + '; '.join(ways)
        else:
            how = f'not reached (after a {prev})' if prev in NO_FALL else 'not reached'
        return {'address': f'{a:#x}', 'offset': f'{a - mod.base:#x}', 'word': f'{w:08x}', 'class': classes[w],
                'kind': k, 'reason': why, 'reached': bool(seen[i]), 'evidence': how}

    unhandled = [i for i in special if kinds[i] == 'unhandled']
    traps = [i for i in special if kinds[i] == 'trap']
    brk = [i for i in traps if classes[int(words[i])] == 'brk']
    brk_set = set(brk)
    udf = [i for i in traps if i not in brk_set]
    reached_udf = [i for i in udf if seen[i]]
    after_call = [i for i in reached_udf if i and kinds[i - 1] == 'bl' and i not in start_set
                  and not (targets == i).any()]
    return {
        'module': mod.name, 'kind': mod.kind, 'build_id': mod.exe.build_id, 'base': f'{mod.base:#x}',
        'functions': int(len(starts)), 'discovery': dstats,
        'decoded': n, 'reached': int(seen.sum()),
        'lifted': n - len(unhandled),
        'unhandled': len(unhandled), 'unhandled_reached': sum(1 for i in unhandled if seen[i]),
        'unhandled_by_class': dict(Counter(classes[int(words[i])] for i in unhandled)),
        'unhandled_sites': [site(i) for i in unhandled[:list_max]],
        'brk': len(brk), 'brk_reached': sum(1 for i in brk if seen[i]),
        'undefined': len(udf), 'undefined_reached': len(reached_udf),
        'undefined_reached_after_call': len(after_call),
        'undefined_by_class': dict(Counter(classes[int(words[i])] for i in udf)),
        'undefined_reached_sites': [site(i) for i in reached_udf[:list_max]],
        'jump_tables_resolved_here': len(extra), 'functions_with_unresolved_br_here': len(all_reach),
        'by_class': dict(sorted(by_class.items(), key=lambda kv: -kv[1])),
        'seconds': round(time.perf_counter() - t0, 1),
    }


def print_report(r, out=sys.stdout):
    p = lambda *a: print(*a, file=out)  # noqa: E731
    p(f"== {r['module']} ({r['kind']}, build {r['build_id']}, base {r['base']})")
    p(f"  functions {r['functions']}; .text words {r['decoded']}, reached from a function start {r['reached']}")
    p(f"  lifted {r['lifted']}; unhandled {r['unhandled']} (reached {r['unhandled_reached']})"
      + (f" by class {r['unhandled_by_class']}" if r['unhandled'] else ''))
    p(f"  traps on purpose: brk {r['brk']} (reached {r['brk_reached']}); undefined words {r['undefined']} "
      f"(reached {r['undefined_reached']}, of which after a call {r['undefined_reached_after_call']}) "
      f"by class {r['undefined_by_class']}")
    for s in r['unhandled_sites']:
        p(f"  UNHANDLED {s['address']} ({r['module']}+{s['offset']}) {s['word']} {s['class']}: {s['reason']}; "
          f"{s['evidence']}")
    for s in r['undefined_reached_sites']:
        p(f"  undefined word reached: {s['address']} ({r['module']}+{s['offset']}) {s['word']} {s['class']}; "
          f"{s['evidence']}")
    p('  by class: ' + ', '.join(f'{k} {v}' for k, v in r['by_class'].items()))
    p(f"  ({r['seconds']} s)")


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    add_arguments(ap)
    ap.add_argument('--json', type=Path, help='write the full report here')
    ap.add_argument('--max-unhandled', type=int, default=0, help='fail above this many unhandled words a module')
    ap.add_argument('--list', type=int, default=50, help='sites listed per kind and module')
    args = ap.parse_args(argv)
    try:
        mods = open_modules(args)
    except ModulesError as e:
        print(f'lift_coverage: {e}', file=sys.stderr)
        return 2
    reports = []
    for m in mods:
        r = coverage(m, args.list)
        print_report(r)
        reports.append(r)
    if args.json:
        args.json.parent.mkdir(parents=True, exist_ok=True)
        args.json.write_text(json.dumps({'marker': layout_mod.GENERATED_MARKER, 'modules': reports}, indent=1) + '\n',
                             encoding='utf-8')
    bad = [r['module'] for r in reports if r['unhandled'] > args.max_unhandled]
    if bad:
        print(f'lift_coverage: more than {args.max_unhandled} unhandled words in {", ".join(bad)}', file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
