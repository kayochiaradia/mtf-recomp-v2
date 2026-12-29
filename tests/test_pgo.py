"""Tests for the runtime's execution profile (tools/build/pgo.py, tools/build/build.py --pgo-train, --pgo-merge,
--no-pgo), without the game. The last class instruments a small program that ends through the real plat_exit; it needs
a clang (tools/cpu/toolchain.py) with compiler-rt's profile runtime.
doc: docs/dev/reference/build.md#the-profile
"""

import contextlib
import io
import os
import subprocess
import sys
import tempfile
import unittest
from argparse import Namespace
from pathlib import Path
from unittest.mock import patch

from _load import ROOT, load

build = load("tools/build/build.py", "build_tool")
pgo = build.pgo
PROFILE = "main.c:hot\n77\n2\n5\n0\n\nplat_exit\n0\n1\n3\n"


def quiet(f, *args, **kw):
    with contextlib.redirect_stdout(io.StringIO()):
        return f(*args, **kw)


class VariantTests(unittest.TestCase):
    def units(self, **kw):
        """{source under runtime/: flags} of a build whose profile flags are [-DPROF]."""
        args = Namespace(target="windows", no_game=False, **kw)
        b = build.Builder("clang", "windows", Path("obj"), 1)
        f = build.Flags([], [], [], ["-DPROF"], ["-DGEN"], ["-DGLUE"], [], [], (Path("bridge.c"), []), [], [], None)
        with patch.object(build, "synth_guest", return_value=Path("synth.c")):
            lib, _none = build.runtime_units(args, b, f, Path("obj"))
        rt = ROOT / "runtime"
        return {s.relative_to(rt).as_posix() if rt in s.parents else s.name: flags for s, _o, flags in lib}

    def test_only_our_own_runtime_code_has_a_profile(self):
        units = self.units()
        for rel, flags in units.items():
            want = rel not in ("bridge.c", "synth.c", "ui/ui_stb.c", "app/cpucheck.c") and not rel.startswith("tests/")
            self.assertEqual("-DPROF" in flags, want, rel)
        self.assertIn("-DPROF", units["platform/win32/plat_win32.c"])

    def test_a_variant_never_takes_the_normal_builds_name(self):
        self.assertEqual(pgo.suffix(False, False), "")
        self.assertEqual({pgo.suffix(True, False), pgo.suffix(False, True)}, {"-pgotrain", "-nopgo"})

    def test_the_kit_links_the_profile_runtime_only_when_training(self):
        b = build.Builder("clang", "windows", Path("obj"), 1)
        f = build.Flags([], [], [], ["-DPROF"], ["-DGEN"], ["-DGLUE"], [], [], None, [], [], None)
        for train in (False, True):
            kit, _files = build.build_kit(Namespace(target="windows", pgo_train=train), b, f, None, Path("kit"))
            self.assertEqual(any("profile" in x for x in kit.link_flags), train)
            self.assertEqual((kit.gen_flags, kit.glue_flags), (["-DGEN"], ["-DGLUE"]))

    def test_the_options_exclude_each_other(self):
        with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
            build.main(["--pgo-train", "--no-pgo"])


class TextTests(unittest.TestCase):
    def test_the_stored_form_reads_back_sorted_without_comments(self):
        llvm = "plat_exit\n# Func Hash:\n0\n# Num Counters:\n1\n# Counter Values:\n3\n\n" \
               "main.c:hot\n# Func Hash:\n77\n# Num Counters:\n2\n# Counter Values:\n5\n0\n\n"  # fmt: skip
        head, records = pgo.parse(llvm)
        self.assertEqual(pgo.to_text(head, records), PROFILE)
        self.assertEqual(pgo.parse(PROFILE)[1], sorted(records))
        self.assertEqual(pgo.to_text([":ir"], records), ":ir\n" + PROFILE)

    def test_another_format_is_refused(self):
        for bad in ("plat_exit\n0\n2\n3\n", "plat_exit\nx\n1\n3\n"):
            with self.assertRaises(pgo.PgoError):
                pgo.parse(bad)

    def test_generated_functions_and_paths_are_refused(self):
        pgo.check_names([(n, 0, [1]) for n in ("plat_exit", "vk_exec_draw.c:op_draw", "f_add", "a.c;b")])
        for bad in ("f_7000001000", "main_0001.c:fb_7000001000", "C:\\Users\\x\\a.c:hot", "/home/x/a.c:hot"):
            with self.assertRaises(pgo.PgoError, msg=bad):
                pgo.check_names([(bad, 0, [1])])

    @unittest.skipUnless(pgo.STORED.is_file(), "no stored profile yet")
    def test_the_stored_profile_is_ours_and_fits_the_repository(self):
        text = pgo.STORED.read_text(encoding="utf-8")
        self.assertLessEqual(len(text), pgo.MAX_BYTES)
        head, records = pgo.parse(text)
        pgo.check_names(records)
        self.assertEqual(pgo.to_text(head, records), text)

    def test_no_stored_profile_no_flags(self):
        with tempfile.TemporaryDirectory() as t:
            b = build.Builder("clang", "windows", Path(t), 1)
            self.assertEqual(pgo.use_flags(b, Path(t) / "none.proftext", Path(t)), [])

    def test_runs_of_an_older_training_program_are_left_out(self):
        with tempfile.TemporaryDirectory() as t, patch.object(pgo, "RAW", Path(t)):
            old, exe, new = (Path(t) / n for n in ("a.profraw", "p.exe", "b.profraw"))
            for i, p in enumerate((old, exe, new)):
                p.write_text("x", encoding="utf-8")
                os.utime(p, (1000 + i, 1000 + i))
            self.assertEqual(quiet(pgo.raw_files, exe), [new])
            self.assertEqual(pgo.raw_files(Path(t) / "none.exe"), [old, new])


PROGRAM = """#include <stdlib.h>
#include "platform/platform.h"
static volatile int sink;
static int hot(int x) { int s = 0; for (int i = 0; i < x; i++) s += i % 7 ? i : 1; return s; }
static int never(int x) { return x ? x * 3 : 7; }
static void work(void *p) { (void)p; for (int i = 0; i < 1000; i++) sink = hot(10); }
static void quit(void *p) { (void)p; plat_exit(9); }
void plat_win32_thread_ended(const char *n) { (void)n; }
void plat_linux_thread_ended(const char *n) { (void)n; }
void plat_win32_file_thread_ended(void) {}
void plat_win32_stack_thread(size_t reserved) { (void)reserved; }
int plat_win32_stack_grow(void) { return 0; }
int main(int argc, char **argv) {
    (void)argv;
    PlatThread *t[4];
    for (int i = 0; i < 4; i++) t[i] = plat_thread_start(work, NULL, 0, "work");
    for (int i = 0; i < 4; i++) plat_thread_join(t[i]);
    if (argc > 5) sink = never(argc);
    for (int i = 0; i < 4; i++) plat_thread_start(quit, NULL, 0, "quit");
    plat_exit(9);
}
"""


@unittest.skipUnless(build.find_clang(), build.NO_CLANG)
class TrainingTests(unittest.TestCase):
    """The whole round on a small program: instrumented, ended by several threads through plat_exit, merged, used."""

    def test_the_profile_is_written_merged_and_used(self):
        target, plat = ("windows", "win32") if sys.platform == "win32" else ("linux", "linux")
        with tempfile.TemporaryDirectory() as t, patch.object(pgo, "RAW", Path(t) / "raw"):
            t = Path(t)
            b = build.Builder(build.find_clang(), target, t, 1)
            if not pgo.tool(b):
                self.skipTest("no llvm-profdata")
            (t / "main.c").write_text(PROGRAM, encoding="utf-8")
            defs = ["-D_WIN32_WINNT=0x0A00"] if target == "windows" else ["-D_GNU_SOURCE"]
            flags = [*build.COMMON, *build.RUNTIME_FLAGS, *defs, f"-I{ROOT / 'runtime'}"]

            def program(name, prof, link):
                units = [(src, t / name / f"{src.stem}.o", [*flags, *prof])
                         for src in (t / "main.c", ROOT / "runtime" / "platform" / plat / f"plat_{plat}.c")]
                b.run(units)
                self.assertEqual(b.errors, [])
                exe = t / f"{name}.exe"
                libs = ["-lbcrypt"] if target == "windows" else ["-lpthread"]
                r = subprocess.run([b.clang, *(str(u[1]) for u in units), *link, "-o", str(exe), *libs],
                                   capture_output=True, text=True, check=False)  # fmt: skip
                if r.returncode and link and "profile" in r.stderr:
                    self.skipTest("this clang has no profile runtime")
                self.assertEqual(r.returncode, 0, r.stderr[-2000:])
                env = {k: v for k, v in os.environ.items() if k != "LLVM_PROFILE_FILE"}
                self.assertEqual(subprocess.run([str(exe)], env=env, timeout=30, check=False).returncode, 9)

            program("train", pgo.train_flags(b), [pgo.link_flag(b)])
            files = pgo.raw_files(t / "train.exe")
            self.assertEqual(len(files), 1)
            stored = t / "stored.proftext"
            quiet(pgo.merge, b, files, stored, t)
            counts = {n: c for n, _h, c in pgo.parse(stored.read_text(encoding="utf-8"))[1]}
            self.assertEqual(counts["main.c:hot"][0], 4000)   # atomic: no count of the four threads lost
            self.assertIn("plat_exit", counts)
            self.assertNotIn("main.c:never", counts)
            use = quiet(pgo.use_flags, b, stored, t)
            program("use", use, [])
            stored.write_text(PROFILE, encoding="utf-8", newline="\n")
            self.assertNotEqual(quiet(pgo.use_flags, b, stored, t)[0], use[0])   # another profile, other flags


if __name__ == "__main__":
    unittest.main()
