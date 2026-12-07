"""Compile generated C into objects and count warnings and errors: the proof that what recomp/gen.py writes builds.

Why: the generator's output is only useful if clang accepts it as it is, warning-free (phase 2 asks for every file
of `main` and at least 5% of `sdk`'s). This compiles the chosen chunks and each module's table in parallel with the
flags of tools/cpu/toolchain.py and reports, per file, the seconds, warnings (by flag) and errors.

Usage: uv run python tools/cpu/compile_check.py [--gen build/generated/1.1.1] [--share main=1,sdk=0.05] [--jobs N]
          [--out build/cpu/objects] [--variant avx2|noavx2|both]
--share picks, per module, that fraction of its chunks spread evenly (1 = every chunk), always at least one, plus
the module's table. --variant picks the CPU variant's -march (docs/dev/reference/build.md#cpu-variants; `both`
compiles the chosen files once per variant, into <out>/<variant>/). Exit status 1 on any warning or error, 2 when
there is nothing to compile or no clang.
"""

from __future__ import annotations

import argparse
import math
import os
import re
import subprocess
import sys
import time
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from toolchain import NO_CLANG, ROOT, RUNTIME_INCLUDE, VARIANTS, find_clang, gen_flags  # noqa: E402

WARN = re.compile(r'warning: .*\[(-W[^\]]+)\]')


def pick(chunks, share):
    """share of the chunks (sorted names), spread evenly, at least one."""
    if share >= 1:
        return list(chunks)
    k = max(1, math.ceil(len(chunks) * share))
    step = len(chunks) / k
    return [chunks[int(i * step)] for i in range(k)]


# doc: docs/dev/reference/lifter.md#compile-check
def compile_one(clang, flags, src, obj):
    t = time.perf_counter()
    r = subprocess.run([clang, *flags, '-c', f'-I{RUNTIME_INCLUDE}', str(src), '-o', str(obj)],
                       capture_output=True, text=True, check=False)
    warns = Counter(WARN.findall(r.stderr))
    errors = r.stderr.count(' error: ') + (1 if r.returncode and ' error: ' not in r.stderr else 0)
    return {'file': str(src.relative_to(ROOT)) if src.is_relative_to(ROOT) else str(src),
            'seconds': round(time.perf_counter() - t, 1), 'warnings': sum(warns.values()), 'by_flag': dict(warns),
            'errors': errors, 'first': r.stderr.strip().splitlines()[:3]}


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('--gen', type=Path, default=ROOT / 'build' / 'generated' / '1.1.1')
    ap.add_argument('--share', default='main=1,sdk=0.05', help='module=fraction of its chunks, comma-separated')
    ap.add_argument('--jobs', type=int, default=os.cpu_count() or 4)
    ap.add_argument('--out', type=Path, default=ROOT / 'build' / 'cpu' / 'objects')
    ap.add_argument('--variant', default='avx2', choices=[*VARIANTS, 'both'])
    args = ap.parse_args(argv)
    clang = find_clang()
    if not clang:
        print(f'compile_check: {NO_CLANG}', file=sys.stderr)
        return 2
    try:
        shares = {m: float(v) for m, v in (kv.split('=') for kv in args.share.split(','))}
    except ValueError:
        print(f'compile_check: --share {args.share!r} is not module=fraction,...', file=sys.stderr)
        return 2
    files = []
    for mod, share in shares.items():
        d = args.gen / mod
        chunks = sorted(d.glob(f'{mod}_[0-9][0-9][0-9][0-9].c'))
        if not chunks:
            print(f'compile_check: no chunks in {d}: run recomp/gen.py first', file=sys.stderr)
            return 2
        chosen = pick(chunks, share) + [d / f'{mod}_table.c']
        print(f'{mod}: {len(chosen) - 1} of {len(chunks)} chunks ({100 * (len(chosen) - 1) / len(chunks):.0f}%) '
              f'and the table', flush=True)
        files += chosen
    bad = 0
    for variant in VARIANTS if args.variant == 'both' else [args.variant]:
        bad |= check_variant(clang, variant, files, args.out / variant, args.jobs)
    return bad


def check_variant(clang, variant, files, out, jobs):
    """Compiles the files with one variant's flags; 1 on any warning or error."""
    flags = gen_flags(variant)
    out.mkdir(parents=True, exist_ok=True)
    print(f'{variant}: clang: {clang}; flags: {" ".join(flags)}', flush=True)
    t0 = time.perf_counter()
    with ThreadPoolExecutor(jobs) as pool:
        results = list(pool.map(lambda f: compile_one(clang, flags, f, out / (f.stem + '.o')), files))
    warns = sum(r['warnings'] for r in results)
    errors = sum(r['errors'] for r in results)
    by_flag = Counter()
    for r in results:
        by_flag.update(r['by_flag'])
        if r['warnings'] or r['errors']:
            print(f"  {r['file']}: {r['warnings']} warnings, {r['errors']} errors: {r['first']}")
    slowest = max(results, key=lambda r: r['seconds'])
    print(f'{variant}: {len(results)} files compiled in {time.perf_counter() - t0:.0f}s (slowest {slowest["file"]} '
          f'{slowest["seconds"]}s): {warns} warnings {dict(by_flag)}, {errors} errors')
    return 1 if warns or errors else 0


if __name__ == '__main__':
    raise SystemExit(main())
