"""Guest address layout of the modules: where each NSO lives and where the NRO slot is, computed from their sizes.

Why: guest addresses equal host addresses and the lifter writes absolute addresses into the generated C, so the
generator and the runtime must agree on every module base. This is the single place that decides them: gen.py calls
layout() and writes the result as layout.json (tools) and layout.h (runtime) beside the generated C.

The ExeFS modules come first, in Horizon's load order (rtld is dropped: the host links the modules): main,
subsdk0..9, sdk, from FIRST_BASE, each base 2 MiB aligned. Then one reserved slot per NRO: the real game is an NRO
that `main` unpacks and loads through nn::ro at run time (notes/plano-1, section 1). Its code is lifted ahead of time
like an NSO (from a captured file, a later phase), so its base must be fixed before it is ever loaded; the slot is
reserved now, NRO_SLOT bytes (128 MiB: the 1.1.1 NRO's image is 24.7 MiB and its .bss 45.4 MiB, 0x44fe000 bytes in
all, measured on the capture; phase 3's 64 MiB did not hold it), so adding the NRO later moves nothing that is
already generated. nn::ro, when the game asks it to load the NRO, maps it at the slot.
Everything ends below 2^39 (ADDRESS_LIMIT), the limit of the addresses IPC buffers encode.

Adapted from mkw-recomp recomp/layout.py @ 6de36c19aea8e8818a0b20ae403e7e72a40a162a (MIT, Copyright (c) 2026 Adrià;
recomp/LICENSE.mkw-recomp). Changes: a module list of either kind (ExeFS NSOs by name, NROs as reserved slots or as
files), each entry's kind in the outputs, the generated-file marker in both files, checks for overlap and alignment
of a given base (gen.py --module --base).
"""

from __future__ import annotations

import json
from dataclasses import dataclass
from pathlib import Path

from executable import load

FIRST_BASE = 0x7000000000
ALIGN = 0x200000
ADDRESS_LIMIT = 1 << 39
EXEFS_ORDER = ['main'] + [f'subsdk{i}' for i in range(10)] + ['sdk']
NRO_SLOT = 128 << 20
# Written into the generated files; tools/git/check_content.py refuses any file carrying it. Split so this source
# file does not carry it.
# doc: docs/dev/reference/layout.md#the-generated-file-marker
GENERATED_MARKER = 'MTF_RECOMP_' + 'GENERATED_FROM_GAME_CODE'


class LayoutError(ValueError):
    pass


@dataclass(frozen=True)
class Entry:
    name: str
    kind: str   # 'nso' or 'nro'
    base: int
    size: int   # image size (NSO) or the reserved slot (NRO)


def align_up(v, a=ALIGN):
    return (v + a - 1) & ~(a - 1)


# doc: docs/dev/reference/layout.md#guest-addresses
# doc: docs/dev/reference/layout.md#the-nro-slot
def layout(exefs, nro_slots=(('nro0', NRO_SLOT),)):
    """[Entry] for the modules present in the ExeFS folder, in load order, then one reserved slot per (name, size) of
    nro_slots."""
    exefs = Path(exefs)
    out, base = [], FIRST_BASE
    for name in EXEFS_ORDER:
        path = exefs / name
        if not path.exists():
            continue
        exe = load(path)
        if exe.kind != 'nso':
            raise LayoutError(f'{path}: an ExeFS module must be an NSO, this is an {exe.kind.upper()}')
        out.append(Entry(name, 'nso', base, exe.size))
        base = align_up(base + exe.size)
    if not out:
        raise LayoutError(f'{exefs}: no ExeFS module ({", ".join(EXEFS_ORDER)})')
    for name, size in nro_slots:
        if size <= 0 or size % ALIGN:
            raise LayoutError(f'NRO slot {name}: size {size:#x} is not a positive multiple of {ALIGN:#x}')
        if any(e.name == name for e in out):
            raise LayoutError(f'NRO slot {name}: the name is taken')
        out.append(Entry(name, 'nro', base, size))
        base = align_up(base + size)
    if base > ADDRESS_LIMIT:
        raise LayoutError(f'modules end at {base:#x}, above 2^39')
    return out


# doc: docs/dev/reference/layout.md#lifting-one-module-alone
def place(entries, name, path, base=None):
    """The Entry for lifting the module file `path` alone as `name`: in the slot or at the place the layout gives that
    name, or at `base` when the layout has no such name. Refuses a base the layout contradicts, an image larger than
    its slot, an unaligned base, overlap with another module, and anything reaching 2^39."""
    exe = load(path)
    known = {e.name: e for e in entries}
    if name in known:
        e = known[name]
        if base is not None and base != e.base:
            raise LayoutError(f'{name}: --base {base:#x}, the layout has {e.base:#x}')
        if e.kind != exe.kind:
            raise LayoutError(f'{name}: the layout reserves an {e.kind.upper()}, {path} is an {exe.kind.upper()}')
        if exe.size > e.size:
            raise LayoutError(f'{name}: image {exe.size:#x} bytes, larger than its slot ({e.size:#x})')
        if e.kind == 'nso' and exe.size != e.size:
            raise LayoutError(f'{name}: image {exe.size:#x} bytes, the layout was made for {e.size:#x}')
        return e
    if base is None:
        raise LayoutError(f'{name} is not in the layout: give --base')
    if base % 0x1000:
        raise LayoutError(f'{name}: base {base:#x} is not page aligned')
    if base + exe.size > ADDRESS_LIMIT:
        raise LayoutError(f'{name}: ends at {base + exe.size:#x}, above 2^39')
    for e in entries:
        if base < e.base + e.size and e.base < base + exe.size:
            raise LayoutError(f'{name}: [{base:#x}, {base + exe.size:#x}) overlaps {e.name} [{e.base:#x}, '
                              f'{e.base + e.size:#x})')
    return Entry(name, exe.kind, base, exe.size)


def write(entries, outdir):
    """layout.json for Python tools and layout.h for the runtime (both carry the generated-file marker: the sizes and
    bases come from the game's modules)."""
    outdir = Path(outdir)
    outdir.mkdir(parents=True, exist_ok=True)
    data = {'marker': GENERATED_MARKER,
            'modules': [{'name': e.name, 'kind': e.kind, 'base': f'{e.base:#x}', 'size': f'{e.size:#x}'}
                        for e in entries]}
    (outdir / 'layout.json').write_text(json.dumps(data, indent=1) + '\n', encoding='utf-8')
    lines = [f'// {GENERATED_MARKER}: module layout chosen by recomp/layout.py. Do not edit or commit.', '#pragma once',
             '']
    for e in entries:
        up = e.name.upper()
        lines.append(f'#define MOD_{up}_BASE {e.base:#x}ull')
        lines.append(f'#define MOD_{up}_SIZE {e.size:#x}ull')
        lines.append(f'#define MOD_{up}_IS_NRO {int(e.kind == "nro")}')
    lines += ['', f'#define MOD_COUNT {len(entries)}',
              '#define MOD_LIST(X) ' + ' '.join(f'X({e.name}, {e.name.upper()})' for e in entries), '']
    (outdir / 'layout.h').write_text('\n'.join(lines), encoding='utf-8')


def read(outdir):
    """[Entry] from a layout.json written by write()."""
    data = json.loads((Path(outdir) / 'layout.json').read_text(encoding='utf-8'))
    return [Entry(m['name'], m['kind'], int(m['base'], 16), int(m['size'], 16)) for m in data['modules']]
