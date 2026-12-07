"""Tests for tools/prepare/gamesource.py and extract.py: packages and folders built from made-up files, the refusals.

The real `42` archive is 8 GB, so these tests swap the version table for one with the real build ids and a 5000-byte
archive (the table itself is tested in test_nso_versions.py).
"""

import contextlib
import importlib.util
import io
import json
import tempfile
import unittest
from pathlib import Path
from unittest import mock

import _fake
import extract
import gamesource
import nup
import versions


class SourceTestCase(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = Path(self.tmp.name)
        for patch in (
            mock.patch.object(versions, "VERSIONS", (_fake.TEST_VERSION,)),
            mock.patch.object(gamesource, "TITLE_ID", _fake.TEST_VERSION.title_id),
        ):
            patch.start()
            self.addCleanup(patch.stop)

    def tearDown(self):
        self.tmp.cleanup()

    def make_nup(self, *, base_ver=0, with_update=True, title=_fake.TITLE, update_exefs_kw=None, **romfs_kw) -> Path:
        base = _fake.write_game(self.dir / "base", exefs_kw={"main_id": bytes(20), "sdk_id": bytes(20)})
        out = self.dir / "game.nup"
        if with_update:
            upd = _fake.write_game(self.dir / "upd", exefs_kw=update_exefs_kw, **romfs_kw)
            nup.pack(base, out, title, base_ver, update=(upd, _fake.UPDATE_VERSION))
        else:
            nup.pack(base, out, title, base_ver)
        return out

    def refused(self, path: Path, code: str) -> str:
        with self.assertRaises(gamesource.GameSourceError) as cm:
            gamesource.check(path)
        self.assertEqual(cm.exception.code, code, str(cm.exception))
        return str(cm.exception)


class NupSourceTests(SourceTestCase):
    def test_base_plus_update_checks_out(self):
        c = gamesource.check(self.make_nup())
        self.assertEqual((c.version.name, c.source.kind), ("1.1.1", "nup"))
        self.assertEqual(c.romfs.kind, "nup")
        self.assertEqual((c.romfs.size, c.romfs.zstd, c.romfs.nrr), (_fake.TEST_ARCHIVE_SIZE, False, True))
        self.assertGreater(c.romfs.offset, 0)
        self.assertEqual(c.source.exefs_names(), ["main", "main.npdm", "rtld", "sdk"])
        # the update's ExeFS was chosen (the base's main has a zero build id and would not be a supported build)
        self.assertEqual(gamesource.describe(c)[0].split(" (")[0], "Mario Tennis Fever 1.1.1")

    def test_base_only_is_refused_with_a_hint(self):
        msg = self.refused(self.make_nup(with_update=False), "wrongversion")
        self.assertIn("base game", msg)
        self.assertIn("update must be in it", msg)

    def test_other_game(self):
        msg = self.refused(self.make_nup(title=0x0100000000010000), "wronggame")
        self.assertIn("0100000000010000", msg)

    def test_wrong_program_id_in_npdm(self):
        nup_path = self.make_nup(update_exefs_kw={"title_id": 0x0100ABCD00000000})
        self.assertIn("0100ABCD00000000", self.refused(nup_path, "wronggame"))

    def test_update_with_a_different_build(self):
        other = bytes(range(1, 21))
        msg = self.refused(self.make_nup(update_exefs_kw={"main_id": other}), "wrongversion")
        self.assertIn(other.hex(), msg)

    def test_romfs_missing_archive_wrong_size_missing_nrr(self):
        base = self.dir / "b2"  # a base whose RomFS holds neither archive nor .nrr: the update must supply them
        _fake.write_exefs(base / "exefs", main_id=bytes(20), sdk_id=bytes(20))
        (base / "romfs").mkdir()
        (base / "romfs" / "readme").write_bytes(b"x")
        for label, kw, code, text in (
            ("no42", None, "incomplete", "no `42` archive"),
            ("size", {"archive": b"short"}, "incomplete", "incomplete or another version"),
            ("nrr", {"nrr": False}, "incomplete", ".nrr/nrr.nrr"),
        ):
            upd = self.dir / f"u-{label}"
            _fake.write_exefs(upd / "exefs")
            if kw is None:
                (upd / "romfs").mkdir(parents=True)
                (upd / "romfs" / "other").write_bytes(b"x")
            else:
                _fake.write_romfs(upd / "romfs", **kw)
            out = self.dir / f"{label}.nup"
            nup.pack(base, out, _fake.TITLE, 0, update=(upd, _fake.UPDATE_VERSION))
            self.assertIn(text, self.refused(out, code), label)

    def test_zstd_stored_archive_is_reported(self):
        if importlib.util.find_spec("compression.zstd") is None:
            self.skipTest("needs Python 3.14")
        base = _fake.write_game(self.dir / "b3", exefs_kw={"main_id": bytes(20), "sdk_id": bytes(20)})
        upd = _fake.write_game(self.dir / "u3")
        out = self.dir / "z.nup"
        nup.pack(base, out, _fake.TITLE, 0, update=(upd, _fake.UPDATE_VERSION), compress={"romfs/42"})
        c = gamesource.check(out)
        self.assertTrue(c.romfs.zstd)
        self.assertIn("zstd", "\n".join(gamesource.describe(c)))


class FileRefusalTests(SourceTestCase):
    def write(self, name: str, data: bytes) -> Path:
        p = self.dir / name
        p.write_bytes(data)
        return p

    def test_nsp_xci_nca_nsz_are_refused_as_encrypted(self):
        cases = (
            self.write("a.nsp", b"PFS0" + bytes(300)),
            self.write("renamed.bin", b"PFS0" + bytes(300)),
            self.write("b.xci", bytes(0x100) + b"HEAD" + bytes(100)),
            self.write("c.nca", bytes(1000)),
            self.write("d.nsz", bytes(1000)),
            self.write("e.xcz", bytes(1000)),
        )
        for p in cases:
            msg = self.refused(p, "encrypted")
            self.assertIn("keys", msg, p.name)
            self.assertIn("decrypted dump", msg, p.name)

    def test_nx_package_and_random_file(self):
        self.assertIn(".nx", self.refused(self.write("a.nx", b"NXAR" + bytes(100)), "nogame"))
        self.assertIn("not a .nup", self.refused(self.write("r.dat", b"hello world"), "nogame"))

    def test_missing_path_and_empty_folder(self):
        self.assertIn("does not exist", self.refused(self.dir / "nope", "nogame"))
        (self.dir / "empty").mkdir()
        self.assertIn("no game found", self.refused(self.dir / "empty", "nogame"))

    def test_folder_with_an_encrypted_file_is_refused_as_encrypted(self):
        d = self.dir / "dl"
        d.mkdir()
        (d / "game.nsp").write_bytes(b"PFS0" + bytes(300))
        self.refused(d, "encrypted")

    def test_damaged_nup(self):
        self.assertIn("cut short", self.refused(self.write("a.nup", b"NUP\x01\x80\x00"), "damaged"))


class FolderSourceTests(SourceTestCase):
    def test_plain_folder(self):
        _fake.write_game(self.dir / "game")
        c = gamesource.check(self.dir / "game")
        self.assertEqual((c.source.kind, c.romfs.kind, c.romfs.zstd, c.romfs.offset), ("folder", "folder", False, 0))
        self.assertEqual(Path(c.romfs.path), self.dir / "game" / "romfs" / "42")

    def test_folder_two_levels_down_and_folder_holding_a_nup(self):
        _fake.write_game(self.dir / "dumps" / "mtf" / "game")
        self.assertEqual(gamesource.check(self.dir / "dumps").source.path, self.dir / "dumps" / "mtf" / "game")
        d = self.dir / "dl"
        d.mkdir()
        nup_path = self.make_nup()
        nup_path.replace(d / "game.nup")
        self.assertEqual(gamesource.check(d).source.kind, "nup")

    def test_folder_with_several_nups_asks_which(self):
        d = self.dir / "dl"
        d.mkdir()
        (d / "a.nup").write_bytes(b"NUP\x01")
        (d / "b.nup").write_bytes(b"NUP\x01")
        self.assertIn("several .nup", self.refused(d, "nogame"))

    def test_base_plus_updates_folders_highest_update_wins(self):
        g = _fake.write_game(self.dir / "g", exefs_kw={"main_id": bytes(20), "sdk_id": bytes(20)})
        _fake.write_exefs(g / "updates" / "3" / "exefs", main_id=bytes(range(1, 21)))  # an older update, another build
        _fake.write_exefs(g / "updates" / "10" / "exefs")  # 10 > 3 numerically (not as text)
        c = gamesource.check(g)
        self.assertIn("updates", c.source.note)
        self.assertEqual(c.source.exefs_dir, g / "updates" / "10" / "exefs")
        self.assertEqual(c.romfs.size, _fake.TEST_ARCHIVE_SIZE)  # the base's romfs, no update romfs

    def test_update_romfs_files_come_first(self):
        g = _fake.write_game(self.dir / "g", exefs_kw={"main_id": bytes(20), "sdk_id": bytes(20)}, archive=b"base")
        _fake.write_exefs(g / "update" / "exefs")
        _fake.write_romfs(g / "update" / "romfs")  # the update's 42 has the right size, the base's does not
        c = gamesource.check(g)
        self.assertEqual(Path(c.romfs.path), g / "update" / "romfs" / "42")
        self.assertEqual(c.source.romfs_dirs[0], g / "update" / "romfs")

    def test_folder_errors(self):
        g = _fake.write_game(self.dir / "g1", exefs_kw={"main_id": bytes(range(1, 21))})
        self.assertIn(bytes(range(1, 21)).hex(), self.refused(g, "wrongversion"))
        g = _fake.write_game(self.dir / "g2", archive=b"short")
        self.refused(g, "incomplete")
        g = _fake.write_game(self.dir / "g3", nrr=False)
        self.refused(g, "incomplete")
        g = _fake.write_game(self.dir / "g4", exefs_kw={"title_id": 0x0100ABCD00000000})
        self.refused(g, "wronggame")
        g = _fake.write_game(self.dir / "g5")
        (g / "romfs" / "42").unlink()
        self.assertIn("no `42`", self.refused(g, "incomplete"))

    def test_romfs_without_any_exefs(self):
        _fake.write_romfs(self.dir / "g" / "romfs")
        self.assertIn("no game found", self.refused(self.dir / "g", "nogame"))


class ExtractTests(SourceTestCase):
    def run_extract(self, game: Path, out: Path, force=False) -> tuple[int, str]:
        buf = io.StringIO()
        with contextlib.redirect_stdout(buf), contextlib.redirect_stderr(io.StringIO()):
            code = extract.run(game, out, force)
        return code, buf.getvalue()

    def test_nup_extracts_verifies_and_is_idempotent(self):
        game, out = self.make_nup(), self.dir / "build"
        code, text = self.run_extract(game, out)
        self.assertEqual(code, 0)
        self.assertIn("4 files", text)
        self.assertIn(f"build id main: {_fake.MAIN_ID.hex()}", text)
        self.assertIn("stored raw", text)
        exefs = out / "1.1.1" / "exefs"
        self.assertEqual(sorted(p.name for p in exefs.iterdir()), ["main", "main.npdm", "rtld", "sdk"])
        state = json.loads((out / "1.1.1" / "state.json").read_text())
        self.assertEqual(state["romfs"]["storage"], "raw")
        self.assertEqual(state["romfs"]["size"], _fake.TEST_ARCHIVE_SIZE)
        self.assertEqual(state["romfs"]["kind"], "nup")
        # second run: nothing is copied
        stamp = (exefs / "main").stat().st_mtime_ns
        code, text = self.run_extract(game, out)
        self.assertIn("up to date", text)
        self.assertEqual((exefs / "main").stat().st_mtime_ns, stamp)
        # a missing file or --force redoes it
        (exefs / "sdk").unlink()
        self.assertNotIn("up to date", self.run_extract(game, out)[1])
        self.assertTrue((exefs / "sdk").exists())
        stamp = (exefs / "main").stat().st_mtime_ns
        self.assertNotIn("up to date", self.run_extract(game, out, force=True)[1])
        self.assertNotEqual((exefs / "main").stat().st_mtime_ns, stamp)

    def test_changed_source_changes_the_key(self):
        game, out = self.make_nup(), self.dir / "build"
        self.run_extract(game, out)
        with open(game, "ab") as f:
            f.write(b"\0" * 16)  # a different size: another state key
        self.assertNotIn("up to date", self.run_extract(game, out)[1])

    def test_folder_extract_matches_the_source_bytes(self):
        game = _fake.write_game(self.dir / "game")
        out = self.dir / "build"
        self.assertEqual(self.run_extract(game, out)[0], 0)
        for name in ("main", "sdk", "rtld", "main.npdm"):
            self.assertEqual((out / "1.1.1" / "exefs" / name).read_bytes(), (game / "exefs" / name).read_bytes())
        state = json.loads((out / "1.1.1" / "state.json").read_text())
        self.assertEqual(state["romfs"]["kind"], "folder")
        self.assertTrue(state["romfs"]["path"].endswith("42"))

    def test_damaged_module_fails_and_main_returns_1(self):
        game = _fake.write_game(self.dir / "game")
        raw = bytearray((game / "exefs" / "sdk").read_bytes())
        raw[-3] ^= 0xFF  # inside the data segment: the segment hash no longer matches
        (game / "exefs" / "sdk").write_bytes(raw)
        err = io.StringIO()
        with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(err):
            self.assertEqual(extract.main([str(game), "--out", str(self.dir / "build")]), 1)
        self.assertIn("sdk", err.getvalue())
        self.assertIn("hash", err.getvalue())

    def test_refusal_returns_1_with_the_message(self):
        p = self.dir / "x.nsp"
        p.write_bytes(b"PFS0" + bytes(300))
        err = io.StringIO()
        with contextlib.redirect_stderr(err):
            self.assertEqual(extract.main([str(p), "--out", str(self.dir / "build")]), 1)
        self.assertIn("encrypted", err.getvalue())
        self.assertFalse((self.dir / "build").exists())


if __name__ == "__main__":
    unittest.main()
