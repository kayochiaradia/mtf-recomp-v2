"""Make a file stored as one zstd frame readable by offset: a block index, and the compressed blocks decoded once.

Why: the RomFS archive `42` (8.2 GB once decoded) is one zstd frame in the .nup. A zstd frame is a run of blocks:
raw blocks hold their bytes as they are, RLE blocks one byte repeated, compressed blocks need everything decoded
before them (their matches reach back into the window and they reuse earlier blocks' tables). Measured on Mario Tennis
Fever 1.1.1: almost every block is raw. So the frame is decoded once, front to back, and this records where each
block's bytes are: raw ones in place in the package, RLE ones as their byte, compressed ones in a side file that
holds only their decoded bytes. The runtime (runtime/sdk/fs/blob_zidx.c) then reads any range with positioned reads,
from any thread, without decoding anything.

Index file (little endian), written whole with an atomic replace:
  0x00  "MTFZIDX1"
  0x08  u32 format version (1), u32 record size (24)
  0x10  u64 frame offset in the source, u64 frame size (stored bytes)
  0x20  u64 decoded size, u64 record count
  0x30  u64 side file size, u64 source file size
  0x40  u64 offset of the source path (UTF-8, u32 length first) in this file
  0x48  records, sorted by decoded offset, each:
        u64 decoded offset, u64 location, u32 decoded size, u32 kind
        kind 0 raw: location = offset in the source; 1 rle: location = the byte; 2 side: location = offset in the side
        file. Neighbouring compressed blocks are one side record, neighbouring RLE blocks of one byte one rle record.
  then the source path.
The side file is the index's path with `.side` in place of its suffix.

Usage: uv run python tools/prepare/zstd_index.py build SOURCE FRAME_OFFSET FRAME_SIZE INDEX [--expect-size N]
           (normally run by tools/prepare/romfs.py for each RomFS file stored as a large zstd frame)
       uv run python tools/prepare/zstd_index.py verify INDEX [--samples N] [--hash OFF:LEN ...]
           decodes the frame again and compares N random ranges read through the index with it; --hash prints the
           SHA-256 of ranges read through the index (to compare with the runtime's --bench-romfs)
Needs Python 3.14 (`compression.zstd`) for the compressed blocks.
"""

from __future__ import annotations

import argparse
import hashlib
import os
import struct
import sys
import time
from collections.abc import Callable
from dataclasses import dataclass
from pathlib import Path

# doc: docs/dev/reference/archive-42.md#the-block-index

MAGIC = b"MTFZIDX1"
VERSION = 1
HEADER = struct.Struct("<8sIIQQQQQQQ")  # 0x48 bytes
RECORD = struct.Struct("<QQII")  # 24 bytes
RAW, RLE, SIDE = 0, 1, 2
FRAME_MAGIC = 0xFD2FB528
READ_CHUNK = 64 << 20
BLOCK_MAX = 128 << 10  # zstd's largest block (Block_Maximum_Size)
Progress = Callable[[int, int], None]


class ZstdIndexError(ValueError):
    """The frame is not one this reader can index (not zstd, cut short, damaged), or an index file is not valid."""


@dataclass
class Index:
    frame_off: int
    frame_size: int
    size: int  # decoded
    side_size: int
    source_size: int
    source: str
    records: list[tuple[int, int, int, int]]  # (decoded offset, location, size, kind)
    blocks: tuple[int, int, int] = (0, 0, 0)  # the frame's raw, RLE and compressed blocks (known after build only)


def describe_blocks(idx: Index) -> str:
    raw, rle, comp = idx.blocks
    return f"frame blocks: {raw} raw, {rle} RLE, {comp} compressed"


def side_path(index: Path) -> Path:
    return index.with_suffix(".side")


def _zstd():
    try:
        from compression import zstd
    except ImportError:
        raise ZstdIndexError(
            "compressed zstd blocks need Python 3.14 or newer (`compression.zstd`): use `uv run`"
        ) from None
    return zstd


def frame_header(head: bytes) -> tuple[int, int, bool]:
    """(header size, decoded size or -1 when the frame does not say, content checksum present) of a zstd frame."""
    if len(head) < 6 or struct.unpack_from("<I", head)[0] != FRAME_MAGIC:
        raise ZstdIndexError("not a zstd frame (magic 0xFD2FB528 missing)")
    fhd = head[4]
    fcs_flag, single, checksum, dict_flag = fhd >> 6, fhd >> 5 & 1, bool(fhd >> 2 & 1), fhd & 3
    if fhd >> 3 & 1:
        raise ZstdIndexError("zstd frame header has its reserved bit set")
    did = (0, 1, 2, 4)[dict_flag]
    fcs = (1 if single else 0, 2, 4, 8)[fcs_flag]
    n = 5 + (0 if single else 1) + did
    if len(head) < n + fcs:
        raise ZstdIndexError("zstd frame header is cut short")
    if dict_flag and int.from_bytes(head[n - did : n], "little"):
        raise ZstdIndexError("the frame needs a zstd dictionary, which this reader does not have")
    size = int.from_bytes(head[n : n + fcs], "little") if fcs else -1
    if fcs == 2:
        size += 256
    return n + fcs, size, checksum


class _Reader:
    """Sequential reads of [start, end) of a file in large chunks."""

    def __init__(self, f, start: int, end: int):
        self.f, self.pos, self.end = f, start, end
        self.buf, self.at = b"", start  # buf holds [at, at + len(buf))

    def take(self, n: int) -> bytes:
        if self.pos + n > self.end:
            raise ZstdIndexError(f"the zstd frame is cut short at {self.pos:#x} (wanted {n} more bytes)")
        if self.pos + n > self.at + len(self.buf):
            keep = self.buf[self.pos - self.at :]
            self.f.seek(self.at + len(self.buf))
            more = self.f.read(max(READ_CHUNK, n - len(keep)))
            self.buf, self.at = keep + more, self.pos
            if self.pos + n > self.at + len(self.buf):
                raise ZstdIndexError("the source file ends inside the zstd frame")
        out = self.buf[self.pos - self.at : self.pos - self.at + n]
        self.pos += n
        return out


def _add(records: list, off: int, loc: int, size: int, kind: int) -> None:
    """Appends a record, joining it to the previous one when both are side bytes in sequence or one RLE byte."""
    if records:
        o, at, s, k = records[-1]
        if k == kind == SIDE and at + s == loc or k == kind == RLE and at == loc:
            records[-1] = (o, at, s + size, k)
            return
    records.append((off, loc, size, kind))


def _scan(src: Path, frame_off: int, frame_size: int, side, progress: Progress | None) -> tuple[list, int, int, list]:
    """Decodes the frame once; returns (records, decoded size, side size, [raw, RLE, compressed block counts]). Raw
    block bytes pass through the decoder too (later compressed blocks match into them), but only compressed blocks'
    output is kept."""
    zstd = _zstd()
    dec = zstd.ZstdDecompressor(options={zstd.DecompressionParameter.window_log_max: 31})
    records: list[tuple[int, int, int, int]] = []
    out = side_off = 0
    blocks = [0, 0, 0]
    with open(src, "rb") as f:
        r = _Reader(f, frame_off, frame_off + frame_size)
        head = r.take(min(18, frame_size))
        hsize, declared, checksum = frame_header(head)
        r.pos = frame_off + hsize
        dec.decompress(head[:hsize])
        last = False
        while not last:
            bh = r.take(3)
            v = bh[0] | bh[1] << 8 | bh[2] << 16
            last, btype, bsize = bool(v & 1), v >> 1 & 3, v >> 3
            if btype == 3:
                raise ZstdIndexError(f"reserved zstd block type at {r.pos - 3:#x} (damaged frame)")
            body_at = r.pos
            body = r.take(1 if btype == 1 else bsize)
            got = dec.decompress(bh + body)
            blocks[btype] += 1
            if btype == 0:
                if got != body:
                    raise ZstdIndexError(f"raw block at {body_at:#x} decodes to other bytes")
                _add(records, out, body_at, bsize, RAW)
            elif btype == 1:
                if len(got) != bsize:
                    raise ZstdIndexError(f"RLE block at {body_at:#x} decodes to {len(got)} bytes, not {bsize}")
                _add(records, out, body[0], bsize, RLE)
            else:
                if len(got) > BLOCK_MAX:
                    raise ZstdIndexError(f"compressed block at {body_at:#x} decodes to {len(got)} bytes")
                side.write(got)
                _add(records, out, side_off, len(got), SIDE)
                side_off += len(got)
            out += len(got)
            if progress:
                progress(r.pos - frame_off, frame_size)
        if checksum:
            dec.decompress(r.take(4))  # the decoder checks the frame's XXH64 against everything it decoded
        if not dec.eof:
            raise ZstdIndexError("the zstd frame does not end after its last block (damaged frame)")
        if r.pos != frame_off + frame_size:
            raise ZstdIndexError(f"{frame_off + frame_size - r.pos} bytes follow the zstd frame in its entry")
    if declared >= 0 and declared != out:
        raise ZstdIndexError(f"the frame says {declared} decoded bytes, its blocks make {out}")
    return records, out, side_off, blocks


def build(src: Path, frame_off: int, frame_size: int, index: Path, expect_size: int | None = None,
          progress: Progress | None = None) -> Index:  # fmt: skip
    """Decodes the frame at [frame_off, frame_off + frame_size) of src once and writes index and its side file."""
    src = Path(src).resolve()
    index = Path(index)
    index.parent.mkdir(parents=True, exist_ok=True)
    side = side_path(index)
    tmp_side = side.with_name(side.name + ".tmp")
    with open(tmp_side, "wb") as sf:
        records, size, side_size, blocks = _scan(src, frame_off, frame_size, sf, progress)
        sf.flush()
        os.fsync(sf.fileno())
    if expect_size is not None and size != expect_size:
        tmp_side.unlink()
        raise ZstdIndexError(f"the frame decodes to {size} bytes; this version's file has {expect_size}")
    os.replace(tmp_side, side)
    idx = Index(frame_off, frame_size, size, side_size, src.stat().st_size, str(src), records, tuple(blocks))
    write(idx, index)
    return idx


def write(idx: Index, path: Path) -> None:
    body = b"".join(RECORD.pack(*r) for r in idx.records)
    name = idx.source.encode("utf-8")
    path_at = HEADER.size + len(body)
    head = HEADER.pack(MAGIC, VERSION, RECORD.size, idx.frame_off, idx.frame_size, idx.size, len(idx.records),
                       idx.side_size, idx.source_size, path_at)  # fmt: skip
    tmp = path.with_name(path.name + ".tmp")
    with open(tmp, "wb") as f:
        f.write(head + body + struct.pack("<I", len(name)) + name)
        f.flush()
        os.fsync(f.fileno())
    os.replace(tmp, path)


def read(path: Path) -> Index:
    raw = Path(path).read_bytes()
    if len(raw) < HEADER.size or raw[:8] != MAGIC:
        raise ZstdIndexError(f"{path} is not a zstd block index")
    _, ver, rsize, foff, fsize, size, n, side_size, source_size, path_at = HEADER.unpack_from(raw)
    if ver != VERSION or rsize != RECORD.size or HEADER.size + n * rsize != path_at or path_at + 4 > len(raw):
        raise ZstdIndexError(f"{path}: an index of another format or a damaged one")
    (ln,) = struct.unpack_from("<I", raw, path_at)
    source = raw[path_at + 4 : path_at + 4 + ln].decode("utf-8")
    records = [RECORD.unpack_from(raw, HEADER.size + i * rsize) for i in range(n)]
    return Index(foff, fsize, size, side_size, source_size, source, records)


def is_current(index: Path, src: Path, frame_off: int, frame_size: int, expect_size: int | None = None) -> bool:
    """The index and its side file exist and describe this frame of this source (by path, size and place)."""
    try:
        idx = read(index)
        side_ok = side_path(index).stat().st_size == idx.side_size
    except (OSError, ZstdIndexError):
        return False
    src = Path(src).resolve()
    return (side_ok and idx.source == str(src) and idx.source_size == src.stat().st_size and idx.frame_off == frame_off
            and idx.frame_size == frame_size and (expect_size is None or idx.size == expect_size))  # fmt: skip


def read_range(idx: Index, side: Path, off: int, n: int) -> bytes:
    """[off, off + n) of the decoded file through the index (the runtime's reader, in Python, for tests and checks)."""
    import bisect

    if off < 0 or n < 0 or off + n > idx.size:
        raise ZstdIndexError(f"[{off:#x}, +{n:#x}) is outside the decoded {idx.size:#x} bytes")
    starts = [r[0] for r in idx.records]
    out = bytearray()
    i = max(0, bisect.bisect_right(starts, off) - 1)
    with open(idx.source, "rb") as fs, open(side, "rb") as fd:
        while len(out) < n:
            o, loc, size, kind = idx.records[i]
            a = off + len(out) - o
            take = min(size - a, n - len(out))
            if kind == RLE:
                out += bytes([loc]) * take
            else:
                f = fs if kind == RAW else fd
                f.seek(loc + a)
                out += f.read(take)
            i += 1
    return bytes(out)


def verify(index: Path, samples: int, seed: int = 1) -> int:
    """Decodes the frame the index describes, front to back, and compares `samples` random ranges (up to 1 MiB) read
    through the index with the decoded bytes. Returns the number of ranges compared; raises on a difference."""
    import random

    idx = read(index)
    rng = random.Random(seed)
    ranges = sorted((o, min(n, idx.size - o)) for o, n in
                    ((rng.randrange(idx.size), rng.randrange(1, 1 << 20)) for _ in range(samples)))  # fmt: skip
    side = side_path(index)
    zstd = _zstd()
    dec = zstd.ZstdDecompressor(options={zstd.DecompressionParameter.window_log_max: 31})
    window = bytearray()  # decoded bytes from window_at on
    window_at = done = 0
    with open(idx.source, "rb") as f:
        f.seek(idx.frame_off)
        left = idx.frame_size
        while ranges and left:
            chunk = f.read(min(READ_CHUNK, left))
            left -= len(chunk)
            window += dec.decompress(chunk)
            end = window_at + len(window)
            while ranges and ranges[0][0] + ranges[0][1] <= end:
                o, n = ranges.pop(0)
                if read_range(idx, side, o, n) != bytes(window[o - window_at : o - window_at + n]):
                    raise ZstdIndexError(f"[{o:#x}, +{n:#x}) read through the index differs from the decoded frame")
                done += 1
            keep = min(ranges[0][0], end) if ranges else end
            del window[: keep - window_at]
            window_at = keep
    if ranges:
        raise ZstdIndexError("the frame ended before every range was compared")
    return done


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    b = sub.add_parser("build", help="decode the frame once and write the index and its side file")
    b.add_argument("source", type=Path)
    b.add_argument("frame_offset", type=lambda s: int(s, 0))
    b.add_argument("frame_size", type=lambda s: int(s, 0))
    b.add_argument("index", type=Path)
    b.add_argument("--expect-size", type=lambda s: int(s, 0))
    v = sub.add_parser("verify", help="compare ranges read through the index with the frame decoded again")
    v.add_argument("index", type=Path)
    v.add_argument("--samples", type=int, default=200)
    v.add_argument("--hash", action="append", default=[], metavar="OFF:LEN")
    args = ap.parse_args(argv)
    t0 = time.monotonic()
    if args.cmd == "verify":
        try:
            idx = read(args.index)
            for h in args.hash:
                o, n = (int(x, 0) for x in h.split(":"))
                digest = hashlib.sha256(read_range(idx, side_path(args.index), o, n)).hexdigest()
                print(f"zstd_index: sha256 of [{o:#x}, +{n:#x}) = {digest}")
            n = verify(args.index, args.samples) if args.samples else 0
        except (OSError, ValueError) as e:
            print(f"zstd_index: {e}", file=sys.stderr)
            return 1
        took = time.monotonic() - t0
        print(f"zstd_index: {n} random ranges read through the index match the decoded frame ({took:.1f} s)")
        return 0
    try:
        idx = build(args.source, args.frame_offset, args.frame_size, args.index, args.expect_size)
    except (OSError, ZstdIndexError) as e:
        print(f"zstd_index: {e}", file=sys.stderr)
        return 2
    kinds = [sum(1 for r in idx.records if r[3] == k) for k in (RAW, RLE, SIDE)]
    print(f"zstd_index: {idx.size} bytes in {len(idx.records)} records ({kinds[0]} raw, {kinds[1]} rle, "
          f"{kinds[2]} side), {describe_blocks(idx)}, side file {idx.side_size} bytes, "
          f"{time.monotonic() - t0:.1f} s")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
