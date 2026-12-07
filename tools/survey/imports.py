"""What the game's modules ask of the SDK: every undefined dynamic symbol of an NSO or NRO, grouped by namespace.

Why: the runtime replaces the SDK by symbol name, so the list of names the game imports is the work list of the host
side. With --have <folder> (the sources of a runtime), each name is checked against the mangled names found there,
which gives the gap between that runtime and this game.

Run: uv run --with lz4 python tools/survey/imports.py <module>... [--have <folder>] [--names <out.tsv>]
Prints counts only; --names writes the symbol names (facts about the game's linkage, kept under build/).
"""
from __future__ import annotations

import argparse
import collections
import re
import struct
from pathlib import Path


def image_of(path: Path) -> bytes:
    """The module as it sits in memory (segments at their addresses)."""
    d = path.read_bytes()
    if d[0x10:0x14] == b'NRO0':
        return d
    if d[:4] != b'NSO0':
        raise SystemExit(f'{path}: neither an NSO nor an NRO')
    import lz4.block
    flags = struct.unpack_from('<I', d, 0xC)[0]
    segs = [struct.unpack_from('<III', d, 0x10 + 0x10 * i) for i in range(3)]   # file offset, address, size
    packed = struct.unpack_from('<III', d, 0x60)
    out = bytearray(max(a + s for _, a, s in segs))
    for i, (off, addr, size) in enumerate(segs):
        raw = d[off:off + packed[i]]
        out[addr:addr + size] = lz4.block.decompress(raw, uncompressed_size=size) if flags >> i & 1 else raw[:size]
    return bytes(out)


def symbols(img: bytes):
    """(name, defined) for every dynamic symbol."""
    mod = struct.unpack_from('<I', img, 4)[0]
    if img[mod:mod + 4] != b'MOD0':
        raise SystemExit('no MOD0')
    dyn = mod + struct.unpack_from('<i', img, mod + 4)[0]
    tags = {}
    while True:
        tag, val = struct.unpack_from('<QQ', img, dyn)
        if tag == 0:
            break
        tags.setdefault(tag, val)
        dyn += 16
    symtab, strtab, strsz = tags[6], tags[5], tags[10]
    if 4 in tags:   # DT_HASH: nchain is the symbol count
        count = struct.unpack_from('<I', img, tags[4] + 4)[0]
    else:           # the string table follows the symbols
        count = (strtab - symtab) // 24
    for i in range(1, count):
        name, _info, _other, shndx = struct.unpack_from('<IBBH', img, symtab + 24 * i)
        if name >= strsz:
            continue
        end = img.index(b'\0', strtab + name)
        yield img[strtab + name:end].decode('ascii', 'replace'), shndx != 0


def namespace(sym: str) -> str:
    """nn::audio for _ZN2nn5audio..., nvn for nvn*, C for the rest."""
    m = re.match(r'_Z(?:N[VKrO]*|NSt|)(\d+)', sym)
    if not sym.startswith('_Z'):
        return 'nvn' if sym.startswith('nvn') else 'C'
    parts, rest = [], re.sub(r'^_Z(T[VISTv])?N?[VKRO]*', '', sym)
    while len(parts) < 2:
        m = re.match(r'(\d+)', rest)
        if not m:
            break
        n = int(m.group(1))
        parts.append(rest[m.end():m.end() + n])
        rest = rest[m.end() + n:]
    if not parts:
        return 'C++ runtime'
    if parts[0] in ('nn', 'nw', 'nns') and len(parts) > 1:
        return '::'.join(parts)
    return parts[0]


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('modules', nargs='+', type=Path)
    ap.add_argument('--have', type=Path, help='runtime sources whose mangled names count as provided')
    ap.add_argument('--names', type=Path, help='write module, namespace, provided, symbol rows here')
    args = ap.parse_args()

    have = set()
    if args.have:
        for f in args.have.rglob('*'):
            if f.suffix in ('.c', '.h', '.inc', '.cpp'):
                have |= set(re.findall(r'\b(_Z[A-Za-z0-9_]+|nvn[A-Z][A-Za-z0-9]+)\b', f.read_text('utf-8', 'replace')))
    defined, wanted = set(), {}
    for path in args.modules:
        for name, is_def in symbols(image_of(path)):
            if is_def:
                defined.add(name)
            else:
                wanted.setdefault(name, path.name)
    rows = []
    by_ns = collections.defaultdict(lambda: [0, 0, 0])   # imports, defined by another module given, provided by --have
    for name, mod in sorted(wanted.items()):
        ns = namespace(name)
        by_ns[ns][0] += 1
        by_ns[ns][1] += name in defined
        by_ns[ns][2] += name in have
        rows.append((mod, ns, 'module' if name in defined else '', 'host' if name in have else '', name))
    print(f'{len(wanted)} imported names, {sum(v[1] for v in by_ns.values())} defined by the modules given, '
          f'{sum(v[2] for v in by_ns.values())} named in --have')
    print(f'{"namespace":32} imports  in-modules  in-have')
    for ns, (n, d, h) in sorted(by_ns.items(), key=lambda kv: -kv[1][0]):
        print(f'{ns:32} {n:7} {d:11} {h:8}')
    if args.names:
        args.names.parent.mkdir(parents=True, exist_ok=True)
        args.names.write_text(''.join('\t'.join(r) + '\n' for r in rows), encoding='utf-8')


if __name__ == '__main__':
    main()
