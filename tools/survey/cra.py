"""Reads the files inside the archive `42` (magic `CRA.`) the way the game's NRO does: its file table, its names, and
each file's 16-byte block scrambling, checked by the game's own per-file checksum.

Why: `42` holds all 8,671 of the game's files (movies, sounds, models, shaders), and nothing in the RomFS lists them:
the table is compiled into the NRO's read-only data. Measuring the movies' codecs (decision 0009) and counting the
game's shaders statically both need the files. The format is described in nxnative's `dm/gfx/tools/cra.py` (facts
only: this is our own implementation, `docs/research/nxnative-movies-and-cra.md`); every file read is checked against
the checksum the game keeps for it, so a wrong key or layout never passes silently.

The layout (Mario Tennis Fever 1.1.1, read from the NRO's reader):
- the table: one i16 per file, then 18-byte records at `table + i16[i] + 18 * i + 2 * count`: +0 u16 how many records
  back the record holding the path's prefix is, +2 u8 the prefix's length, +3 i8 a suffix's index (-1: none), +4 u32
  size ^ 0xff00ff00, +8 u40 offset ^ 0xff00ff00ff, +0xd the rest of the path up to a zero byte. A character is stored
  as `(i - c) & 0x7f`, i the index of the record holding it; `$` in a path element stands for the element before it;
- after the table, one u32 checksum per file; the suffixes are a table of pointers in the data segment;
- each file is scrambled in 16-byte blocks from its own start with a 32-bit key made from the first (up to) 4
  characters of its last path element (up to the first `.` or `_`) through CRC-32 steps; the key's low 3 bits pick
  one of 8 variants (CRC-32 or CRC-32C, which word is the source, the output word order). The checksum is the high
  and low word, xored, of the 64-bit sum of one word of each block.

Most files are NARC containers (the DS's format: sections BTAF, the members' offsets, and GMIF, their bytes), and each
member is packed by the kind its first bytes name (`unpack`): `MMMM` chunks each packed by its own kind, `0x94` an LZ4
block, `Z\0\0\0` a zstd frame, `0x50`/`0x60` an LZ of the game's own (`camelot_lz`), `0x70`/`0x80` stored, `0x00` to
`0x30` zlib or deflate; anything else is the member itself. Inside are FRES models, FSHA and BNSH shader banks, BNTX
textures, VFXB effects, SARC archives. These formats are nxnative's notes (`dm/gfx/tools/cra.py`, facts only), checked
here on the game's files (tests/test_cra_members.py has synthetic ones).

Usage:
  uv run python tools/survey/cra.py list [--game-dir build/game/1.1.1]            every file: index, size, offset, path
  uv run python tools/survey/cra.py extract PATH... --out build/cra               files written out, checked
  uv run python tools/survey/cra.py verify [--limit N]                            every file's checksum
  uv run python tools/survey/cra.py reads build/logs/<run>.log                    the files a run read, in order
    (a run with --trace-ipc 1 logs each RomFS read; each file is named once, at its first read, with the time)
"""

from __future__ import annotations

import argparse
import bisect
import re
import struct
import sys
import time
import zlib
from dataclasses import dataclass
from pathlib import Path

import numpy as np
from compression import zstd

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'tools' / 'prepare'))
sys.path.insert(0, str(ROOT / 'recomp'))
import zstd_index  # noqa: E402
from nso import NsoError, lz4_block_decompress  # noqa: E402

SIZE_MASK = 0xFF00FF00
OFFSET_MASK = 0xFF00FF00FF
RECORD = 18
VARIANTS = (0x11111111, 0x22222223, 0x33333333, 0x44444445, 0x55555555, 0x66666667, 0x77777777, 0x88888889)
M64 = (1 << 64) - 1


class CraError(ValueError):
    """The NRO has no file table this reader knows, or a file does not pass the game's checksum."""


def _crc_tables(poly: int) -> np.ndarray:
    """8 x 256 tables for an 8-byte CRC step (slicing by 8), reflected polynomial `poly`."""
    t = np.zeros((8, 256), dtype=np.uint64)
    for i in range(256):
        c = i
        for _ in range(8):
            c = (c >> 1) ^ (poly if c & 1 else 0)
        t[0, i] = c
    for k in range(1, 8):
        for i in range(256):
            prev = int(t[k - 1, i])
            t[k, i] = (prev >> 8) ^ int(t[0, prev & 0xFF])
    return t


CRC32 = _crc_tables(0xEDB88320)
CRC32C = _crc_tables(0x82F63B78)


def crc32x(tables: np.ndarray, acc, data):
    """AArch64's CRC32X / CRC32CX on 64-bit data: no inversion before or after. Works on ints or uint64 arrays."""
    x = np.asarray(acc, dtype=np.uint64) ^ np.asarray(data, dtype=np.uint64)
    out = np.zeros_like(x)
    for k in range(8):
        out ^= tables[7 - k][(x >> np.uint64(8 * k)) & np.uint64(0xFF)]
    return out


def _le(s: bytes) -> int:
    return int.from_bytes(s, 'little')


def key_of(path: str) -> int:
    """A file's 32-bit scrambling key, from the first up to 4 characters of its last element (to a '.' or '_')."""
    last = path.rsplit('/', 1)[-1]
    cut = min([i for i in (last.find('.'), last.find('_')) if i >= 0] + [4])
    stem = int.from_bytes(last[:cut].encode('latin1'), 'big')
    k = int(crc32x(CRC32, stem, _le(b'UseUrSk1')))
    salt = int(crc32x(CRC32, crc32x(CRC32, 0xFFFFFFFF, _le(b'Nintendo')), _le(b'/CAMELOT')))
    return (salt ^ int(crc32x(CRC32, k, _le(b'lls4G00d'))) ^ 0x02052636) & 0xFFFFFFFF


def unscramble(key: int, raw: bytes) -> tuple[bytes, int]:
    """The plain bytes of whole 16-byte blocks and the file's checksum over them."""
    n = len(raw) // 16
    q = np.frombuffer(raw, dtype='<u8', count=2 * n).reshape(n, 2)
    v = key & 7
    tables = CRC32C if v & 4 else CRC32
    mul = np.uint64((((key & 0xFFFFFFFE) ^ VARIANTS[v]) << 32 | 1) & M64)
    src, other = (1, 0) if v & 2 else (0, 1)
    first, second = (1, 0) if v & 1 else (0, 1)
    s = q[:, src]
    with np.errstate(over='ignore'):
        m = crc32x(tables, 0, s ^ np.uint64(key)) * mul
    e = q[:, other] ^ (m >> np.uint64(3))
    out = np.empty((n, 2), dtype='<u8')
    out[:, first] = ~(m ^ (s << np.uint64(32)))
    out[:, second] = e
    total = int(e.sum(dtype=np.uint64)) if n else 0   # numpy sums uint64 modulo 2^64
    return out.tobytes(), ((total >> 32) ^ total) & 0xFFFFFFFF


@dataclass(frozen=True)
class Entry:
    index: int
    path: str
    size: int
    offset: int
    checksum: int


def _adrp_add(w: tuple, i: int, reg: int) -> int | None:
    """The address `adrp reg; add reg, reg` builds at instructions i, i + 1 (the image's offsets), or None."""
    a, b = w[i], w[i + 1]
    if a & 0x9F00001F != 0x90000000 | reg or b & 0xFFC003FF != 0x91000000 | reg << 5 | reg:
        return None
    hi = (a >> 5 & 0x7FFFF) << 2 | (a >> 29 & 3)
    if hi & 1 << 20:
        hi -= 1 << 21
    return (i * 4 & ~0xFFF) + (hi << 12) + (b >> 10 & 0xFFF)


class Table:
    """The file table compiled into the game's NRO."""

    def __init__(self, nro: bytes):
        if nro[0x10:0x14] != b'NRO0':
            raise CraError('not an NRO')
        self.d = nro
        text_end = struct.unpack_from('<I', nro, 0x24)[0] & ~3
        w = struct.unpack_from(f'<{text_end // 4}I', nro)
        self.table, self.count, self.sums, self.suffixes = self._find(w)

    @staticmethod
    def _find(w: tuple) -> tuple[int, int, int, int | None]:
        table = sums = suffixes = None
        count = 0
        for i in range(3, len(w) - 3):
            c = w[i]
            # mov wT, #18; ldrsh wX, [xA, wI, sxtw #1]; madd; mov wN, #(2 * count): the record lookup
            if (table is None and c & 0xFFE0FC00 == 0x78E0D800 and w[i - 1] & 0xFFFFFFE0 == 0x52800240
                    and w[i + 1] & 0xFFE08000 == 0x1B000000 and w[i + 2] & 0xFFE00000 == 0x52800000):
                a = _adrp_add(w, i - 3, c >> 5 & 31)
                if a is not None:
                    table, count = a, (w[i + 2] >> 5 & 0xFFFF) // 2
            # mov xN, #0x7355; movk xN, #0x5565, lsl #16 ('UseU'): the read's completion, after the checksums' address
            elif sums is None and c & 0xFFFFFFE0 == 0xD28E6AA0 and w[i + 1] & 0xFFFFFFE0 == 0xF2AAACA0:
                for k in range(i - 3, i):
                    for reg in range(31):
                        a = _adrp_add(w, k, reg)
                        if a is not None:
                            sums = a
        # ldrsb w, [x, #3]; tbnz; and x, x, #0xff; adrp; add; ldr x, [x, x, lsl #3]: a record's suffix
        for i in range(len(w) - 6):
            if (w[i] & 0xFFFFFC00 == 0x39C00C00 and w[i + 1] & 0xFF000000 == 0x37000000
                    and w[i + 2] & 0xFFFFFC00 == 0x92401C00 and w[i + 5] & 0xFFE0FC00 == 0xF8607800):
                for reg in range(31):
                    a = _adrp_add(w, i + 3, reg)
                    if a is not None:
                        suffixes = a
        if table is None or sums is None:
            raise CraError('this NRO has no CRA file table of the known layout')
        return table, count, sums, suffixes

    def record(self, i: int) -> int:
        return self.table + struct.unpack_from('<h', self.d, self.table + 2 * i)[0] + RECORD * i + 2 * self.count

    def _chars(self, holder: int, at: int, n: int | None = None) -> bytearray:
        out = bytearray()
        while (n is None or len(out) < n) and self.d[at]:
            out.append((holder - self.d[at]) & 0x7F)
            at += 1
        return out

    def name(self, i: int) -> str:
        d = self.d
        r = self.record(i)
        need = d[r + 2]
        path = bytearray(need)
        k, rk = i, r
        while need:   # the prefix lies in earlier records, each giving the part past its own prefix
            k -= struct.unpack_from('<H', d, rk)[0]
            rk = self.record(k)
            have = min(need, d[rk + 2])
            path[have:need] = self._chars(k, rk + 0xD, need - have)
            need = have
        path += self._chars(i, r + 0xD)
        sfx = d[r + 3]
        if sfx < 0x80 and self.suffixes is not None:
            path += self._chars(sfx, struct.unpack_from('<Q', d, self.suffixes + 8 * sfx)[0])
        parts: list[str] = []
        for p in path.decode('latin1').split('/'):
            parts.append(p.replace('$', parts[-1]) if parts else p)
        return '/'.join(parts)

    def entries(self) -> list[Entry]:
        out = []
        for i in range(self.count):
            r = self.record(i)
            size = struct.unpack_from('<I', self.d, r + 4)[0] ^ SIZE_MASK
            if not size:
                continue   # the first record is empty
            off = (struct.unpack_from('<Q', self.d, r + 8)[0] & 0xFFFFFFFFFF) ^ OFFSET_MASK
            out.append(Entry(i, self.name(i), size, off, struct.unpack_from('<I', self.d, self.sums + 4 * i)[0]))
        return out


class Archive:
    """`42` read through the RomFS block index (`tools/prepare/zstd_index.py`) and the NRO's table."""

    def __init__(self, game_dir: Path):
        romfs = game_dir / 'romfs'
        self.index_path = romfs / 'files' / self._zidx_name(romfs / 'map.tsv')
        self.image_offset = self._image_offset(romfs / 'map.tsv')
        self.index = zstd_index.read(self.index_path)
        self.side = zstd_index.side_path(self.index_path)
        nros = sorted((game_dir / 'nro').glob('*.nro'))
        if not nros:
            raise CraError(f'no captured NRO in {game_dir / "nro"}: run tools/build/build.py first')
        self.table = Table(nros[0].read_bytes())

    @staticmethod
    def _zidx_name(map_tsv: Path) -> str:
        for line in map_tsv.read_text(encoding='utf-8').splitlines():
            f = line.split('\t')
            if len(f) >= 6 and f[5] == '42' and f[2] == 'zidx':
                return Path(f[4]).name
        raise CraError(f'{map_tsv} names no zidx source for 42: run tools/prepare/romfs.py')

    @staticmethod
    def _image_offset(map_tsv: Path) -> int:
        """Where `42` starts in the RomFS image the game reads (the offsets of its IStorage reads)."""
        for line in map_tsv.read_text(encoding='utf-8').splitlines():
            f = line.split('\t')
            if len(f) >= 6 and f[5] == '42':
                return int(f[0], 16)
        raise CraError(f'{map_tsv} has no line for 42')

    def raw(self, off: int, n: int) -> bytes:
        return zstd_index.read_range(self.index, self.side, off, n)

    def head(self, e: Entry, n: int = 16) -> bytes:
        """The first n bytes (rounded up to blocks) of a file, unscrambled and not checked."""
        n = min((n + 15) & ~15, (e.size + 15) & ~15)
        return unscramble(key_of(e.path), self.raw(e.offset, n))[0][:min(n, e.size)]

    def read(self, e: Entry) -> bytes:
        plain, total = unscramble(key_of(e.path), self.raw(e.offset, (e.size + 15) & ~15))
        if total != e.checksum:
            raise CraError(f'{e.path}: checksum {total:#010x}, the game keeps {e.checksum:#010x}')
        return plain[:e.size]


def narc_members(d: bytes, where: str = 'NARC') -> list[bytes]:
    """The members of a NARC (header: magic, then at 0xc the u16 offset of the first section and the u16 section
    count; each section a magic and a u32 size; BTAF: u32 count at +8, then (start, end) pairs relative to GMIF's data,
    which starts 8 bytes into GMIF), each still packed."""
    if len(d) < 16 or d[:4] != b'NARC':
        raise CraError(f'{where}: not a NARC')
    at, n = struct.unpack_from('<HH', d, 0xC)
    sections: dict[bytes, tuple[int, int]] = {}
    for _ in range(n):
        if at < 16 or at + 8 > len(d):
            raise CraError(f'{where}: a NARC section header past the end')
        size = struct.unpack_from('<I', d, at + 4)[0]
        if size < 8 or at + size > len(d):
            raise CraError(f'{where}: a NARC section of {size} bytes at {at:#x}')
        sections[d[at:at + 4]] = (at, size)
        at += size
    if b'BTAF' not in sections or b'GMIF' not in sections:
        raise CraError(f'{where}: a NARC without BTAF or GMIF')
    fat, fat_size = sections[b'BTAF']
    image, image_size = sections[b'GMIF']
    count = struct.unpack_from('<I', d, fat + 8)[0] if fat_size >= 12 else 0
    if fat_size < 12 or count > (fat_size - 12) // 8:
        raise CraError(f'{where}: a NARC member table cut short')
    out = []
    for i in range(count):
        a, b = struct.unpack_from('<II', d, fat + 12 + 8 * i)
        if not a <= b <= image_size - 8:
            raise CraError(f'{where}: member {i} past the end of GMIF')
        out.append(d[image + 8 + a:image + 8 + b])
    return out


def camelot_lz(d: bytes, at: int) -> bytes:
    """The game's own LZ (member kinds 0x50 and 0x60): a flag byte, then 8 items, high bit first. A flag byte 0 is 8
    literals; otherwise its negation's bits say match (1) or literal (0). A match: two bytes lo, hi with the distance
    lo >> 4 | hi << 4 (0: the end) and the length lo & 0xf, which when 0 is a third byte + 0x10 and when 1 a little-
    endian u16 in two more bytes + 0x110."""
    out = bytearray()
    try:
        while at < len(d):
            flags = d[at]
            at += 1
            if not flags:
                out += d[at:at + 8]
                at += 8
                continue
            flags = -flags & 0xFF
            for bit in range(7, -1, -1):
                if not flags >> bit & 1:
                    out.append(d[at])
                    at += 1
                    continue
                lo, hi = d[at], d[at + 1]
                dist, n = lo >> 4 | hi << 4, lo & 0xF
                if not dist:
                    return bytes(out)
                if n == 0:
                    n, at = d[at + 2] + 0x10, at + 3
                elif n == 1:
                    n, at = (d[at + 2] | d[at + 3] << 8) + 0x110, at + 4
                else:
                    at += 2
                if dist > len(out):
                    raise CraError('an LZ match before the start')
                for _ in range(n):
                    out.append(out[-dist])
    except IndexError:
        raise CraError('an LZ stream cut short') from None
    return bytes(out)


def unpack(d: bytes, depth: int = 0) -> bytes:
    """A NARC member unpacked by the kind its first bytes name (the module docstring); else the member itself."""
    if not d:
        return d
    k = d[0]
    if d[:4] == b'MMMM':
        if depth > 8 or len(d) < 12:
            raise CraError('MMMM chunks nested too deep or cut short')
        n = struct.unpack_from('<I', d, 8)[0]
        if 12 + 4 * n > len(d):
            raise CraError('an MMMM chunk table past the end')
        at, parts = (12 + 4 * n + 15) & ~15, []
        for i in range(n):
            size = struct.unpack_from('<I', d, 12 + 4 * i)[0]
            if at + size > len(d):
                raise CraError(f'MMMM chunk {i} past the end')
            parts.append(unpack(d[at:at + size], depth + 1))
            at += (size + 15) & ~15
        return b''.join(parts)
    if k == 0x94 and len(d) >= 8:
        try:
            return lz4_block_decompress(d[8:], struct.unpack_from('<I', d, 4)[0])
        except NsoError as e:
            raise CraError(f'an LZ4 member: {e}') from None
    if d[:4] == b'Z\0\0\0' and len(d) >= 8:
        try:
            return zstd.decompress(d[8:])
        except zstd.ZstdError as e:
            raise CraError(f'a zstd member: {e}') from None
    if k == 0x50 and len(d) >= 8:
        return camelot_lz(d, 8)
    if k == 0x60 and len(d) >= 4:
        return camelot_lz(d, 4)
    if k in (0x70, 0x80) and len(d) >= 0x10:
        return d[0x10:]
    if k in (0x00, 0x10, 0x20, 0x30) and len(d) >= 0x10:
        try:
            return zlib.decompress(d[0x10:], -15 if k == 0x30 else 47)
        except zlib.error:
            return d   # a member that only starts with such a byte
    return d


READ_LINE = re.compile(r'^\[\s*([\d.]+)\]\s+\S+\s+fsp-srv: RomFS read (0x[0-9a-f]+)\+(0x[0-9a-f]+)', re.M)


def reads(log: str, files: list[Entry], image_offset: int) -> list[tuple[float, Entry, int]]:
    """(time of the first read, file, reads) for each file of `42` a run's log shows read, in first-read order. A read
    that spans files counts for each; reads outside `42` (the RomFS header, the NRR) are left out."""
    by_offset = sorted(files, key=lambda e: e.offset)
    starts = [e.offset for e in by_offset]
    seen: dict[int, list] = {}
    for m in READ_LINE.finditer(log):
        t, off, size = float(m.group(1)), int(m.group(2), 16) - image_offset, int(m.group(3), 16)
        if off + size <= 0:
            continue
        i = max(bisect.bisect_right(starts, max(off, 0)) - 1, 0)
        while i < len(by_offset) and by_offset[i].offset < off + size:
            e = by_offset[i]
            if e.offset + e.size > off:
                seen.setdefault(e.index, [t, e, 0])[2] += 1
            i += 1
    return [tuple(v) for v in sorted(seen.values(), key=lambda v: (v[0], v[1].offset))]


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split('\n\n')[0])
    ap.add_argument('--game-dir', type=Path, default=ROOT / 'build/game/1.1.1')
    sub = ap.add_subparsers(dest='cmd', required=True)
    sub.add_parser('list')
    x = sub.add_parser('extract')
    x.add_argument('paths', nargs='+')
    x.add_argument('--out', type=Path, default=ROOT / 'build/cra')
    v = sub.add_parser('verify')
    v.add_argument('--limit', type=int, default=0)
    r = sub.add_parser('reads')
    r.add_argument('log', type=Path)
    args = ap.parse_args(argv)
    try:
        arc = Archive(args.game_dir)
        files = arc.table.entries()
        if args.cmd == 'list':
            for e in files:
                print(f'{e.index}\t{e.size}\t{e.offset:#x}\t{e.path}')
        elif args.cmd == 'extract':
            by_path = {e.path: e for e in files}
            for p in args.paths:
                if p not in by_path:
                    raise CraError(f'{p}: not in the archive (cra.py list names them)')
                dst = args.out / p
                dst.parent.mkdir(parents=True, exist_ok=True)
                dst.write_bytes(arc.read(by_path[p]))
                print(f'{dst}')
        elif args.cmd == 'reads':
            for t, e, n in reads(args.log.read_text(encoding='utf-8', errors='replace'), files, arc.image_offset):
                print(f'{t:10.3f} s  {n:6d} reads  {e.size:12,d} bytes  {e.path}')
        else:
            t0, n, total = time.time(), 0, 0
            for e in files[:args.limit or None]:
                arc.read(e)
                n, total = n + 1, total + e.size
            print(f'{n} files, {total:,} bytes: every checksum matches ({time.time() - t0:.1f} s)')
    except (CraError, zstd_index.ZstdIndexError, OSError) as err:
        print(f'cra: {err}', file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
