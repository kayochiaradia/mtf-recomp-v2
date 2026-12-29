"""A thread's stack that cannot grow for want of memory (runtime/platform/win32/plat_win32_stack.c), against the real
Win32 (tests/stack_harness.c): memory that comes back lets the thread go on, memory that does not ends in the crash
report after 5 s, and a stack really used up is reported at once. Windows only; needs a clang (tools/cpu/toolchain.py).
Adapted from mkw-recomp's test_win32_stack.py (MIT, Copyright (c) 2026 Adrià, 5b210b4e).
doc: docs/dev/reference/memory.md#a-stack-that-cannot-grow

Run: uv run python -m unittest tests.test_win32_stack
"""

import os
import subprocess
import tempfile
import unittest
from pathlib import Path

from _load import ROOT, load

toolchain = load("tools/cpu/toolchain.py", "toolchain")


@unittest.skipUnless(os.name == "nt", "a stack that waits is Windows' only")
@unittest.skipUnless(toolchain.find_clang(), toolchain.NO_CLANG)
class StackTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.folder = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.folder.cleanup)
        cls.exe = Path(cls.folder.name) / "stack.exe"
        subprocess.run([toolchain.find_clang(), "-O1", "-std=gnu11", "-Wall", "-Wextra", "-Werror",
                        f"-I{ROOT / 'runtime/platform'}", str(ROOT / "tests/stack_harness.c"), "-o", str(cls.exe)],
                       check=True)  # fmt: skip

    def run_mode(self, mode, offset=16):
        r = subprocess.run([str(self.exe), mode, str(offset)], capture_output=True, text=True, timeout=60)
        return r.returncode, r.stdout.split("\n")[:-1]

    def test_the_thread_goes_on_when_memory_comes_back(self):
        for offset in (16, 1200, 2400, 3600):
            with self.subTest(offset=offset):
                code, out = self.run_mode("gives", offset)
                self.assertEqual((code, out[0], out[1], out[-1]), (0, "start", "waited some given", "done"))

    def test_no_memory_for_5_s_ends_in_the_report(self):
        self.assertEqual(self.run_mode("never"), (71, ["start", "waited all refused", "report"]))

    def test_a_stack_used_up_is_reported_at_once(self):
        for offset in (16, 2400):
            with self.subTest(offset=offset):
                self.assertEqual(self.run_mode("endless", offset), (71, ["start", "report"]))


if __name__ == "__main__":
    unittest.main()
