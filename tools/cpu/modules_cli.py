"""The command-line choice of modules for the tools/cpu scripts: an ExeFS folder (its NSOs at their layout bases) or
one module file (an NSO or a captured NRO) at a given base.

Why: tools/cpu/lift_coverage.py and tools/cpu/spin_waits.py read the same modules the generator lifts, placed where
recomp/layout.py places them; one helper keeps the options and the checks the same in both.

Usage: from modules_cli import add_arguments, open_modules
       add_arguments(argparser); mods = open_modules(args)   # raises ModulesError with what to give instead
"""

from __future__ import annotations

import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
if str(ROOT / 'recomp') not in sys.path:
    sys.path.insert(0, str(ROOT / 'recomp'))

import layout as layout_mod  # noqa: E402
from module import Module  # noqa: E402
from nso import NsoError  # noqa: E402


class ModulesError(ValueError):
    pass


def add_arguments(ap):
    src = ap.add_mutually_exclusive_group(required=True)
    src.add_argument('--exefs', type=Path, help='an ExeFS folder: its NSOs at the bases recomp/layout.py gives')
    src.add_argument('--module', type=Path, help='one NSO or NRO file')
    ap.add_argument('--modules', default='', help='--exefs: comma-separated (default: every NSO of the ExeFS)')
    ap.add_argument('--base', type=lambda s: int(s, 0),
                    help=f'--module: guest base (default {layout_mod.FIRST_BASE:#x})')
    ap.add_argument('--name', help='--module: its name (default: the file name without extension)')


def open_modules(args):
    """[Module] the arguments of add_arguments() name."""
    try:
        if args.exefs is None:
            return [Module(args.name or args.module.stem, args.module, args.base or layout_mod.FIRST_BASE)]
        entries = {e.name: e for e in layout_mod.layout(args.exefs) if e.kind == 'nso'}
        want = args.modules.split(',') if args.modules else list(entries)
        missing = [m for m in want if m not in entries]
        if missing:
            raise ModulesError(f'not an ExeFS module of {args.exefs}: {", ".join(missing)} '
                               f'(have: {", ".join(entries)})')
        return [Module(m, args.exefs / m, entries[m].base) for m in want]
    except (NsoError, layout_mod.LayoutError, OSError) as e:
        raise ModulesError(str(e)) from e
