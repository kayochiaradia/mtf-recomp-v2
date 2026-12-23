"""Tests for tools/git/check_content.py: the rules on bytes, and the real git index in a temporary repository. What the
tool prints is captured and checked, so the gate's log carries none of it."""

import contextlib
import io
import subprocess
import tempfile
import unittest
from pathlib import Path

import _fake  # noqa: F401  (puts recomp/ on the path)
from _load import load

cc = load("tools/git/check_content.py", "check_content")


def padded(magic: bytes, offset: int) -> bytes:
    return b"\0" * offset + magic + b"\0" * 64


class CheckFileTests(unittest.TestCase):
    def test_clean_text_file(self):
        self.assertEqual(cc.check_file("tools/x.py", b"print(1)\n", 9), [])

    def test_generated_marker(self):
        import layout  # recomp/, on the path through _fake

        self.assertEqual(cc.GENERATED_MARKER, layout.GENERATED_MARKER.encode())
        head = b"// " + layout.GENERATED_MARKER.encode() + b": main chunk 0000\n#include"
        self.assertTrue(any("marker" in r for r in cc.check_file("runtime/moved.c", head, len(head))))
        self.assertEqual(cc.check_file("recomp/layout.py", b"'MTF_RECOMP_' + 'GENERATED", 30), [])

    def test_extensions(self):
        for name in ("a.nso", "a.NRO", "x/y.nca", "g.nsp", "g.xci", "u.nup", "k.keys", "s.bnsh", "s.spv"):
            self.assertTrue(cc.check_file(name, b"", 0), name)

    def test_exefs_names(self):
        self.assertTrue(cc.check_file("main", b"", 0))
        self.assertTrue(cc.check_file("dump/exefs/subsdk0", b"", 0))
        self.assertEqual(cc.check_file("tools/main.py", b"", 0), [])

    def test_magics_with_innocent_names(self):
        cases = [
            padded(b"NSO0", 0),
            padded(b"NRO0", 0x10),
            padded(b"PFS0", 0),
            padded(b"HFS0", 0),
            padded(b"HEAD", 0x100),
            padded(b"NCA3", 0x200),
            padded(b"BNSH", 0),
            padded(b"\x03\x02\x23\x07", 0),
        ]
        for head in cases:
            self.assertTrue(cc.check_file("notes.txt", head, len(head)), head[:20])

    def test_size_limit(self):
        self.assertEqual(cc.check_file("a.txt", b"", cc.MAX_BYTES), [])
        self.assertTrue(cc.check_file("a.txt", b"", cc.MAX_BYTES + 1))

    def test_build_folder(self):
        self.assertTrue(cc.check_file("build/survey/imports.tsv", b"x", 1))
        self.assertTrue(cc.check_file("Build\\x.txt", b"x", 1))
        self.assertEqual(cc.check_file("tools/build/x.txt", b"x", 1), [])

    def test_png_only_in_docs_images(self):
        self.assertTrue(cc.check_file("shot.png", b"", 1))
        self.assertTrue(cc.check_file("docs/shot.png", b"", 1))
        self.assertEqual(cc.check_file("docs/images/diagram.png", b"", 1), [])


def git(root: Path, *args: str) -> None:
    subprocess.run(["git", *args], cwd=root, check=True, capture_output=True)


class IndexTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name)
        git(self.root, "init", "-q")

    def tearDown(self):
        self.tmp.cleanup()

    def test_staged_game_file_refused_and_clean_passes(self):
        (self.root / "ok.py").write_text("print(1)\n")
        git(self.root, "add", "ok.py")
        self.assertEqual(cc.main(["--root", str(self.root)]), 0)
        (self.root / "innocent.txt").write_bytes(padded(b"NRO0", 0x10))
        git(self.root, "add", "innocent.txt")
        for mode in ([], ["--all"]):
            err = io.StringIO()
            with self.subTest(mode=mode), contextlib.redirect_stderr(err):
                self.assertEqual(cc.main(["--root", str(self.root), *mode]), 1)
            self.assertIn("refused innocent.txt", err.getvalue())

    def test_staged_mode_ignores_unstaged_files(self):
        (self.root / "bad.nso").write_bytes(b"x")
        self.assertEqual(cc.main(["--root", str(self.root)]), 0)

    def test_not_a_repository_is_an_error(self):
        # both modes say why (before 2026-12-20 the staged mode printed git's "unknown option 'cached'")
        with tempfile.TemporaryDirectory() as other:
            for mode in ([], ["--all"]):
                err = io.StringIO()
                with self.subTest(mode=mode), contextlib.redirect_stderr(err):
                    self.assertEqual(cc.main(["--root", other, *mode]), 2)
                self.assertIn("is not a git work tree", err.getvalue())
                self.assertNotIn("cached", err.getvalue())


if __name__ == "__main__":
    unittest.main()
