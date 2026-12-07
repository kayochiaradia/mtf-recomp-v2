"""Tests for tools/prepare/zstd_index.py: a zstd frame put together here block by block (raw, RLE and a compressed
block taken from compression.zstd's own output), indexed, then read back by offset and compared with what the decoder
makes of the whole frame; staleness, verification, and frames the indexer must refuse. No game files.
"""

import importlib.util
import random
import struct
import tempfile
import unittest
from pathlib import Path

import _fake  # noqa: F401  (puts recomp/ and tools/prepare/ on sys.path)
from _load import load

HAS_ZSTD = importlib.util.find_spec("compression.zstd") is not None
zstd_index = load("tools/prepare/zstd_index.py", "zstd_index_test")

MAGIC = struct.pack("<I", 0xFD2FB528)
JUNK = b"junk before"  # the frame sits inside a larger file, as an entry of a .nup does


def block(btype: int, size: int, body: bytes, last: bool = False) -> bytes:
    v = int(last) | btype << 1 | size << 3
    return bytes((v & 0xFF, v >> 8 & 0xFF, v >> 16 & 0xFF)) + body


def compressed_block(data: bytes) -> bytes:
    """The first block of compression.zstd's frame for data, as it is (its matches stay inside data)."""
    from compression import zstd

    frame = zstd.compress(data)
    hsize, _, _ = zstd_index.frame_header(frame[:18])
    v = frame[hsize] | frame[hsize + 1] << 8 | frame[hsize + 2] << 16
    btype, bsize = v >> 1 & 3, v >> 3
    if btype != 2 or not v & 1:
        raise unittest.SkipTest("compression.zstd did not make one compressed block of the test data")
    return block(2, bsize, frame[hsize + 3 : hsize + 3 + bsize], last=True)


@unittest.skipUnless(HAS_ZSTD, "needs Python 3.14's compression.zstd")
class IndexTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = Path(self.tmp.name)
        rng = random.Random(4)
        self.raw = bytes(rng.randrange(256) for _ in range(300))
        self.text = b"the quick brown fox jumps over the lazy dog " * 60
        tail = compressed_block(self.text)
        decoded = len(self.raw) + 40 + 25 + len(self.text)
        # single segment, a 4-byte content size, no checksum
        self.frame = (MAGIC + bytes((0xA0,)) + struct.pack("<I", decoded) + block(0, 300, self.raw)
                      + block(1, 40, b"\x5a") + block(1, 25, b"\x5a") + tail)  # fmt: skip
        self.src = self.dir / "package.bin"
        self.src.write_bytes(JUNK + self.frame + b"after")
        self.index = self.dir / "out" / "42.zidx"

    def tearDown(self):
        self.tmp.cleanup()

    def expected(self) -> bytes:
        from compression import zstd

        return zstd.decompress(self.frame)

    def build(self, **kw):
        return zstd_index.build(self.src, len(JUNK), len(self.frame), self.index, **kw)

    def test_blocks_records_and_reads(self):
        idx = self.build()
        want = self.expected()
        self.assertEqual(want[:300], self.raw)
        self.assertEqual(idx.size, len(want))
        self.assertEqual(idx.blocks, (1, 2, 1))
        kinds = [r[3] for r in idx.records]
        self.assertEqual(kinds, [zstd_index.RAW, zstd_index.RLE, zstd_index.SIDE])  # the two RLE blocks are one record
        self.assertEqual(idx.records[0][1], len(JUNK) + 5 + 4 + 3)  # the raw bytes, in place in the package
        self.assertEqual(idx.records[1], (300, 0x5A, 65, zstd_index.RLE))
        side = zstd_index.side_path(self.index)
        self.assertEqual(side.read_bytes(), self.text)  # only the compressed block's bytes
        back = zstd_index.read(self.index)
        self.assertEqual(back.records, idx.records)
        self.assertEqual(back.source, str(self.src.resolve()))
        rng = random.Random(9)
        for _ in range(200):
            off = rng.randrange(len(want))
            n = rng.randrange(1, len(want) - off + 1)
            self.assertEqual(zstd_index.read_range(back, side, off, n), want[off : off + n])

    def test_current_and_verify(self):
        self.build()
        self.assertTrue(zstd_index.is_current(self.index, self.src.resolve(), len(JUNK), len(self.frame)))
        self.assertFalse(zstd_index.is_current(self.index, self.src.resolve(), len(JUNK), len(self.frame), 1))
        self.assertEqual(zstd_index.verify(self.index, 40), 40)
        self.src.write_bytes(JUNK + self.frame + b"after, longer")  # the package changed
        self.assertFalse(zstd_index.is_current(self.index, self.src.resolve(), len(JUNK), len(self.frame)))

    def test_refused_frames(self):
        with self.assertRaisesRegex(zstd_index.ZstdIndexError, "decodes to"):
            self.build(expect_size=5)
        self.assertFalse(zstd_index.side_path(self.index).exists())
        bad = bytearray(self.frame)
        bad[9] |= 0x06  # the first block's type becomes 3 (reserved)
        self.src.write_bytes(JUNK + bytes(bad))
        with self.assertRaisesRegex(zstd_index.ZstdIndexError, "reserved"):
            self.build()
        self.src.write_bytes(JUNK + self.frame[:-10])
        with self.assertRaises(zstd_index.ZstdIndexError):
            zstd_index.build(self.src, len(JUNK), len(self.frame) - 10, self.index)
        self.src.write_bytes(b"not zstd at all, not zstd at all")
        with self.assertRaises(zstd_index.ZstdIndexError):
            zstd_index.build(self.src, 0, 20, self.index)

    def test_damaged_index_is_refused(self):
        self.build()
        data = bytearray(self.index.read_bytes())
        data[:8] = b"NOTANIDX"
        self.index.write_bytes(bytes(data))
        with self.assertRaises(zstd_index.ZstdIndexError):
            zstd_index.read(self.index)


if __name__ == "__main__":
    unittest.main()
