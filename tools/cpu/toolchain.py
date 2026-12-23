"""Where the C compiler is, and the flags generated C is compiled with: the one place the tools/cpu scripts and the
tests ask.

Why: the compile check (tools/cpu/compile_check.py) and the differential tests (tools/cpu/lift_diff.py,
tests/test_lift_diff.py) build C; they must use the same clang and the same flags, and say how to point them at one
when none is found. Generated C uses GNU extensions (musttail, statement expressions, __int128), so it needs clang.

Search order: $MTF_CLANG, then `clang` on PATH, then build/toolchain/*/bin/clang[.exe] inside this repo.
"""

from __future__ import annotations

import os
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]

# The one CPU level the project builds for (docs/dev/reference/build.md#the-cpu-level, decision 0016): x86-64-v3,
# whose FMA the FP lowering uses and whose CX16 the 128-bit exclusives use. The runtime, the generated C, libvpx and
# every tool that compiles C take it from here.
MARCH = '-march=x86-64-v3'
# The build's name in its folders: build/bin/avx2/, build/obj/<target>-avx2[-nogame]/,
# build/lib/<target>-avx2[-nogame]/, build/deps/<target>-avx2/ (where the x86-64-v3 builds were when the project had
# two CPU variants), and in the logs' names.
BUILD = 'avx2'


# Generated game code: no strict aliasing (guest memory is accessed through any type) and the CPU level; -O1 is what
# the build starts from (mkw-recomp's GEN_BASE_FLAGS); warnings are all on, so the check sees what the generator
# writes.
def gen_flags() -> list[str]:
    """The flags generated C is compiled with (with the default code options' macros)."""
    return ['-std=gnu11', '-O1', '-fno-strict-aliasing', MARCH, '-Wall', '-Wextra', *opt_defines(code_opts())]


# The code options of the generated game code (docs/dev/reference/build.md#code-options), each ported from a reference
# project and measured on its own (plano-4, lote 1). A 'flags' option adds LLVM flags to the generated C's compile; the
# flags are LLVM's own, so a clang that does not take them (probed once per run) compiles without them and says so.
# A 'define' option sets a macro of runtime/cpu (1 on, 0 off) for the generated C and the runtime alike. The third
# field is the default: on only where the measurement showed a gain.
# -O1 without LLVM's optional module passes (inliner, ipsccp, globalopt, function-attrs, ...): mkw-recomp f3ed691's
# LIGHT_PASSES (MIT; the idea is Longshot's, GPL-3.0, idea only). runtime/cpu/cpu.h's helpers are always_inline, so they
# stay expanded without the inliner. -opt-disable is LLVM 22's.
LIGHT_PASSES = (
    'ipsccp', 'called-value-propagation', 'globalopt', 'openmp-opt', 'deadargelim', 'globaldce', 'elim-avail-extern',
    'rpo-function-attrs', 'function-attrs', 'constmerge', 'cg-profile', 'rel-lookup-table-converter', 'inline',
    'inliner-ml-advisor-release',
)
CODE_OPTS = {
    'light-passes': ('flags', ['-mllvm', '-opt-disable=' + ','.join(LIGHT_PASSES), '-mllvm',
                               '-opt-bisect-verbose=false'], True),
}


def code_opts(spec: str = '') -> dict[str, bool]:
    """The code options: the defaults, changed by a spec 'name=0,name=1'. A bad entry warns and keeps the default."""
    out = {name: default for name, (_kind, _what, default) in CODE_OPTS.items()}
    for item in filter(None, (s.strip() for s in spec.split(','))):
        name, _, val = item.partition('=')
        if name not in CODE_OPTS or val not in ('0', '1'):
            print(f'warning: code option {item!r} ignored: expected name=0 or name=1 with a name of '
                  f'{", ".join(CODE_OPTS)}', file=sys.stderr)
            continue
        out[name] = val == '1'
    return out


def opt_suffix(opts: dict[str, bool]) -> str:
    """What a build with options away from their defaults adds to its folders' and program's names: '' for the
    defaults, else -name for an option turned on, -no-name for one turned off."""
    return ''.join(f'-{name}' if opts[name] else f'-no-{name}'
                   for name, (_kind, _what, default) in CODE_OPTS.items() if opts[name] != default)


def opt_defines(opts: dict[str, bool]) -> list[str]:
    """-D flags of the 'define' code options (runtime and generated C alike)."""
    return [f'-D{what}={int(opts[name])}' for name, (kind, what, _d) in CODE_OPTS.items() if kind == 'define']


_TAKES: dict[tuple, bool] = {}


def opt_flags(opts: dict[str, bool], cmd: list[str]) -> list[str]:
    """LLVM flags of the 'flags' code options that are on, for the generated C; cmd runs the clang (a WSL prefix
    included). An option the clang refuses is left out with a message: the code then builds as without it."""
    out = []
    for name, (kind, what, _d) in CODE_OPTS.items():
        if kind != 'flags' or not opts[name]:
            continue
        key = (*cmd, *what)
        if key not in _TAKES:
            probe = 'int f(int x) { return x; }\n'
            r = subprocess.run([*cmd, '-O1', *what, '-x', 'c', '-S', '-o', '-', '-'], input=probe, capture_output=True,
                               text=True, check=False)  # fmt: skip
            _TAKES[key] = r.returncode == 0
            if not _TAKES[key]:
                print(f'note: {cmd[-1]} does not take the flags of code option {name}; the generated C builds without '
                      f'them', file=sys.stderr)
        if _TAKES[key]:
            out += what
    return out


GEN_FLAGS = gen_flags()
RUNTIME_INCLUDE = ROOT / 'runtime' / 'cpu'


def find_clang() -> str | None:
    """Path of a clang to run, or None (the caller says how to provide one: set MTF_CLANG)."""
    env = os.environ.get('MTF_CLANG')
    if env:
        return env if Path(env).is_file() else None
    found = shutil.which('clang')
    if found:
        return found
    exe = 'clang.exe' if sys.platform == 'win32' else 'clang'
    for cand in sorted((ROOT / 'build' / 'toolchain').glob(f'*/bin/{exe}')):
        return str(cand)
    return None


NO_CLANG = ('no clang found: set MTF_CLANG to a clang executable (llvm-mingw on Windows, the distribution clang on '
            'Linux), put clang on PATH, or unpack a toolchain under build/toolchain/')
