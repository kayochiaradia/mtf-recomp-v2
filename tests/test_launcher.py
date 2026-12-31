"""Tests for the launcher's build and gate side (tools/build/launcher_exe.py), without the game or running cargo.

The Rust code's own tests run in the gate's launcher step (`cargo test`); here: the pinned toolchain is found by path
the way the build and the gate rely on, the checks are the ones tools/gate.py documents, and the version the program
carries is the project's.
"""

import os
import tempfile
import tomllib
import unittest
from pathlib import Path
from unittest.mock import patch

from _load import ROOT, load

launcher_exe = load("tools/build/launcher_exe.py", "launcher_exe")


class ToolchainTests(unittest.TestCase):
    def test_the_pinned_channel_is_read_from_the_toolchain_file(self):
        pinned = tomllib.loads((ROOT / "launcher" / "rust-toolchain.toml").read_text(encoding="utf-8"))
        self.assertEqual(launcher_exe.channel(), pinned["toolchain"]["channel"])
        self.assertTrue(launcher_exe.toolchain_name().startswith(launcher_exe.channel() + "-"))

    def test_mtf_cargo_names_the_toolchain_and_a_missing_file_is_none(self):
        with tempfile.TemporaryDirectory() as tmp:
            cargo = Path(tmp) / "cargo.exe"
            cargo.write_bytes(b"")
            self.assertEqual(launcher_exe.find_cargo({launcher_exe.CARGO_ENV: str(cargo)}), cargo)
            self.assertIsNone(launcher_exe.find_cargo({launcher_exe.CARGO_ENV: str(Path(tmp) / "none.exe")}))

    def test_rustup_home_is_searched_for_the_pinned_toolchain_only(self):
        with tempfile.TemporaryDirectory() as tmp:
            self.assertIsNone(launcher_exe.find_cargo({"RUSTUP_HOME": tmp}))
            bin_dir = Path(tmp) / "toolchains" / launcher_exe.toolchain_name() / "bin"
            bin_dir.mkdir(parents=True)
            other = Path(tmp) / "toolchains" / "0.0.1-other" / "bin"
            other.mkdir(parents=True)
            (other / "cargo.exe").write_bytes(b"")
            (other / "cargo").write_bytes(b"")
            self.assertIsNone(launcher_exe.find_cargo({"RUSTUP_HOME": tmp}))
            for name in ("cargo.exe", "cargo"):
                (bin_dir / name).write_bytes(b"")
            self.assertEqual(launcher_exe.find_cargo({"RUSTUP_HOME": tmp}).parent, bin_dir)

    def test_the_toolchains_bin_folder_comes_first_on_the_path(self):
        env = launcher_exe.cargo_env(Path("x") / "bin" / "cargo.exe", {"MTF_WINDRES": "w"})
        self.assertTrue(env["PATH"].startswith(str(Path("x") / "bin")))
        self.assertEqual(env["MTF_WINDRES"], "w")

    def test_a_missing_toolchain_says_how_to_install_it(self):
        text = launcher_exe.no_toolchain()
        self.assertIn(launcher_exe.toolchain_name(), text)
        self.assertIn("rustup toolchain install", text)
        self.assertIn(launcher_exe.CARGO_ENV, text)

    @unittest.skipUnless(os.name == "nt", "Windows raw DLL imports")
    def test_import_tool_path_with_spaces_is_one_rustc_argument(self):
        home = {"USERPROFILE": tempfile.gettempdir(), "HOME": tempfile.gettempdir()}
        with tempfile.TemporaryDirectory(prefix="llvm tools ") as tmp, patch.dict(os.environ, home, clear=True):
            dlltool = Path(tmp) / "llvm-dlltool.exe"
            dlltool.touch()
            cargo = Path("cargo.exe")
            clang = str(Path(tmp) / "clang.exe")
            env = launcher_exe.cargo_env(cargo, clang=clang)
            self.assertEqual(env["CARGO_ENCODED_RUSTFLAGS"].split("\x1f")[-1], f"-Cdlltool={dlltool}")
            override = launcher_exe.cargo_env(cargo, {"RUSTFLAGS": "-Cdebuginfo=1"}, clang)
            self.assertNotIn("CARGO_ENCODED_RUSTFLAGS", override)

    def test_the_programs_carry_no_path_of_this_pc(self):
        with patch.dict(os.environ, {"CARGO_HOME": str(Path("D:/crates"))}):
            for name in [k for k in os.environ if k.endswith("RUSTFLAGS")]:
                del os.environ[name]
            flags = launcher_exe.cargo_env(Path("cargo.exe"))["CARGO_ENCODED_RUSTFLAGS"].split("\x1f")
        # the last match wins: the folders inside the user's come after it
        places = ((Path.home(), "~"), (Path("D:/crates"), "cargo"), (ROOT, "."))
        self.assertEqual(flags, [f"--remap-path-prefix={place}={name}" for place, name in places])


class CommandTests(unittest.TestCase):
    def test_every_call_is_locked_and_offline(self):
        calls = [launcher_exe.build_command()] + [args for name, args in launcher_exe.CHECKS if name != "fmt"]
        for args in calls:
            self.assertIn("--locked", args)
            self.assertIn("--offline", args)

    def test_the_gate_checks_are_format_lints_as_errors_and_tests(self):
        names = [name for name, _ in launcher_exe.CHECKS]
        self.assertEqual(names, ["fmt", "clippy", "test"])
        checks = dict(launcher_exe.CHECKS)
        self.assertIn("--check", checks["fmt"])
        self.assertEqual(checks["clippy"][-2:], ["-D", "warnings"])

    def test_the_release_build_selects_both_public_binaries(self):
        args = launcher_exe.build_command()
        self.assertIn("--release", args)
        self.assertEqual([args[i + 1] for i, arg in enumerate(args) if arg == "--bin"],
                         [launcher_exe.PROGRAM, launcher_exe.SETUP_PROGRAM])

    def test_windres_is_looked_for_beside_clang(self):
        with tempfile.TemporaryDirectory() as tmp:
            clang = Path(tmp) / "clang.exe"
            self.assertIsNone(launcher_exe.windres_beside(str(clang)))
            self.assertIsNone(launcher_exe.windres_beside(None))
            windres = Path(tmp) / "llvm-windres.exe"
            windres.write_bytes(b"")
            self.assertEqual(launcher_exe.windres_beside(str(clang)), windres)

    def test_install_copies_only_when_the_program_changed(self):
        with tempfile.TemporaryDirectory() as tmp:
            built = Path(tmp) / "built.exe"
            built.write_bytes(b"one")
            to = Path(tmp) / "out" / "MTF Recomp.exe"
            self.assertTrue(launcher_exe.install(built, to))
            self.assertFalse(launcher_exe.install(built, to))
            built.write_bytes(b"three")
            self.assertTrue(launcher_exe.install(built, to))
            self.assertEqual(to.read_bytes(), b"three")

            built.write_bytes(b"other")
            os.utime(built, (1_000_000, 1_000_000))
            self.assertTrue(launcher_exe.install(built, to))
            self.assertEqual(to.read_bytes(), b"other")

    @unittest.skipUnless(os.name == "posix", "Unix executable permissions")
    def test_install_repairs_lost_execute_bit(self):
        with tempfile.TemporaryDirectory() as tmp:
            source, target = Path(tmp) / "built", Path(tmp) / "installed"
            for file in (source, target):
                file.write_bytes(b"same program")
            source.chmod(0o755)
            target.chmod(0o644)
            self.assertTrue(launcher_exe.install(source, target))
            self.assertTrue(target.stat().st_mode & 0o100)
            self.assertFalse(launcher_exe.install(source, target))

    def test_failed_copy_preserves_the_installed_program(self):
        def interrupted_copy(source, destination):
            Path(destination).write_bytes(source.read_bytes()[:1])
            raise OSError("disk full")

        with tempfile.TemporaryDirectory() as tmp:
            built = Path(tmp) / "built.exe"
            built.write_bytes(b"updated")
            to = Path(tmp) / "out" / "MTF Recomp.exe"
            to.parent.mkdir()
            to.write_bytes(b"old")
            with patch.object(launcher_exe.shutil, "copy2", side_effect=interrupted_copy):
                with self.assertRaisesRegex(OSError, "disk full"):
                    launcher_exe.install(built, to)
            self.assertEqual(to.read_bytes(), b"old")
            self.assertEqual(list(to.parent.iterdir()), [to])


class VersionTests(unittest.TestCase):
    def test_the_program_carries_the_projects_version(self):
        project = tomllib.loads((ROOT / "pyproject.toml").read_text(encoding="utf-8"))["project"]["version"]
        workspace = tomllib.loads((ROOT / "launcher" / "Cargo.toml").read_text(encoding="utf-8"))
        self.assertEqual(workspace["workspace"]["package"]["version"], project)

    def test_the_lock_file_is_committed_beside_the_workspace(self):
        self.assertTrue((ROOT / "launcher" / "Cargo.lock").is_file())


if __name__ == "__main__":
    unittest.main()
