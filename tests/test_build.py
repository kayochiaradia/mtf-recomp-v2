"""Tests for the build (tools/build/build.py), the self-tests' synthetic guest (tools/build/synth_guest.py) and the
runtime's CPU check (runtime/app/cpucheck.c), without the game.

The CPU check tests compile runtime/app/cpucheck.c alone with a stand-in mtf_main and need a clang
(tools/cpu/toolchain.py); they are skipped with the reason when none is found. The gate builds the real self-test
binaries in both variants and checks their refusal too (tools/gate.py, runtime stage).
"""

import contextlib
import io
import os
import re
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

from _load import ROOT, load

build = load("tools/build/build.py", "build_tool")
toolchain = load("tools/cpu/toolchain.py", "toolchain")
synth = load("tools/build/synth_guest.py", "synth_guest")


class VariantTests(unittest.TestCase):
    def test_the_build_and_the_tools_agree_on_the_variants(self):
        self.assertEqual({k: v[0] for k, v in build.VARIANTS.items()}, toolchain.VARIANTS)
        self.assertEqual(build.VARIANTS["avx2"], ("-march=x86-64-v3", 3))
        self.assertEqual(build.VARIANTS["noavx2"], ("-march=x86-64-v2", 2))

    def test_generated_code_flags_per_variant(self):
        self.assertEqual(toolchain.GEN_FLAGS, toolchain.gen_flags("avx2"))
        v2 = toolchain.gen_flags("noavx2")
        self.assertIn("-march=x86-64-v2", v2)
        self.assertNotIn("-march=x86-64-v3", v2)
        self.assertTrue(toolchain.FMA_C.is_file())


class CodeOptionTests(unittest.TestCase):
    """The code options of the generated code (docs/dev/reference/build.md#code-options)."""

    def test_defaults_and_changes(self):
        defaults = toolchain.code_opts()
        self.assertEqual(set(defaults), set(toolchain.CODE_OPTS))
        name = next(iter(toolchain.CODE_OPTS))
        flipped = toolchain.code_opts(f"{name}={int(not defaults[name])}")
        self.assertEqual(flipped[name], not defaults[name])
        self.assertEqual({k: v for k, v in flipped.items() if k != name},
                         {k: v for k, v in defaults.items() if k != name})

    def test_a_bad_entry_keeps_the_default(self):
        err = io.StringIO()
        with contextlib.redirect_stderr(err):
            opts = toolchain.code_opts("no-such-option=1,light-passes=yes")
        self.assertEqual(opts, toolchain.code_opts())
        self.assertEqual(err.getvalue().count("ignored"), 2)

    def test_defines_name_every_define_option(self):
        opts = toolchain.code_opts()
        defs = toolchain.opt_defines(opts)
        want = [f"-D{what}={int(opts[n])}" for n, (kind, what, _d) in toolchain.CODE_OPTS.items() if kind == "define"]
        self.assertEqual(defs, want)
        for d in defs:
            self.assertIn(d, toolchain.gen_flags("avx2"))

    def test_flag_options_only_when_on(self):
        off = dict.fromkeys(toolchain.CODE_OPTS, False)
        self.assertEqual(toolchain.opt_flags(off, ["clang-that-is-not-run"]), [])


class SourceTests(unittest.TestCase):
    def test_runtime_sources_per_target(self):
        win = {p.relative_to(ROOT / "runtime").as_posix() for p in build.runtime_sources("windows", True)}
        self.assertIn("core/boot/game_glue.c", win)
        self.assertNotIn("core/boot/game_none.c", win)
        self.assertIn("cpu/fma.c", win)          # the noavx2 build's fma
        self.assertIn("app/cpucheck.c", win)
        self.assertIn("platform/win32/plat_win32.c", win)
        self.assertFalse(any(s.startswith("platform/linux/") for s in win))
        lin = {p.relative_to(ROOT / "runtime").as_posix() for p in build.runtime_sources("linux", False)}
        self.assertIn("core/boot/game_none.c", lin)
        self.assertNotIn("core/boot/game_glue.c", lin)
        self.assertIn("platform/linux/plat_linux.c", lin)
        self.assertFalse(any(s.startswith("platform/win32/") for s in lin))

    @unittest.skipUnless(sys.platform == "win32", "Windows paths")
    def test_wsl_paths(self):
        self.assertEqual(build.win_to_wsl("C:\\Users\\x\\a.c"), "/mnt/c/Users/x/a.c")


class StaleTests(unittest.TestCase):
    """The object cache: an object is rebuilt when its flags, its source or a header it includes changed."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        t = Path(self.tmp.name) / "with space"
        t.mkdir()
        self.src, self.hdr, self.obj = t / "a.c", t / "a.h", t / "a.o"
        for p in (self.src, self.hdr, self.obj):
            p.write_text("x", encoding="utf-8")
        self.obj.with_suffix(".key").write_text("k", encoding="utf-8")
        # as clang writes it: the target with its drive colon on Windows, a space as "\ ", continued lines
        esc = [str(p).replace(" ", "\\ ") for p in (self.obj, self.src, self.hdr)]
        self.obj.with_suffix(".d").write_text(f"{esc[0]}: {esc[1]} \\\n  {esc[2]}\n", encoding="utf-8")
        old = time.time() - 100
        for p in (self.src, self.hdr):
            os.utime(p, (old, old))
        self.b = build.Builder("clang", "windows" if sys.platform == "win32" else "linux", "avx2", t, 1)

    def tearDown(self):
        self.tmp.cleanup()

    def test_unchanged_is_cached(self):
        self.assertFalse(self.b.stale(self.src, self.obj, "k"))

    def test_new_flags_rebuild(self):
        self.assertTrue(self.b.stale(self.src, self.obj, "other flags"))

    def test_a_newer_header_rebuilds(self):
        new = time.time() + 100
        os.utime(self.hdr, (new, new))
        self.assertTrue(self.b.stale(self.src, self.obj, "k"))

    def test_a_missing_header_rebuilds(self):
        self.hdr.unlink()
        self.assertTrue(self.b.stale(self.src, self.obj, "k"))


class SynthGuestTests(unittest.TestCase):
    def test_results_block_matches_the_self_test(self):
        # runtime/tests/test_guest.c reads the block at the offsets synth_guest.py stores to
        text = (ROOT / "runtime" / "tests" / "test_guest.c").read_text(encoding="utf-8")
        c_offsets = {k: int(v) for k, v in re.findall(r"\b(R_[A-Z_]+) = (\d+)", text)}
        names = {"event_rc": "R_EVENT", "stack_top": "R_STACK", "create_rc": "R_CREATE", "write_handle": "R_WRITE",
                 "start_rc": "R_START", "wait_rc": "R_WAIT", "child_value": "R_CHILD", "main_tls": "R_MAIN_TLS",
                 "double": "R_DOUBLE", "child_tls": "R_CHILD_TLS"}  # fmt: skip
        for py_name, c_name in names.items():
            with self.subTest(field=py_name):
                self.assertEqual(synth.RESULTS[py_name], c_offsets[c_name])

    def test_generated_program(self):
        src = synth.generate()
        for sym in ("synth_words", "synth_word_count", "synth_base", "synth_fn_addrs", "synth_fn_ptrs",
                    "synth_fn_count", "synth_main"):  # fmt: skip
            with self.subTest(symbol=sym):
                self.assertIn(sym, src)

    @unittest.skipUnless(toolchain.find_clang(), toolchain.NO_CLANG)
    def test_generated_program_compiles_in_both_variants(self):
        with tempfile.TemporaryDirectory() as t:
            c = Path(t) / "synth_guest.c"
            c.write_text(synth.generate(), encoding="utf-8")
            for v in toolchain.VARIANTS:
                with self.subTest(variant=v):
                    flags = [f for f in toolchain.gen_flags(v) if not f.startswith("-W")]
                    r = subprocess.run([toolchain.find_clang(), *flags, "-c", f"-I{toolchain.RUNTIME_INCLUDE}",
                                        str(c), "-o", str(Path(t) / f"{v}.o")], capture_output=True, text=True,
                                       check=False)  # fmt: skip
                    self.assertEqual(r.returncode, 0, r.stderr[-2000:])


STAND_IN = 'int mtf_main(int argc, char **argv) { (void)argc; (void)argv; return 7; }\n'


@unittest.skipUnless(toolchain.find_clang(), toolchain.NO_CLANG)
class CpuCheckTests(unittest.TestCase):
    """runtime/app/cpucheck.c: a build refuses, with exit 4 and the variant to use, a CPU below its level."""

    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        t = Path(cls.tmp.name)
        (t / "standin.c").write_text(STAND_IN, encoding="utf-8")
        cpucheck = ROOT / "runtime" / "app" / "cpucheck.c"
        ext = ".exe" if sys.platform == "win32" else ""
        cls.exe = {}
        for v, (_, level) in build.VARIANTS.items():
            exe = t / f"check-{v}{ext}"
            cmd = [toolchain.find_clang(), "-O1", "-march=x86-64", f"-DMTF_CPU_LEVEL={level}", f'-DMTF_VARIANT="{v}"',
                   f"-I{cpucheck.parent}", str(cpucheck), str(t / "standin.c"), "-o", str(exe)]  # fmt: skip
            r = subprocess.run(cmd, capture_output=True, text=True, check=False)
            if r.returncode:
                raise AssertionError(r.stderr[-2000:])
            cls.exe[v] = exe
        probe = t / f"probe{ext}"
        r = subprocess.run([toolchain.find_clang(), "-O1", "-DMTF_CPU_PROBE", str(cpucheck), "-o", str(probe)],
                           capture_output=True, text=True, check=False)  # fmt: skip
        if r.returncode:
            raise AssertionError(r.stderr[-2000:])
        cls.level = int(subprocess.run([str(probe)], capture_output=True, text=True, check=True, timeout=30).stdout)

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def run_exe(self, variant, level=None):
        env = dict(os.environ)
        env.pop("MTF_TEST_CPU_LEVEL", None)
        if level:
            env["MTF_TEST_CPU_LEVEL"] = str(level)
        return subprocess.run([str(self.exe[variant])], capture_output=True, text=True, env=env, timeout=30,
                              check=False)  # fmt: skip

    def test_probe_reports_a_level(self):
        self.assertIn(self.level, (1, 2, 3))

    def test_avx2_build_refuses_a_v2_cpu(self):
        r = self.run_exe("avx2", 2)
        self.assertEqual(r.returncode, 4)
        self.assertIn("needs an x86-64-v3 processor", r.stderr)
        self.assertIn("noavx2", r.stderr)

    def test_noavx2_build_refuses_a_v1_cpu(self):
        r = self.run_exe("noavx2", 1)
        self.assertEqual(r.returncode, 4)
        self.assertIn("needs an x86-64-v2 processor", r.stderr)

    def test_a_build_runs_on_a_cpu_with_its_level(self):
        for v, (_, level) in build.VARIANTS.items():
            with self.subTest(variant=v):
                if self.level < level:
                    self.skipTest(f"this PC is x86-64-v{self.level}")
                self.assertEqual(self.run_exe(v).returncode, 7)   # the stand-in mtf_main ran


if __name__ == "__main__":
    unittest.main()
