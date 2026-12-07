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
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]

# Generated game code: no strict aliasing (guest memory is accessed through any type), and the CPU variant's -march
# (docs/dev/reference/build.md#cpu-variants): avx2 = x86-64-v3 (FMA for the FP lowering), noavx2 = x86-64-v2 (fma
# then comes from runtime/cpu/fma.c, which must be linked in). Both have CX16 for the 128-bit exclusives. -O1 is
# what the build starts from (mkw-recomp's GEN_BASE_FLAGS); warnings are all on, so the check sees what the
# generator writes.
VARIANTS = {'avx2': '-march=x86-64-v3', 'noavx2': '-march=x86-64-v2'}
FMA_C = ROOT / 'runtime' / 'cpu' / 'fma.c'


def gen_flags(variant: str = 'avx2') -> list[str]:
    """The flags generated C is compiled with, for one CPU variant."""
    return ['-std=gnu11', '-O1', '-fno-strict-aliasing', VARIANTS[variant], '-Wall', '-Wextra']


GEN_FLAGS = gen_flags('avx2')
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
