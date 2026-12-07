"""Tests for the archive reader's member formats (tools/survey/cra.py: NARC, the packing kinds, the game's LZ, the
reads of a run's log) and the shader census's keys (tools/survey/shader_census.py), on synthetic data."""

import hashlib
import struct
import unittest
import zlib

import _sm86
from _load import load
from compression import zstd

from sm86.front.container import STAGES, shader_key

cra = load("tools/survey/cra.py", "cra")
census = load("tools/survey/shader_census.py", "shader_census")


def narc(members: list[bytes]) -> bytes:
    """A NARC: header (offset of the first section 0x10, 3 sections), BTAF, an empty BTNF, GMIF."""
    image, table = b"", b""
    for m in members:
        table += struct.pack("<II", len(image), len(image) + len(m))
        image += m + b"\0" * (-len(m) % 4)
    btaf = b"BTAF" + struct.pack("<II", 12 + len(table), len(members)) + table
    btnf = b"BTNF" + struct.pack("<I", 8)
    gmif = b"GMIF" + struct.pack("<I", 8 + len(image)) + image
    body = btaf + btnf + gmif
    return b"NARC" + struct.pack("<IIHH", 0, 16 + len(body), 0x10, 3) + body


def lz4_literals(data: bytes) -> bytes:
    """An LZ4 block of literals only (one sequence, no match)."""
    n = len(data)
    if n < 15:
        return bytes([n << 4]) + data
    rest, ext = n - 15, b""
    while rest >= 255:
        ext, rest = ext + b"\xff", rest - 255
    return b"\xf0" + ext + bytes([rest]) + data


class MemberTests(unittest.TestCase):
    def test_narc_members_and_kinds(self):
        text = b"control sections and code " * 20
        zs = b"Z\0\0\0" + struct.pack("<I", len(text)) + zstd.compress(text)
        l4 = b"\x94\0\0\0" + struct.pack("<I", len(text)) + lz4_literals(text)
        stored = b"\x70" + b"\0" * 15 + b"plain"
        deflate = b"\x30" + b"\0" * 15
        co = zlib.compressobj(wbits=-15)
        deflate += co.compress(text) + co.flush()
        zl = b"\x00" + b"\0" * 15 + zlib.compress(text)
        mmmm_parts = [stored, zs]
        mmmm = b"MMMM" + struct.pack("<II", 0, 2) + b"".join(struct.pack("<I", len(p)) for p in mmmm_parts)
        mmmm += b"\0" * (-len(mmmm) % 16)
        for p in mmmm_parts:
            mmmm += p + b"\0" * (-len(p) % 16)
        members = cra.narc_members(narc([zs, l4, stored, deflate, zl, mmmm, b"raw member"]))
        self.assertEqual(len(members), 7)
        got = [cra.unpack(m) for m in members]
        self.assertEqual(got[:5], [text, text, b"plain", text, text])
        self.assertEqual(got[5], b"plain" + text)
        self.assertEqual(got[6], b"raw member")

    def test_camelot_lz(self):
        # 'abcd', a match of 8 at distance 4, the end (a match at distance 0); then 'x', a match of 0x10 + 2 at
        # distance 1 (the length in a third byte), the end; then 8 literals and a match of 0x110 at distance 8
        a = bytes([0xF4]) + b"abcd" + bytes([4 << 4 | 8, 0]) + bytes([0, 0])
        self.assertEqual(cra.camelot_lz(b"\x50" + b"\0" * 7 + a, 8), b"abcdabcdabcd")
        b = bytes([(-0b01100000) & 0xFF]) + b"x" + bytes([1 << 4, 0, 2]) + bytes([0, 0])
        self.assertEqual(cra.unpack(b"\x60\0\0\0" + b), b"x" * 19)
        c = bytes([0]) + b"12345678" + bytes([(-0b11000000) & 0xFF]) + bytes([8 << 4 | 1, 0, 0, 0]) + bytes([0, 0])
        self.assertEqual(cra.camelot_lz(c, 0), b"12345678" * 35)   # length 0x110 at distance 8: 8 + 272 bytes
        with self.assertRaises(cra.CraError):
            cra.camelot_lz(bytes([(-0b10000000) & 0xFF, 5 << 4 | 3, 0]), 0)   # a match before the start

    def test_bad_narcs(self):
        with self.assertRaises(cra.CraError):
            cra.narc_members(b"NARC" + b"\0" * 4)
        good = narc([b"abc"])
        with self.assertRaises(cra.CraError):
            cra.narc_members(good[:-8])   # GMIF cut
        broken = bytearray(good)
        struct.pack_into("<I", broken, 0x10 + 12 + 4, 99)   # member 0 ends past GMIF
        with self.assertRaises(cra.CraError):
            cra.narc_members(bytes(broken))

    def test_reads_of_a_log(self):
        e = cra.Entry
        files = [e(0, "a.bin", 0x100, 0, 0), e(1, "b.bin", 0x100, 0x100, 0), e(2, "c.bin", 0x10, 0x200, 0)]
        log = ("[  1.000000] T1 fsp-srv: RomFS read 0x1200+0x10\n"        # a.bin
               "[  2.500000] T1 fsp-srv: RomFS read 0x12f0+0x20\n"        # the end of a.bin and the start of b.bin
               "[  3.000000] T1 fsp-srv: RomFS read 0x1210+0x10\n"        # a.bin again
               "[  4.000000] T1 fsp-srv: RomFS read 0x200+0x10\n")        # before 42: left out
        got = [(t, f.path, n) for t, f, n in cra.reads(log, files, 0x1200)]
        self.assertEqual(got, [(1.0, "a.bin", 3), (2.5, "b.bin", 1)])


class CensusTests(unittest.TestCase):
    """The census's own part: the folders and the keys. The BNSH walk itself is tested in test_sm86_front.py."""

    def test_folder(self):
        self.assertEqual(census.folder("model/x/y.narc"), "models")
        self.assertEqual(census.folder("ssg_system/a/out/b.narc"), "ssg_system")
        self.assertEqual(census.folder("layout/c.bin"), "layout")

    def test_stages_key_the_walked_stages_and_hash_lone_controls(self):
        # a BNSH (at 0x10 in its member) naming a fragment and a compute stage; a control section after it that no
        # stage descriptor names is counted alone, by its own bytes
        frag = struct.pack("<32I", *_sm86.sph("fragment")) + bytes([0x11]) * 0x10 + bytes(16)
        comp = bytes([0x22]) * 0x10 + bytes(16)
        fragment, compute = STAGES.index("fragment"), STAGES.index("compute")
        ctl_f, ctl_c = _sm86.control(len(frag), fragment), _sm86.control(len(comp), compute)
        lone = _sm86.control(0x20, compute)
        blob = bytes(0x10) + _sm86.bnsh_file([(ctl_f, frag), (ctl_c, comp)]) + lone + bytes(0x20)
        keys, alone = census.stages(blob)
        self.assertEqual(keys, [shader_key(ctl_f, frag), shader_key(ctl_c, comp)])
        self.assertEqual(alone, [hashlib.sha256(lone).hexdigest()])


if __name__ == "__main__":
    unittest.main()
