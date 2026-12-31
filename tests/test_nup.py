"""Tests for tools/prepare/nup.py on synthetic packages built with its own `pack` (no game files)."""

import contextlib
import importlib.util
import io
import struct
import tempfile
import unittest
from pathlib import Path

import _fake  # noqa: F401  (puts recomp/ and tools/prepare/ on sys.path)
import nup

HAS_ZSTD = importlib.util.find_spec("compression.zstd") is not None
TITLE = 0x0400D4201C6EA000


class PackTestCase(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = Path(self.tmp.name)

    def tearDown(self):
        self.tmp.cleanup()

    def tree(self, name: str, files: dict[str, bytes]) -> Path:
        root = self.dir / name
        for rel, data in files.items():
            p = root / rel
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_bytes(data)
        return root

    def pack(self, root: Path, *, version: int = 0, update: tuple[Path, int] | None = None, **kw) -> Path:
        out = self.dir / "game.nup"
        nup.pack(root, out, TITLE, version, update=update, **kw)
        return out


class ReadTests(PackTestCase):
    def test_base_only(self):
        files = {"exefs/main": b"MAIN" * 10, "exefs/sdk": b"S", "romfs/a/b.bin": b"x" * 300, "romfs/42": b"Q"}
        base = self.tree("b", files)
        n = nup.Nup(self.pack(base, version=0))
        self.assertEqual((n.title_id, n.version, len(n.titles)), (f"{TITLE:016X}", 0, 1))
        self.assertEqual(list(n.files("exefs")), ["main", "sdk"])
        self.assertEqual(list(n.files("romfs")), ["42", "a/b.bin"])
        self.assertEqual(n.read(n.files("romfs")["a/b.bin"]), b"x" * 300)
        self.assertEqual(n.read_head(n.files("exefs")["main"], 6), b"MAINMA")

    def test_base_plus_update_same_title_id_update_wins(self):
        base = self.tree("b", {"exefs/main": b"old main", "romfs/42": b"old42", "romfs/only_base": b"B"})
        upd = self.tree("u", {"exefs/main": b"new main!", "exefs/sdk": b"new sdk", "romfs/42": b"new 42 bigger"})
        n = nup.Nup(self.pack(base, version=0, update=(upd, 327680)))
        self.assertEqual((n.version, [t.version for t in n.titles]), (327680, [0, 327680]))
        # the update's ExeFS replaces the base's whole (the base's would have given only `main`)
        self.assertEqual(list(n.files("exefs")), ["main", "sdk"])
        self.assertEqual(n.read(n.files("exefs")["main"]), b"new main!")
        # the RomFS is layered: update's 42, base's own file kept
        self.assertEqual(n.read(n.files("romfs")["42"]), b"new 42 bigger")
        self.assertEqual(n.read(n.files("romfs")["only_base"]), b"B")
        # per-title view
        self.assertEqual(list(n.files("exefs", title=n.titles[0])), ["main"])

    def test_unsorted_title_order_still_picks_highest_version(self):
        titles = [nup.Title(TITLE, 327680, 1, 2), nup.Title(TITLE, 0, 3, 4)]
        self.assertEqual([t.version for t in nup.game_titles(titles)], [0, 327680])

    def test_dlc_with_higher_id_is_left_out(self):
        titles = [nup.Title(TITLE, 0, 1, 2), nup.Title(TITLE + 0x1000, 0, 3, 4), nup.Title(TITLE | 0x800, 5, 5, 6)]
        self.assertEqual([t.id for t in nup.game_titles(titles)], [TITLE, TITLE | 0x800])

    def test_extract_writes_files_and_progress(self):
        base = self.tree("b", {"exefs/main": b"m" * 1000, "exefs/sdk": b"s" * 500, "romfs/42": b"q"})
        n = nup.Nup(self.pack(base))
        seen = []
        total = n.extract("exefs", self.dir / "out", lambda d, t: seen.append((d, t)))
        self.assertEqual(total, 1500)
        self.assertEqual((self.dir / "out" / "main").read_bytes(), b"m" * 1000)
        self.assertEqual(seen[-1], (1500, 1500))
        self.assertFalse(list((self.dir / "out").glob("*.part")))

    def test_hash_mismatch_is_detected_and_no_verify_skips_it(self):
        base = self.tree("b", {"exefs/main": b"abcdefgh" * 100, "romfs/42": b"q"})
        path = self.pack(base)
        n = nup.Nup(path)
        e = n.files("exefs")["main"]
        raw = bytearray(path.read_bytes())
        raw[e.offset + 5] ^= 0xFF
        path.write_bytes(raw)
        with self.assertRaisesRegex(nup.NupError, "does not match the hash"):
            nup.Nup(path).extract("exefs", self.dir / "o1")
        self.assertFalse((self.dir / "o1" / "main").exists())  # nothing half-written is left under the real name
        nup.Nup(path).extract("exefs", self.dir / "o2", verify=False)
        self.assertTrue((self.dir / "o2" / "main").exists())

    def test_part_must_be_exefs_or_romfs(self):
        n = nup.Nup(self.pack(self.tree("b", {"exefs/main": b"m", "romfs/42": b"q"})))
        with self.assertRaises(ValueError):
            n.files("nope")

    def test_describe_lists_titles(self):
        base = self.tree("b", {"exefs/main": b"m", "romfs/42": b"q"})
        upd = self.tree("u", {"exefs/main": b"mm", "romfs/42": b"qq"})
        text = "\n".join(nup.describe(nup.Nup(self.pack(base, update=(upd, 327680)))))
        self.assertIn("version 327680", text)
        self.assertIn("2 titles", text)


@unittest.skipUnless(HAS_ZSTD, "needs Python 3.14 (compression.zstd)")
class CompressedTests(PackTestCase):
    def test_compressed_entries_read_and_extract(self):
        payload = bytes(range(256)) * 40
        base = self.tree("b", {"exefs/main": payload, "exefs/sdk": b"raw sdk", "romfs/42": payload * 3})
        path = self.pack(base, compress={"exefs/main", "romfs/42"})
        n = nup.Nup(path)
        main, sdk, big = n.files("exefs")["main"], n.files("exefs")["sdk"], n.files("romfs")["42"]
        self.assertTrue(main.zstd and big.zstd and not sdk.zstd)
        self.assertLess(main.stored, main.size)
        self.assertEqual(n.read(main), payload)
        self.assertEqual(n.read_head(main, 10), payload[:10])
        n.extract("exefs", self.dir / "o")
        self.assertEqual((self.dir / "o" / "main").read_bytes(), payload)

    def test_block_census_of_a_single_frame(self):
        import os

        noise = os.urandom(300_000)  # incompressible: raw blocks
        base = self.tree("b", {"exefs/main": b"m", "romfs/42": noise + b"\0" * 300_000})
        n = nup.Nup(self.pack(base, compress={"romfs/42"}))
        census = n.zstd_blocks(n.files("romfs")["42"])
        self.assertIsNotNone(census)
        self.assertGreaterEqual(census["raw_bytes"], 300_000)
        self.assertGreaterEqual(census["raw_blocks"] + census["rle_blocks"] + census["compressed_blocks"], 3)
        self.assertIsNone(n.zstd_blocks(n.files("exefs")["main"]))  # a raw entry has no frame

    def test_corrupt_compressed_entry_fails_cleanly(self):
        base = self.tree("b", {"exefs/main": bytes(range(256)) * 40, "romfs/42": b"q"})
        path = self.pack(base, compress={"exefs/main"})
        e = nup.Nup(path).files("exefs")["main"]
        raw = bytearray(path.read_bytes())
        raw[e.offset + e.stored // 2] ^= 0xFF
        path.write_bytes(raw)
        with self.assertRaises(Exception) as cm:  # zstd's own error, or a size/hash mismatch
            nup.Nup(path).extract("exefs", self.dir / "o")
        self.assertNotIsInstance(cm.exception, (SystemExit, KeyboardInterrupt))


class RefusalTests(PackTestCase):
    def good(self) -> Path:
        return self.pack(self.tree("b", {"exefs/main": b"m" * 100, "romfs/42": b"q" * 100}))

    def test_wrong_magic(self):
        p = self.dir / "x.nup"
        p.write_bytes(b"PK\x03\x04" + bytes(200))
        with self.assertRaisesRegex(nup.NupError, "not a NUP package"):
            nup.Nup(p)
        self.assertFalse(nup.is_nup(p))

    def test_header_cut_short(self):
        p = self.dir / "x.nup"
        p.write_bytes(b"NUP\x01\x80\x00")
        with self.assertRaisesRegex(nup.NupError, "cut short"):
            nup.Nup(p)

    def test_truncated_inside_the_table(self):
        p = self.good()
        p.write_bytes(p.read_bytes()[:0x90])
        with self.assertRaisesRegex(nup.NupError, "cut short"):
            nup.Nup(p)

    def test_truncated_inside_the_data_is_found_when_files_are_listed(self):
        p = self.good()
        data = p.read_bytes()
        p.write_bytes(data[: len(data) - 50])  # the last file loses its tail
        n = nup.Nup(p)  # the table is intact
        with self.assertRaisesRegex(nup.NupError, "truncated"):
            n.files("romfs")

    def test_bad_table_magic(self):
        p = self.good()
        raw = bytearray(p.read_bytes())
        raw[0x80:0x84] = b"XXXX"
        p.write_bytes(raw)
        with self.assertRaisesRegex(nup.NupError, "no table of contents"):
            nup.Nup(p)

    def test_unknown_codec(self):
        p = self.good()
        n = nup.Nup(p)
        raw = bytearray(p.read_bytes())
        toc = 0x80
        files_at = toc + 0x30 + 1 * 0x40 + n._nd * 24
        raw[files_at + 0x40] = 7  # the first file's codec byte
        p.write_bytes(raw)
        with self.assertRaisesRegex(nup.NupError, "unknown codec"):
            nup.Nup(p).files("exefs")

    def renamed(self, part: str, old: bytes, new: bytes) -> Path:
        """A package whose table names a file `new` (as long as `old`, bytes only that name has)."""
        p = self.pack(self.tree("n", {f"{part}/{old.decode()}": b"q" * 100, "exefs/main": b"m" * 100}))
        raw = bytearray(p.read_bytes())
        self.assertEqual(len(new), len(old))
        self.assertIn(old, raw)
        p.write_bytes(raw.replace(old, new))
        return p

    def test_names_that_leave_the_folder_or_break_the_map_are_refused(self):
        for part in ("exefs", "romfs"):
            for bad in (b"../../escape", b"..\\..\\escape", b"C:/abcdefghi", b"C:abcdefghij", b"/abcdefghijk",
                        b"a\tb\n0x0\t0x00", b"abcdefghijk\0", b"abcdefghij. ", b"abcdefghijk\xff"):  # fmt: skip
                with self.subTest(part=part, name=bad):
                    p = self.renamed(part, b"twelve_bytes", bad)
                    out = self.dir / "in" / "stall" / part
                    with self.assertRaises(nup.NupError):
                        nup.Nup(p).extract(part, out)
                    self.assertFalse(out.exists())
        self.assertEqual([p.name for p in self.dir.rglob("*escape*")], [])
        for name in (".", "..", ".. ", "", "a.", "a/b", "a\\b", "c:", "a\r"):
            self.assertTrue(nup.name_problem(name), name)
        for name in ("main", "a b.bin", ".hidden", "テニス", "a..b"):
            self.assertEqual(nup.name_problem(name), "", name)

    def test_an_exefs_with_a_folder_is_refused(self):
        p = self.pack(self.tree("f", {"exefs/main": b"m", "exefs/sub/x": b"x"}))
        with self.assertRaisesRegex(nup.NupError, "an ExeFS has none"):
            nup.Nup(p).extract("exefs", self.dir / "out")

    def test_child_list_outside_the_table(self):
        p = self.good()
        raw = bytearray(p.read_bytes())
        dirs_at = 0x80 + 0x30 + 0x40
        struct.pack_into("<II", raw, dirs_at + 24 + 8, 10_000, 5)  # exefs dir: first child, count
        p.write_bytes(raw)
        with self.assertRaisesRegex(nup.NupError, "outside the table"):
            nup.Nup(p).files("exefs")

    def test_cli_reports_errors_without_traceback(self):
        p = self.dir / "x.nup"
        p.write_bytes(b"nope" * 10)
        err = io.StringIO()
        with contextlib.redirect_stderr(err):
            self.assertEqual(nup.main(["list", str(p)]), 1)
        self.assertIn("not a NUP package", err.getvalue())

    def test_cli_list_and_extract(self):
        p = self.good()
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            self.assertEqual(nup.main(["list", str(p)]), 0)
            self.assertEqual(nup.main(["extract", str(p), str(self.dir / "o"), "--part", "exefs"]), 0)
        self.assertIn("exefs: 1 files", out.getvalue())
        self.assertEqual((self.dir / "o" / "exefs" / "main").read_bytes(), b"m" * 100)


if __name__ == "__main__":
    unittest.main()
