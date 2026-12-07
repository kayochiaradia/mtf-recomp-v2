"""Code patch table for the generator: spin waits to gate, and guest instructions replaced in the lifted C.

Why: lifted code cannot be byte-patched when the game runs, so whatever must differ from a plain translation is
decided when the C is generated. Two needs so far: a spin wait (a loop only another thread can end) must give the
runtime a chance to let that thread run, and a later phase may need an instruction replaced behind a run-time switch.
The table is made from the game (offsets and instruction words), so it lives under build/ like the generated C
(tools/cpu/spin_waits.py --write writes the `spin` lines).

A patch file (gen.py --patches) has three kinds of lines; `#` starts a comment, fields are separated by whitespace:

  set  <name> <env> <default>               a patch set: a run-time switch <env>=0/1 (MTF_ prefix), <default> unset
  site <set> <module> <address> <original> <replacement> [<replacement> ...]
  spin <module> <head> <back-edge> [<back-edge> ...]

<address>, <head> and <back-edge> are module offsets (hex). A site's <original> is the word the module has there
(checked: a mismatch stops the generator); its replacements are instruction words lifted at the site's address, and
the C reads `if (rt_patch_on[<set>]) { replacement } else { original }`. Replacement words must not branch except a
final `bl`; the original must not be a branch other than `bl`, so the function's control flow stays the original's.

A `spin` line names a spin wait: a loop with head <head> and the direct branches back to it. Each back-edge (checked:
a b, b.cond, cbz / cbnz or tbz / tbnz to <head>) is lifted as `rt_spin_gate(c, <head>); goto <head>`, which keeps
every register and only adds time (the runtime of a later phase yields or sleeps there).

Adapted from mkw-recomp recomp/patches.py @ 6de36c19aea8e8818a0b20ae403e7e72a40a162a (MIT, Copyright (c) 2026 Adrià;
recomp/LICENSE.mkw-recomp). Changes: no spans, mods, image patches or patch page (this project has no code mods, and
a site needing memory of its own will come with the runtime that provides it); switches need the MTF_ prefix.
"""

from __future__ import annotations

import hashlib
from pathlib import Path

import branches

ENV_PREFIX = 'MTF_'


class PatchError(ValueError):
    pass


class Table:
    """sets: [(name, env, default)]; sites: {module: {offset: (set index, [words], original)}};
    spins: {module: {back-edge offset: head offset}}."""

    def __init__(self, sets=(), sites=None, spins=None):
        self.sets = list(sets)
        self.sites = sites or {}
        self.spins = spins or {}

    def spins_for(self, name, base):
        """{absolute back-edge address: absolute head address}."""
        return {base + b: base + h for b, h in self.spins.get(name, {}).items()}

    def for_module(self, name, base):
        """{absolute address: (set index, [words])}."""
        return {base + off: (k, list(repl)) for off, (k, repl, _) in self.sites.get(name, {}).items()}


def load(path, names):
    """Table from a patch file (None: an empty table); names: the module names of the layout."""
    if path is None:
        return Table()
    sets, index, sites, spins = [], {}, {}, {}
    names = set(names)
    for no, raw in enumerate(Path(path).read_text(encoding='utf-8').splitlines(), 1):
        f = raw.split('#', 1)[0].split()
        if not f:
            continue
        where = f'{path}:{no}'
        try:
            if f[0] == 'set' and len(f) == 4:
                if f[1] in index:
                    raise PatchError(f'{where}: set {f[1]} defined twice')
                if not f[2].startswith(ENV_PREFIX):
                    raise PatchError(f'{where}: switch {f[2]} needs the {ENV_PREFIX} prefix')
                if f[3] not in ('0', '1'):
                    raise PatchError(f'{where}: default {f[3]} is not 0 or 1')
                index[f[1]] = len(sets)
                sets.append((f[1], f[2], int(f[3])))
            elif f[0] == 'site' and len(f) >= 6:
                if f[1] not in index:
                    raise PatchError(f'{where}: unknown set {f[1]}')
                if f[2] not in names:
                    raise PatchError(f'{where}: module {f[2]} not in the layout')
                off, orig, repl = int(f[3], 16), int(f[4], 16), [int(w, 16) for w in f[5:]]
                mod = sites.setdefault(f[2], {})
                if off in mod:
                    raise PatchError(f'{where}: {f[2]}+{off:#x} patched twice')
                mod[off] = (index[f[1]], repl, orig)
            elif f[0] == 'spin' and len(f) >= 4:
                if f[1] not in names:
                    raise PatchError(f'{where}: module {f[1]} not in the layout')
                mod, head = spins.setdefault(f[1], {}), int(f[2], 16)
                for b in f[3:]:
                    b = int(b, 16)
                    if b in mod:
                        raise PatchError(f'{where}: {f[1]}+{b:#x} is a back-edge twice')
                    mod[b] = head
            else:
                raise PatchError(f'{where}: cannot parse {raw!r}')
        except ValueError as e:
            if isinstance(e, PatchError):
                raise
            raise PatchError(f'{where}: {e}') from None
    return Table(sets, sites, spins)


def check(table, mod, name):
    """Stops on a site whose original word differs from the module's, or a spin back-edge that is not a direct branch
    to its head."""
    for off, (_, _, want) in table.sites.get(name, {}).items():
        a = mod.base + off
        if not mod.in_text(a):
            raise PatchError(f'{name}+{off:#x}: patch site outside .text')
        have = mod.word(a)
        if have != want:
            raise PatchError(f'{name}+{off:#x}: module has {have:08x}, the patch expects {want:08x}')
    for b, head in table.spins.get(name, {}).items():
        a = mod.base + b
        w = mod.word(a) if mod.in_text(a) else 0
        if w & 0xFC000000 == 0x94000000 or branches.target(w, a) != mod.base + head:   # a BL is a call, not a loop
            raise PatchError(f'{name}+{b:#x}: not a direct branch to the spin wait head {name}+{head:#x}: '
                             f'regenerate the table (tools/cpu/spin_waits.py --write)')


def source_line(path):
    """The patch file's hash as patches.h carries it, so a build can refuse C generated from another table."""
    return f'// patches: {Path(path).name} sha256 {hashlib.sha256(Path(path).read_bytes()).hexdigest()}'


def header_text(table, marker, source=None):
    lines = [f'// {marker}: code patch sets, generated by recomp/gen.py. Do not edit or commit.',
             *([source_line(source)] if source else []),
             '#pragma once', '', f'#define RT_PATCH_COUNT {len(table.sets)}',
             '// X(index, name, env switch, default)',
             '#define RT_PATCH_SETS(X) ' + ' '.join(f'X({i}, {n}, "{e}", {d})' for i, (n, e, d) in
                                                    enumerate(table.sets)), '']
    return '\n'.join(lines)
