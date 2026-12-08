"""Reads buttons.map and applies one controller family's glyphs to buttons.ttf in place, as the runtime does
(runtime/sdk/services/pl_buttons.c): each code point's 16-bit slot of the character map's glyph id array, and for the
keyboard the four component glyph ids of a cluster. The Python twin of the runtime's code, used by the specimen sheet
and the tests so both sides are checked against the same file.

doc: docs/dev/reference/fonts.md#button-glyphs
"""

from __future__ import annotations

import re
import struct
from dataclasses import dataclass, field
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


class MapError(ValueError):
    pass


@dataclass
class GlyphMap:
    size: int = 0
    sha256: str = ''
    families: dict[tuple[str, str], dict[int, int]] = field(default_factory=dict)
    keycaps: dict[str, tuple[int, int]] = field(default_factory=dict)   # key name -> (cap glyph, small cap glyph)
    keyfn: dict[int, str] = field(default_factory=dict)                 # code point -> keyboard-map target
    clusters: dict[int, tuple[int, list[str]]] = field(default_factory=dict)   # code point -> (glyph, 4 targets)


def parse(text: str) -> GlyphMap:
    m = GlyphMap()
    lines = [ln for ln in text.splitlines() if ln and not ln.startswith('#')]
    if not lines or lines[0] != 'mtfr-buttons 1':
        raise MapError('not a buttons.map of version 1')
    for ln in lines[1:]:
        w = ln.split()
        if w[0] == 'font':
            m.size, m.sha256 = int(w[1]), w[2]
        elif w[0] == 'family':
            m.families[(w[1], w[2])] = {int(a, 16): int(b) for a, b in (p.split('=') for p in w[3:])}
        elif w[0] == 'keycap':
            m.keycaps[w[1]] = (int(w[2]), int(w[3]))
        elif w[0] == 'keyfn':
            m.keyfn[int(w[1], 16)] = w[2]
        elif w[0] == 'keycluster':
            m.clusters[int(w[1], 16)] = (int(w[2]), w[3:7])
        else:
            raise MapError(f'unknown line {ln!r}')
    return m


def _table(font: bytes, tag: bytes) -> tuple[int, int]:
    n = struct.unpack_from('>H', font, 4)[0]
    for i in range(n):
        t, _, off, length = struct.unpack_from('>4sLLL', font, 12 + 16 * i)
        if t == tag:
            return off, length
    raise MapError(f'no {tag!r} table')


def cmap_slot(font: bytes, cp: int) -> int:
    """Byte offset in the font of code point cp's glyph id in the format 4 subtable's glyph id array."""
    off, _ = _table(font, b'cmap')
    n = struct.unpack_from('>H', font, off + 2)[0]
    sub = None
    for i in range(n):
        plat, enc, so = struct.unpack_from('>HHL', font, off + 4 + 8 * i)
        if (plat, enc) in ((3, 1), (0, 3)) and struct.unpack_from('>H', font, off + so)[0] == 4:
            sub = off + so
            break
    if sub is None:
        raise MapError('no format 4 subtable')
    segx2 = struct.unpack_from('>H', font, sub + 6)[0]
    seg = segx2 // 2
    ends, starts, ro = sub + 14, sub + 16 + segx2, sub + 16 + 3 * segx2
    for i in range(seg):
        end = struct.unpack_from('>H', font, ends + 2 * i)[0]
        if cp > end:
            continue
        start = struct.unpack_from('>H', font, starts + 2 * i)[0]
        rng = struct.unpack_from('>H', font, ro + 2 * i)[0]
        if cp < start or rng == 0:
            raise MapError(f'U+{cp:04X} has no glyph id slot')
        return ro + 2 * i + rng + 2 * (cp - start)
    raise MapError(f'U+{cp:04X} is not mapped')


def component_slots(font: bytes, glyph: int) -> list[int]:
    """Byte offsets of the glyph ids of a composite glyph's components."""
    head, _ = _table(font, b'head')
    long_loca = struct.unpack_from('>h', font, head + 50)[0] == 1
    loca, _ = _table(font, b'loca')
    glyf, _ = _table(font, b'glyf')
    if long_loca:
        at = struct.unpack_from('>L', font, loca + 4 * glyph)[0]
    else:
        at = 2 * struct.unpack_from('>H', font, loca + 2 * glyph)[0]
    p = glyf + at
    if struct.unpack_from('>h', font, p)[0] != -1:
        raise MapError(f'glyph {glyph} is not a composite')
    p += 10
    out = []
    while True:
        flags = struct.unpack_from('>H', font, p)[0]
        out.append(p + 2)
        p += 4 + (4 if flags & 0x0001 else 2)
        p += 8 if flags & 0x0080 else 4 if flags & 0x0040 else 2 if flags & 0x0008 else 0
        if not flags & 0x0020:
            return out


def keyboard_first_keys(spec: str = 'default') -> dict[str, str]:
    """target -> the first key of the keyboard map: runtime/input/pad_map.c KEYBOARD_DEFAULT with the
    keyboard-map option's changes (`target=key[/key...]` joined by ',')."""
    src = (ROOT / 'runtime' / 'input' / 'pad_map.c').read_text(encoding='utf-8')
    names = re.search(r'TARGET_NAMES\[MAP_TARGETS\] = \{(.*?)\};', src, re.S).group(1)
    targets = re.findall(r'"([A-Z_]+)"', names)
    block = re.search(r'KEYBOARD_DEFAULT\[MAP_TARGETS\] = \{(.*?)\};', src, re.S).group(1)
    out: dict[str, str] = {}
    for idx, keys in re.findall(r'\[([A-Z_0-9]+)\] = "([^"]+)"', block):
        t = targets[int(idx)] if idx.isdigit() else idx.removeprefix('MAP_')
        out[t] = keys.split('/')[0]
    if spec and spec != 'default':
        for item in spec.split(','):
            t, _, keys = item.partition('=')
            out[t] = keys.split('/')[0]
    return out


def apply(font: bytes, m: GlyphMap, family: str, layout: str, keys: dict[str, str] | None = None) -> bytes:
    """A copy of the font whose code points show `family`'s glyphs (nintendo: the font as built)."""
    data = bytearray(font)
    if family == 'keyboard':
        keys = keys or keyboard_first_keys()
        # a target without a key, or a key without a cap, keeps the Nintendo glyph (runtime: the same)
        for cp, target in m.keyfn.items():
            key = keys.get(target)
            if key in m.keycaps:
                struct.pack_into('>H', data, cmap_slot(data, cp), m.keycaps[key][0])
        for cp, (g, targets) in m.clusters.items():
            struct.pack_into('>H', data, cmap_slot(data, cp), g)
            for slot, target in zip(component_slots(data, g), targets, strict=True):
                key = keys.get(target)
                if key in m.keycaps:
                    struct.pack_into('>H', data, slot, m.keycaps[key][1])
        return bytes(data)
    if family != 'nintendo':
        for cp, g in m.families[(family, layout)].items():
            struct.pack_into('>H', data, cmap_slot(data, cp), g)
    return bytes(data)
