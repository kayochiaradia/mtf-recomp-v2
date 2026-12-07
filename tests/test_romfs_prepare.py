"""Tests for tools/prepare/romfs.py: the RomFS image's tables (read back by an independent reader, the way the SDK
looks a path up), the map the runtime serves the storage from, and the step's key. No game files: a folder copy and
a synthetic .nup built with tools/prepare/nup.py's own `pack`.
"""

import importlib.util
import struct
import tempfile
import unittest
from pathlib import Path

import _fake  # noqa: F401  (puts recomp/ and tools/prepare/ on sys.path)
import nup
from _load import load
from gamesource import GameSource

romfs = load("tools/prepare/romfs.py", "romfs_prepare")
zstd_index = romfs.zstd_index

HAS_ZSTD = importlib.util.find_spec("compression.zstd") is not None
EMPTY = 0xFFFFFFFF


class Image:
    """A RomFS image put together from map.tsv the way runtime/sdk/fs/romfs.c serves it, and a path lookup through
    the hash tables as the SDK's reader does it."""

    def __init__(self, out: Path):
        lines = (out / "map.tsv").read_text(encoding="utf-8").splitlines()
        assert lines[0] == romfs.MAP_HEADER
        self.size = int(lines[1].split("\t")[1], 0)
        self.data = bytearray(self.size)
        self.pieces = []
        for line in lines[2:]:
            off, size, kind, src_off, src, path = line.split("\t")
            off, size, src_off = int(off, 0), int(size, 0), int(src_off, 0)
            self.pieces.append((off, size, kind, path))
            if kind == "unread":
                continue
            if kind == "zidx":  # through its block index, as runtime/sdk/fs/blob_zidx.c reads it
                idx = zstd_index.read(out / src)
                self.data[off : off + size] = zstd_index.read_range(idx, zstd_index.side_path(out / src), src_off, size)
                continue
            source = out / src if kind in ("meta", "side") else Path(src)
            with source.open("rb") as f:
                f.seek(src_off)
                self.data[off : off + size] = f.read(size)
        (self.hs, self.dho, self.dhs, self.dto, self.dts, self.fho, self.fhs, self.fto, self.fts, self.fdo) = (
            struct.unpack_from("<10Q", self.data, 0)
        )

    def find_dir(self, parent: int, name: bytes) -> int:
        n = self.dhs // 4
        o = struct.unpack_from("<I", self.data, self.dho + 4 * (romfs.path_hash(parent, name) % n))[0]
        while o != EMPTY:
            p, _, _, _, nxt, ln = struct.unpack_from("<6I", self.data, self.dto + o)
            if p == parent and bytes(self.data[self.dto + o + 0x18 : self.dto + o + 0x18 + ln]) == name:
                return o
            o = nxt
        raise KeyError(name)

    def file(self, path: str) -> bytes:
        parts = path.split("/")
        d = 0
        for part in parts[:-1]:
            d = self.find_dir(d, part.encode())
        name = parts[-1].encode()
        n = self.fhs // 4
        o = struct.unpack_from("<I", self.data, self.fho + 4 * (romfs.path_hash(d, name) % n))[0]
        while o != EMPTY:
            p, _, off, size, nxt, ln = struct.unpack_from("<IIQQII", self.data, self.fto + o)
            if p == d and bytes(self.data[self.fto + o + 0x20 : self.fto + o + 0x20 + ln]) == name:
                start = self.fdo + off
                return bytes(self.data[start : start + size])
            o = nxt
        raise KeyError(path)


class HashTests(unittest.TestCase):
    def test_bucket_counts(self):
        self.assertEqual([romfs.bucket_count(n) for n in (0, 1, 2, 3, 4, 18, 19, 20)], [3, 3, 3, 3, 5, 19, 19, 23])

    def test_path_hash(self):
        # parent ^ 123456789, then per byte: rotate right by 5, xor the byte
        h = 0 ^ 123456789
        for b in b"ab":
            h = ((h >> 5) | (h << 27)) & 0xFFFFFFFF
            h ^= b
        self.assertEqual(romfs.path_hash(0, b"ab"), h)
        self.assertEqual(romfs.path_hash(0, b""), 123456789)


class FolderTests(unittest.TestCase):
    FILES = {
        ".nrr/nrr.nrr": b"NRR0" + bytes(range(60)),
        "42": b"archive" * 10,
        "a/b/c.txt": b"deep",
        "a/d.bin": bytes(17),
        "z": b"",
    }

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = Path(self.tmp.name)
        self.src_dir = self.dir / "romfs"
        for rel, data in self.FILES.items():
            p = self.src_dir / rel
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_bytes(data)
        self.source = GameSource("folder", self.dir, romfs_dirs=[self.src_dir])
        self.out = self.dir / "out"

    def tearDown(self):
        self.tmp.cleanup()

    def test_every_file_is_found_through_the_tables(self):
        r = romfs.write(self.source, self.out)
        self.assertFalse(r["skipped"])
        img = Image(self.out)
        self.assertEqual(img.size, r["image_size"])
        self.assertEqual(img.hs, romfs.HEADER_SIZE)
        self.assertEqual(img.fdo, romfs.DATA_OFFSET)
        for rel, data in self.FILES.items():
            with self.subTest(path=rel):
                self.assertEqual(img.file(rel), data)

    def test_file_data_is_aligned_and_in_path_order(self):
        romfs.write(self.source, self.out)
        files = [p for p in Image(self.out).pieces if p[2] == "file"]
        self.assertEqual([p[3] for p in files], sorted(self.FILES))
        for off, _, _, path in files:
            with self.subTest(path=path):
                self.assertEqual((off - romfs.DATA_OFFSET) % romfs.FILE_ALIGN, 0)

    def test_an_unchanged_copy_is_skipped(self):
        romfs.write(self.source, self.out)
        self.assertTrue(romfs.write(self.source, self.out)["skipped"])
        self.assertFalse(romfs.write(self.source, self.out, force=True)["skipped"])
        (self.src_dir / "z").write_bytes(b"now longer")
        self.assertFalse(romfs.write(self.source, self.out)["skipped"])


@unittest.skipUnless(HAS_ZSTD, "compression.zstd (Python 3.14) is missing")
class PackageTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = Path(self.tmp.name)
        root = self.dir / "game"
        files = {"exefs/main": b"\0" * 64, "romfs/.nrr/nrr.nrr": b"NRR0" + bytes(200), "romfs/42": b"big" * 100,
                 "romfs/raw.bin": b"raw bytes"}  # fmt: skip
        for rel, data in files.items():
            p = root / rel
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_bytes(data)
        self.pkg = self.dir / "game.nup"
        nup.pack(root, self.pkg, 0x0400D4201C6EA000, 0, compress={"romfs/.nrr/nrr.nrr", "romfs/42"})
        self.source = GameSource("nup", self.pkg, nup=nup.Nup(self.pkg))
        self.out = self.dir / "out"

    def tearDown(self):
        self.tmp.cleanup()

    @unittest.skipUnless(HAS_ZSTD, "needs Python 3.14's compression.zstd")
    def test_raw_in_place_small_zstd_decoded_big_zstd_indexed(self):
        old = romfs.SIDE_MAX
        romfs.SIDE_MAX = 250   # the NRR (204 bytes) is decoded, the archive (300) gets a block index
        try:
            romfs.write(self.source, self.out)
        finally:
            romfs.SIDE_MAX = old
        img = Image(self.out)
        kinds = {p[3]: p[2] for p in img.pieces}
        self.assertEqual(kinds[".nrr/nrr.nrr"], "side")
        self.assertEqual(kinds["42"], "zidx")
        self.assertEqual(kinds["raw.bin"], "package")
        self.assertEqual(img.file(".nrr/nrr.nrr"), b"NRR0" + bytes(200))
        self.assertEqual(img.file("raw.bin"), b"raw bytes")
        self.assertEqual(img.file("42"), b"big" * 100)
        self.assertTrue(zstd_index.side_path(self.out / "files" / "1.zidx").is_file())
        self.assertTrue(romfs.indexes_current(self.source, self.out, romfs.romfs_files(self.source)))
        romfs.SIDE_MAX = 250
        try:   # unchanged: skipped, the index kept
            before = (self.out / "files" / "1.zidx").stat().st_mtime_ns
            romfs.write(self.source, self.out)
            self.assertEqual((self.out / "files" / "1.zidx").stat().st_mtime_ns, before)
        finally:
            romfs.SIDE_MAX = old


if __name__ == "__main__":
    unittest.main()
