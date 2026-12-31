"""Tests for the build (tools/build/build.py), the runtime kit and the link-only mode (tools/build/runtime_kit.py,
link_game.py, link_check.py), the self-tests' synthetic guest (tools/build/synth_guest.py) and the runtime's CPU check
(runtime/app/cpucheck.c), without the game.

The CPU check tests compile runtime/app/cpucheck.c alone with a stand-in mtf_main and need a clang
(tools/cpu/toolchain.py); they are skipped with the reason when none is found. The gate builds the real self-test
binaries and checks their refusal too (tools/gate.py, runtime stage).
"""

import contextlib
import io
import json
import os
import re
import subprocess
import sys
import tempfile
import time
import unittest
from argparse import Namespace
from pathlib import Path
from unittest.mock import patch

from _load import ROOT, load

build = load("tools/build/build.py", "build_tool")
toolchain = load("tools/cpu/toolchain.py", "toolchain")
synth = load("tools/build/synth_guest.py", "synth_guest")
kits = build.runtime_kit      # the modules build.py itself uses (tools/build is on the path once it is loaded)
link = build.link_game
link_check = load("tools/build/link_check.py", "link_check")


@unittest.skipUnless(os.name == "nt", "Windows Bash launchers")
class BuildToolTests(unittest.TestCase):
    def test_wsl_launchers_do_not_hide_native_bash(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            aliases = [root / "Microsoft/WindowsApps", root / "System32"]
            native, fallback = root / "custom", root / "Git/usr/bin"
            for folder in [*aliases, native, fallback]:
                folder.mkdir(parents=True)
                (folder / "bash.exe").touch()
            with patch.dict(os.environ, SystemRoot=temp, LOCALAPPDATA=temp, ProgramFiles=temp):
                os.environ["PATH"] = os.pathsep.join(map(str, [*aliases, native]))
                self.assertEqual(Path(build.deps._tool("bash")), native / "bash.exe")
                os.environ["PATH"] = os.pathsep.join(map(str, aliases))
                self.assertEqual(Path(build.deps._tool("bash")), fallback / "bash.exe")
                (fallback / "bash.exe").unlink()
                with self.assertRaises(build.deps.DepsError):
                    build.deps._tool("bash")


class LevelTests(unittest.TestCase):
    """One CPU level, x86-64-v3 (docs/dev/reference/build.md#the-cpu-level, decision 0016)."""

    def test_one_level_for_the_build_and_the_tools(self):
        self.assertEqual(toolchain.MARCH, "-march=x86-64-v3")
        self.assertEqual(build.MARCH, toolchain.MARCH)
        self.assertEqual(toolchain.GEN_FLAGS, toolchain.gen_flags())
        self.assertIn(toolchain.MARCH, toolchain.GEN_FLAGS)
        self.assertEqual([f for f in toolchain.GEN_FLAGS if f.startswith("-march=")], [toolchain.MARCH])
        self.assertFalse((ROOT / "runtime" / "cpu" / "fma.c").exists())   # x86-64-v3 has FMA: no software fma
        h = (ROOT / "runtime" / "app" / "cpucheck.h").read_text(encoding="utf-8")
        self.assertIn("#define MTF_CPU_LEVEL 3 ", h)
        self.assertIn(f'#define MTF_BUILD "{toolchain.BUILD}"', h)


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
            self.assertIn(d, toolchain.gen_flags())

    def test_flag_options_only_when_on(self):
        off = dict.fromkeys(toolchain.CODE_OPTS, False)
        self.assertEqual(toolchain.opt_flags(off, ["clang-that-is-not-run"]), [])

    def test_every_variant_has_its_own_names(self):
        def names(code="", train=False, off=False):
            a = Namespace(code_opts=code, pgo_train=train, no_pgo=off)
            build.name_variant(a)
            return a.gen_variant, a.variant

        self.assertEqual(names(), ("", ""))
        self.assertEqual(names("light-passes=1"), ("", ""))   # the default, said aloud
        self.assertEqual(names(off=True), ("", "-nopgo"))     # the generated code is the normal build's
        self.assertEqual(names("light-passes=0", train=True), ("-no-light-passes", "-no-light-passes-pgotrain"))


class SourceTests(unittest.TestCase):
    def test_runtime_sources_per_target(self):
        win = {p.relative_to(ROOT / "runtime").as_posix() for p in build.runtime_sources("windows", True)}
        self.assertIn("core/boot/game_glue.c", win)
        self.assertNotIn("core/boot/game_none.c", win)
        self.assertIn("app/cpucheck.c", win)
        self.assertIn("platform/win32/plat_win32.c", win)
        self.assertFalse(any(s.startswith("platform/linux/") for s in win))
        lin = {p.relative_to(ROOT / "runtime").as_posix() for p in build.runtime_sources("linux", False)}
        self.assertIn("core/boot/game_none.c", lin)
        self.assertNotIn("core/boot/game_glue.c", lin)
        self.assertIn("platform/linux/plat_linux.c", lin)
        self.assertFalse(any(s.startswith("platform/win32/") for s in lin))

    @unittest.skipUnless(sys.platform == "win32", "Windows paths")
    def test_the_runtimes_objects_carry_no_path_of_this_pc(self):
        clang = Path.home() / "tools" / "llvm" / "bin" / "clang.exe"
        maps = build.path_maps(build.Builder(str(clang), "windows", Path("obj"), 1))
        # the last match wins: the folders inside the user's come after it
        self.assertEqual([m.rsplit("=", 1)[1] for m in maps], ["~", "llvm-mingw", "."])
        self.assertIn(str(build.ROOT), maps[-1])
        self.assertIn(str(Path.home() / "tools" / "llvm"), maps[1])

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
        self.b = build.Builder("clang", "windows" if sys.platform == "win32" else "linux", t, 1)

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


def made_kit(root: Path, **changes) -> object:
    """A kit's description over root, with every file it names written (made-up bytes)."""
    k = kits.Kit("linux", "x86-64-v3", "mtf-recomp", ["runtime", "runtime/cpu"], ["-O2", "-DMTF_BUILD=\"avx2\""],
                 ["-O1", "-w"], ["-march=x86-64-v3"], ["libvpx.a", "-lm"], ["res.o"], **changes)
    k.root = root
    for name in (k.library, *k.sources, *k.objects, "libvpx.a"):
        (root / name).parent.mkdir(parents=True, exist_ok=True)
        (root / name).write_text("x", encoding="utf-8")
    (root / kits.KIT_FILE).write_text(k.to_json(), encoding="utf-8")
    return k


class KitTests(unittest.TestCase):
    """The runtime kit (docs/dev/reference/build.md#the-runtime-kit): its description, its files, its archive."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name) / "kit é"

    def tearDown(self):
        self.tmp.cleanup()

    def test_a_kit_reads_back_as_written(self):
        k = made_kit(self.root)
        got = kits.load(self.root)
        self.assertEqual((got.target, got.cpu, got.libs, got.objects, got.glue_flags),
                         (k.target, k.cpu, k.libs, k.objects, k.glue_flags))
        self.assertEqual(got.lib_args(), [str(self.root / "libvpx.a"), "-lm"])
        self.assertNotIn("root", json.loads((self.root / kits.KIT_FILE).read_text(encoding="utf-8")))

    def test_what_is_wrong_with_a_kit_is_said(self):
        with self.assertRaisesRegex(kits.KitError, "not a runtime kit"):
            kits.load(self.root)
        made_kit(self.root)
        (self.root / "runtime/cpu/simd.h").unlink()
        with self.assertRaisesRegex(kits.KitError, "lacks runtime/cpu/simd.h"):
            kits.load(self.root)
        d = json.loads((self.root / kits.KIT_FILE).read_text(encoding="utf-8"))
        (self.root / kits.KIT_FILE).write_text(json.dumps({**d, "format": 99}), encoding="utf-8")
        with self.assertRaisesRegex(kits.KitError, "format 99"):
            kits.load(self.root)

    def test_the_sources_are_the_glues_headers(self):
        """SOURCES holds every runtime header the glue and the generated C (cpu.h, simd.h) include, found as clang
        finds them through the kit's include folders; nothing else under runtime/ is needed."""
        todo, seen = [kits.GLUE, "runtime/cpu/cpu.h", "runtime/cpu/simd.h"], set()
        while todo:
            rel = todo.pop()
            if rel in seen:
                continue
            seen.add(rel)
            text = (ROOT / rel).read_text(encoding="utf-8")
            for name in re.findall(r'^#include "([^"]+)"', text, re.M):
                for d in [str(Path(rel).parent), *build.INCLUDES]:
                    if (ROOT / d / name).is_file():
                        todo.append((Path(d) / name).as_posix())
                        break
        self.assertEqual(seen, set(kits.SOURCES))

    def test_unlisted_headers_are_found_in_dependency_files(self):
        d = Path(self.tmp.name) / "glue.d"
        cpu, log = ROOT / "runtime/cpu/cpu.h", ROOT / "runtime/core/base/log.h"
        d.write_text(f"glue.o: {cpu} \\\n {log} /usr/include/stdio.h\n", encoding="utf-8")
        self.assertEqual(kits.check_sources([d]), ["runtime/core/base/log.h"])

    def test_response_file_paths_read_alike_everywhere(self):
        self.assertEqual(kits.quote("C:\\a b\\c.o"), '"C:/a b/c.o"')
        self.assertEqual(kits.quote("/tmp/x é/y.o"), '"/tmp/x é/y.o"')

    def test_the_archive_is_made_once_with_portable_flags(self):
        """The archiver gets `qcsD`, the archive and a response file (nothing only llvm-ar or only GNU ar takes); an
        unchanged list of members leaves the library alone."""
        members = []
        for n in ("a", "b"):
            m = Path(self.tmp.name) / f"{n} é.o"
            m.write_text(n, encoding="utf-8")
            members.append(m)
        rec = Path(self.tmp.name) / "fake_ar.py"
        rec.write_text("import sys, pathlib\npathlib.Path(sys.argv[2]).write_text(repr(sys.argv[1:]), "
                       "encoding='utf-8')\n", encoding="utf-8")
        b = build.Builder("clang", "windows" if sys.platform == "win32" else "linux", Path(self.tmp.name), 1)
        old = kits._ARCHIVER.copy()
        kits._ARCHIVER[(b.clang, b.via_wsl)] = [sys.executable, str(rec)]
        try:
            lib, rsp = Path(self.tmp.name) / "lib.a", Path(self.tmp.name) / "lib.rsp"
            self.assertTrue(kits.archive(b, members, lib, rsp))
            argv = eval(lib.read_text(encoding="utf-8"))  # noqa: S307  (the fake archiver's own repr)
            self.assertEqual(argv[0], "qcsD")
            self.assertEqual(argv[2], f"@{rsp}")
            self.assertEqual(rsp.read_text(encoding="utf-8").splitlines(), [kits.quote(str(m)) for m in members])
            self.assertFalse(kits.archive(b, members, lib, rsp))          # nothing changed
            self.assertTrue(kits.archive(b, members[:1], lib, rsp))      # the list changed
        finally:
            kits._ARCHIVER.clear()
            kits._ARCHIVER.update(old)


class LinkOnlyTests(unittest.TestCase):
    """The link-only mode's inputs (docs/dev/reference/build.md#the-link-only-mode), without a compiler."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.gen = Path(self.tmp.name) / "generated" / "1.1.1"
        for rel, text in link_check.STANDIN.items():
            (self.gen / rel).parent.mkdir(parents=True, exist_ok=True)
            (self.gen / rel).write_text(text, encoding="utf-8")
        nro = {"name": "nro0", "kind": "nro", "base": "0x7001e00000", "size": "0x1000"}
        layout = json.loads(link_check.STANDIN["layout.json"])
        layout["modules"] += [nro, {"name": "sdk", "kind": "nso", "base": "0x7000e00000", "size": "0x1000"}]
        (self.gen / "layout.json").write_text(json.dumps(layout), encoding="utf-8")
        (self.gen / "nro0").mkdir()
        (self.gen / "nro0" / "manifest.json").write_text(json.dumps({"module": "nro0", "kind": "nro",
                                                                      "file_sha256": "ab" * 32}), encoding="utf-8")

    def tearDown(self):
        self.tmp.cleanup()

    def test_the_glue_header_names_the_lifted_modules(self):
        out = Path(self.tmp.name) / "glue"
        link.write_glue_header(self.gen, out)
        h = (out / link.GLUE_HEADER).read_text(encoding="utf-8")
        self.assertIn("#define MOD_LIFTED(X) X(main, MAIN) X(nro0, NRO0)\n", h)   # sdk has no generated C here
        self.assertIn(f'#define NRO_LIFTED(X) X(nro0, NRO0, "{"ab" * 32}")\n', h)
        self.assertIn("#define GAME_MATCH_STEP_SITES 0\n", h)    # manifests without the count: no hook
        before = (out / link.GLUE_HEADER).stat().st_mtime_ns
        link.write_glue_header(self.gen, out)                    # unchanged: not written again
        self.assertEqual((out / link.GLUE_HEADER).stat().st_mtime_ns, before)

    def test_units_compile_against_the_kit(self):
        root = Path(self.tmp.name) / "kit"
        k = made_kit(root)
        obj = Path(self.tmp.name) / "work"
        b = build.Builder("clang", "linux" if sys.platform != "win32" else "windows", obj, 1)
        units = link.game_units(b, k, root, self.gen, "9.9.9", obj)
        glue, *chunks = units
        self.assertEqual(glue[0], root / kits.GLUE)
        self.assertEqual(glue[1], obj / "runtime/core/boot/game_glue.o")
        self.assertEqual(glue[2][:2], k.glue_flags)
        self.assertIn('-DGAME_VERSION="9.9.9"', glue[2])
        inc = [f"-I{root / 'runtime'}", f"-I{root / 'runtime/cpu'}", f"-I{obj / 'glue'}", f"-I{self.gen}"]
        self.assertEqual(glue[2][-4:], inc)
        self.assertEqual([u[1].relative_to(obj).as_posix() for u in chunks], ["gen/main/main_0000.o",
                                                                              "gen/main/main_table.o"])
        self.assertEqual(chunks[0][2], [*k.gen_flags, *inc])


class MarkerTests(unittest.TestCase):
    def test_the_marker_and_exit_code_are_the_runtimes(self):
        h = (ROOT / "runtime/core/base/folders.h").read_text(encoding="utf-8")
        self.assertIn(f'#define FOLDERS_MARKER "{link_check.MARKER}"', h)
        self.assertIn(f'#define FOLDERS_DATA_ENV "{link_check.DATA_ENV}"', h)
        main = (ROOT / "runtime/app/main.c").read_text(encoding="utf-8")
        self.assertIn(f"if (!data_writable()) return {link_check.EXIT_DATA};", main)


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
    def test_generated_program_compiles(self):
        with tempfile.TemporaryDirectory() as t:
            c = Path(t) / "synth_guest.c"
            c.write_text(synth.generate(), encoding="utf-8")
            flags = [f for f in toolchain.gen_flags() if not f.startswith("-W")]
            r = subprocess.run([toolchain.find_clang(), *flags, "-c", f"-I{toolchain.RUNTIME_INCLUDE}", str(c), "-o",
                                str(Path(t) / "synth.o")], capture_output=True, text=True, check=False)  # fmt: skip
            self.assertEqual(r.returncode, 0, r.stderr[-2000:])


STAND_IN = 'int mtf_main(int argc, char **argv) { (void)argc; (void)argv; return 7; }\n'


@unittest.skipUnless(toolchain.find_clang(), toolchain.NO_CLANG)
class CpuCheckTests(unittest.TestCase):
    """runtime/app/cpucheck.c: a CPU below x86-64-v3 is refused with exit 4, what it lacks, and that no build runs."""

    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        t = Path(cls.tmp.name)
        (t / "standin.c").write_text(STAND_IN, encoding="utf-8")
        cpucheck = ROOT / "runtime" / "app" / "cpucheck.c"
        cls.exe = t / ("check.exe" if sys.platform == "win32" else "check")
        cmd = [toolchain.find_clang(), "-O1", "-march=x86-64", "-Wall", "-Wextra", "-Werror", f"-I{cpucheck.parent}",
               str(cpucheck), str(t / "standin.c"), "-o", str(cls.exe)]  # fmt: skip
        r = subprocess.run(cmd, capture_output=True, text=True, check=False)
        if r.returncode:
            raise AssertionError(r.stderr[-2000:])

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def run_exe(self, level=None):
        env = dict(os.environ)
        env.pop("MTF_TEST_CPU_LEVEL", None)
        if level:
            env["MTF_TEST_CPU_LEVEL"] = str(level)
        return subprocess.run([str(self.exe)], capture_output=True, text=True, env=env, timeout=30, check=False)

    def test_a_v2_cpu_is_told_what_it_lacks(self):
        r = self.run_exe(2)
        self.assertEqual(r.returncode, 4)
        self.assertTrue(r.stderr.rstrip().endswith("This processor lacks AVX (with the operating system's YMM state), "
                                                   "AVX2, BMI1, BMI2, F16C, FMA, LZCNT, MOVBE."), r.stderr)
        self.assertIn("built for x86-64-v3 processors only", r.stderr)
        self.assertIn("no build of it runs on older ones", r.stderr)
        self.assertNotIn("SSE4.2", r.stderr)
        self.assertNotIn("variant", r.stderr)

    def test_a_v1_cpu_lacks_the_v2_features_too(self):
        r = self.run_exe(1)
        self.assertEqual(r.returncode, 4)
        self.assertIn("lacks SSE3, SSSE3, SSE4.1, SSE4.2, POPCNT, CMPXCHG16B, LAHF/SAHF, AVX", r.stderr)

    def test_this_cpu_runs_it_or_is_told_why(self):
        r = self.run_exe()
        if r.returncode == 4:
            self.assertIn("This processor lacks", r.stderr)   # a PC below x86-64-v3: no build of the game runs on it
        else:
            self.assertEqual(r.returncode, 7, r.stderr)   # the stand-in mtf_main ran


if __name__ == "__main__":
    unittest.main()
