"""Tests for recomp/nso.py (tiny synthetic NSOs, the lz4 decoder) and recomp/versions.py (detection and its errors)."""

import tempfile
import unittest
from pathlib import Path

import _fake
import nso
import versions


class Lz4Tests(unittest.TestCase):
    def test_literals_only_including_length_extension(self):
        for n in (0, 1, 14, 15, 16, 270, 1000):
            data = bytes(i % 251 for i in range(n))
            self.assertEqual(nso.lz4_block_decompress(_fake.lz4_literals(data), n), data, n)

    def test_overlapping_match_repeats(self):
        # literals "abc", match offset 3 length 9 (token 0x35), then a literal "Z"
        block = bytes([0x35]) + b"abc" + bytes([3, 0]) + bytes([0x10]) + b"Z"
        self.assertEqual(nso.lz4_block_decompress(block, 13), b"abcabcabcabcZ")

    def test_long_match_length_extension(self):
        # literal "a", match offset 1, length 4 + 15 + 255 + 6 = 280, then a final literal run
        block = bytes([0x1F]) + b"a" + bytes([1, 0, 255, 6]) + bytes([0x10]) + b"!"
        self.assertEqual(nso.lz4_block_decompress(block, 1 + 280 + 1), b"a" * 281 + b"!")

    def test_errors(self):
        with self.assertRaisesRegex(nso.NsoError, "cut short"):
            nso.lz4_block_decompress(bytes([0xF0]), 20)  # promises a literal length extension that is not there
        with self.assertRaisesRegex(nso.NsoError, "before the start"):
            nso.lz4_block_decompress(bytes([0x10]) + b"a" + bytes([9, 0]), 5)
        with self.assertRaisesRegex(nso.NsoError, "decoded to"):
            nso.lz4_block_decompress(_fake.lz4_literals(b"abc"), 4)


class NsoTests(unittest.TestCase):
    def check(self, n: nso.Nso):
        self.assertEqual(n.build_id, _fake.MAIN_ID.hex())
        self.assertEqual((n.text, n.rodata, n.data), ((0, 0x1000), (0x1000, 16), (0x2000, 16)))
        self.assertEqual(n.bss_size, 0x100)
        self.assertEqual(n.size, 0x3000)  # data end 0x2010 + bss 0x100, page aligned
        self.assertEqual(bytes(n.image[0x1000:0x1010]), bytes(range(16)))
        self.assertEqual(n.dynamic, 0x100)
        self.assertEqual((n.bss_start, n.bss_end, n.module_obj), (0x3000, 0x3100, 0x900))
        self.assertEqual(n.needed, ["libx.nss"])
        self.assertEqual([s[0] for s in n.syms], ["", "foo", "bar"])
        self.assertEqual([s[0] for s in n.exports()], ["foo"])
        self.assertEqual([s[0] for s in n.imports()], ["bar"])
        self.assertEqual(n.exports()[0][3], 0x40)

    def test_raw_and_lz4_segments_load_the_same(self):
        self.check(nso.Nso(_fake.make_nso(_fake.MAIN_ID)))
        self.check(nso.Nso(_fake.make_nso(_fake.MAIN_ID, compress=True)))

    def test_build_id_of_header_only(self):
        head = _fake.make_nso(_fake.SDK_ID)[:0x60]
        self.assertEqual(nso.build_id_of(head), _fake.SDK_ID.hex())

    def test_errors(self):
        with self.assertRaisesRegex(nso.NsoError, "not an NSO"):
            nso.Nso(b"PFS0" + bytes(0x200))
        with self.assertRaisesRegex(nso.NsoError, "not an NSO"):
            nso.build_id_of(b"NSO0")  # too short
        good = _fake.make_nso(_fake.MAIN_ID)
        with self.assertRaisesRegex(nso.NsoError, "past the end"):
            nso.Nso(good[: len(good) - 5])
        with self.assertRaisesRegex(nso.NsoError, "does not match the hash"):
            nso.Nso(_fake.make_nso(_fake.MAIN_ID, bad_hash=True))
        nso.Nso(_fake.make_nso(_fake.MAIN_ID, bad_hash=True), verify=False)  # the check can be switched off

    def test_missing_mod0(self):
        raw = bytearray(_fake.make_nso(_fake.MAIN_ID))
        raw[0x100 + 0x10 : 0x100 + 0x14] = b"XXXX"
        with self.assertRaisesRegex(nso.NsoError, "MOD0"):
            nso.Nso(bytes(raw), verify=False)


class VersionTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = Path(self.tmp.name)

    def tearDown(self):
        self.tmp.cleanup()

    def exefs(self, main: bytes | None = _fake.MAIN_ID, sdk: bytes | None = _fake.SDK_ID) -> Path:
        d = self.dir / "exefs"
        d.mkdir(exist_ok=True)
        for name, bid in (("main", main), ("sdk", sdk)):
            if bid is not None:
                (d / name).write_bytes(_fake.make_nso(bid))
        return d

    def test_table_holds_only_1_1_1_with_the_measured_ids(self):
        self.assertEqual([v.name for v in versions.VERSIONS], ["1.1.1"])
        v = versions.VERSIONS[0]
        self.assertEqual(v.main_build_id, "104bce6874603701935eb76cb7d8b59e3ef14511")
        self.assertEqual(v.sdk_build_id, "32a9ac1480a6f0e9e2e8a813ae9cd73181897bb0")
        self.assertEqual((v.number, v.title_id), (327680, "0400D4201C6EA000"))

    def test_detect_folder(self):
        self.assertEqual(versions.detect(self.exefs()).name, "1.1.1")
        self.assertEqual(versions.detect(str(self.exefs())).name, "1.1.1")

    def test_unknown_main_names_the_build_id_found(self):
        other = bytes(range(1, 21))
        with self.assertRaises(versions.VersionError) as cm:
            versions.detect(self.exefs(main=other))
        self.assertIn(other.hex(), str(cm.exception))
        self.assertIn("1.1.1", str(cm.exception))

    def test_sdk_of_another_build_is_a_mixed_copy(self):
        other = bytes(range(1, 21))
        with self.assertRaisesRegex(versions.VersionError, "mixed or damaged") as cm:
            versions.detect(self.exefs(sdk=other))
        self.assertIn(other.hex(), str(cm.exception))

    def test_missing_sdk_and_missing_main(self):
        with self.assertRaisesRegex(versions.VersionError, "exefs/sdk is missing"):
            versions.detect(self.exefs(sdk=None))
        shutil_dir = self.dir / "empty"
        shutil_dir.mkdir()
        with self.assertRaisesRegex(versions.VersionError, "no `main`"):
            versions.detect(shutil_dir)

    def test_not_an_nso(self):
        d = self.dir / "e"
        d.mkdir()
        (d / "main").write_bytes(b"PFS0" + bytes(300))
        with self.assertRaisesRegex(versions.VersionError, "decrypted exefs needed"):
            versions.detect(d)


if __name__ == "__main__":
    unittest.main()
