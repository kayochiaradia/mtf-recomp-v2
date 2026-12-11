"""Tests for tools/survey/nvn_probe_check.py without the game: when the check runs and when it says why it cannot
(no copy, no build, a build older than the probe's code), and how it names the first difference between two tables.
The comparison itself runs in the gate with the game (docs/dev/reference/nvn-objects.md#the-probe).
"""

import os
import tempfile
import time
import unittest
from pathlib import Path

from _load import load

check = load("tools/survey/nvn_probe_check.py", "nvn_probe_check_test")


class SkipReason(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name)
        self.game, self.exe = self.root / "game é", self.root / "bin" / "mtf-recomp.exe"

    def tearDown(self):
        self.tmp.cleanup()

    def make_game(self):
        (self.game / "exefs").mkdir(parents=True)
        (self.game / "exefs" / "sdk").write_bytes(b"NSO0")

    def test_no_copy(self):
        self.assertIn("no game copy", check.skip_reason(self.game, self.exe))

    @unittest.skipIf(check.importlib.util.find_spec("unicorn") is None, "Unicorn is not installed here")
    def test_no_build(self):
        self.make_game()
        self.assertIn("no game build", check.skip_reason(self.game, self.exe))

    @unittest.skipIf(check.importlib.util.find_spec("unicorn") is None, "Unicorn is not installed here")
    def test_stale_build_and_current_build(self):
        self.make_game()
        self.exe.parent.mkdir(parents=True)
        self.exe.write_bytes(b"MZ")
        old = time.time() - 10 * 365 * 86400
        os.utime(self.exe, (old, old))
        self.assertIn("older than the probe's sources", check.skip_reason(self.game, self.exe))
        new = time.time() + 3600
        os.utime(self.exe, (new, new))
        self.assertIsNone(check.skip_reason(self.game, self.exe))


class FirstDifference(unittest.TestCase):
    def test_a_line(self):
        a = b"# h\n0x00\t231\tdriver constant\n"
        b = b"# h\n0x00\t232\tdriver constant\n"
        self.assertEqual(check.first_difference(a, b), "line 2: survey '0x00\\t231\\tdriver constant', "
                                                       "probe '0x00\\t232\\tdriver constant'")

    def test_lengths(self):
        self.assertEqual(check.first_difference(b"a\nb\n", b"a\n"), "the survey has 2 lines, the probe 1")


if __name__ == "__main__":
    unittest.main()
