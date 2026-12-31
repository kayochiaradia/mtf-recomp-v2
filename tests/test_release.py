"""The release package's lists (tools/release/make_release.py), without assembling one: the steps' code is whole,
nothing of the game can enter, nor a path of the builder's PC, and every shipped component has its licence text
(tools/release/licences.py). doc: docs/dev/reference/release-package.md
"""

import ast
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

from tools.release import licences
from tools.release import make_release as mr


class Package(unittest.TestCase):
    def test_the_steps_code_is_whole_and_only_from_git(self):
        names = {name for _, name in mr.code_items()}
        for need in ("tools/setup/run.py", "tools/setup/child.py", "recomp/gen.py", "tools/prepare/nup.py",
                     "tools/shaders/translate_all.py", "assets/vendor-runtimes.json"):  # fmt: skip
            self.assertIn(need, names)
        self.assertTrue({Path(n).name for n in names if "/steps/" in n} >= {"check.py", "lift.py", "finish.py"})
        self.assertFalse([n for n in names if n.startswith("build/") or "__pycache__" in n])
        self.assertTrue(any(Path(n).name.startswith("LICENSE") for n in names))

    def test_every_import_of_the_steps_code_is_in_the_package(self):
        """A module of ours that shipped code imports is shipped too; from outside only the standard library, numpy."""
        shipped = {name for _, name in mr.code_items() if name.endswith(".py")}
        ours = {p.stem for d in ("tools", "recomp", "sm86") for p in (mr.ROOT / d).rglob("*.py")}
        have = {Path(n).stem for n in shipped} | {part for n in shipped for part in Path(n).parts[:-1]}
        lacking = set()
        for name in shipped:
            for node in ast.walk(ast.parse((mr.ROOT / name).read_text("utf-8"))):
                modules = [a.name for a in node.names] if isinstance(node, ast.Import) else (
                    [node.module] if isinstance(node, ast.ImportFrom) and node.module else [])  # fmt: skip
                for module in modules:
                    last, top = module.split(".")[-1], module.split(".")[0]
                    known = last in have or top in sys.stdlib_module_names or top == "numpy"
                    if last in ours and last not in have or not known:
                        lacking.add(f"{name}: {module}")
        self.assertEqual(lacking, set())

    def test_setup_is_the_only_program_a_player_sees(self):
        nothing = mock.patch.object(mr, "sources", return_value=([], []))
        with nothing, mock.patch.object(Path, "exists", return_value=True):
            names = [name for _, name in mr.program_items()]
        self.assertEqual([n for n in names if n.endswith(".exe") and "/" not in n], [mr.SETUP])
        self.assertIn(f"files/{mr.LAUNCHER}", names)

    def test_a_file_of_the_game_is_refused(self):
        mr.refuse_game_files([(Path("a"), "kit/kit.json")])
        for name in ("main.nso", "x/copy.NUP", "game/ready.json", "fonts/shaders.pack"):
            with self.assertRaises(SystemExit, msg=name):
                mr.refuse_game_files([(Path("a"), name)])

    def test_a_file_with_the_builders_folder_is_found_in_every_spelling(self):
        home = Path("C:/Users/Some One")
        spellings = {"back": b"x C:\\Users\\Some One\\a.c", "slash": b"C:/Users/Some One/a.c",
                     "case": b"c:\\users\\some one", "json": rb'"C:\\Users\\Some One\\a"',
                     "wide": "C:\\Users\\Some One".encode("utf-16-le")}  # fmt: skip
        with tempfile.TemporaryDirectory() as tmp:
            items = []
            for name, data in {**spellings, "clean": b".\\runtime\\a.c C:/Users/Other"}.items():
                (Path(tmp) / name).write_bytes(data)
                items.append((Path(tmp) / name, name))
            home = mock.Mock(__str__=lambda _: "C:\\Users\\Some One")
            self.assertEqual(sorted(mr.private_paths(items, home)), sorted(spellings))

    def test_a_folder_cut_short_in_an_object_is_found(self):
        """nasm put `C:\\Users\\<nine letters>` in libvpx.a's objects, section name right after it."""
        with tempfile.TemporaryDirectory() as tmp:
            items = []
            for name, data in {"cut": b"C:\\Users\\Alexandri.text", "other": b"C:\\Users\\Alexander\\a.c"}.items():
                (Path(tmp) / name).write_bytes(data)
                items.append((Path(tmp) / name, name))
            home = mock.Mock(__str__=lambda _: "C:\\Users\\AlexandriaSmith")
            self.assertEqual(mr.private_paths(items, home), ["cut"])


def crate(folder: Path, name: str, files: dict[str, str], source: str | None = "registry") -> dict:
    root = folder / name
    root.mkdir()
    for f, text in files.items():
        (root / f).write_text(text, "utf-8")
    return {"id": name, "name": name, "version": "1.0.0", "license": "MIT", "source": source,
            "manifest_path": str(root / "Cargo.toml")}  # fmt: skip


class Licences(unittest.TestCase):
    """tools/release/licences.py. doc: docs/dev/reference/release-package.md#the-licence-texts"""

    def test_every_shipped_component_has_a_text(self):
        """The components of the package that are not our own code: one that leaves the list fails here."""
        with tempfile.TemporaryDirectory() as tmp:
            llvm, cargo = Path(tmp) / "llvm", Path(tmp) / "rust" / "bin" / "cargo.exe"
            with mock.patch.object(licences.launcher_exe, "find_cargo", return_value=cargo):
                items = licences.fetched() + licences.toolchain(llvm) + licences.kept()
        names = {name for _, name in items}
        self.assertEqual(len(names), len(items), "two texts in one place")
        for need in ("renhdrum/LICENSE-MIT", "renhdrum/LICENSE-APACHE", "renhdrum/NOTICE", "renhdrum/opus-COPYING",
                     "sdl3/LICENSE.txt", "sdl3/hidapi-LICENSE-bsd.txt", "sdl3/hdrumble-patches-LICENSE",
                     "libvpx/LICENSE", "libvpx/PATENTS", "libvpx/AUTHORS", "libusb/COPYING", "smaa/LICENSE.txt",
                     "shaderc/LICENSE", "spirv-tools/LICENSE", "glslang/LICENSE.txt", "vulkan-headers/LICENSE.md",
                     "mingw-w64/COPYING.MinGW-w64-runtime.txt", "mingw-w64/COPYING.winpthreads.txt",
                     "rust/COPYRIGHT-library.html", "python/LICENSE.openssl-3.txt", "python/LICENSE.bzip2.txt",
                     "python/cpython-incorporated.rst"):  # fmt: skip
            self.assertIn(need, names)
        self.assertTrue([n for n in names if n.startswith("libusb/libusb-") and n.endswith(".tar.bz2")])

    def test_the_texts_are_found_by_the_pins(self):
        pin = licences.deps.RENHDRUM_SRC
        moved = type(pin)(pin.name, "9.9.9", pin.url, pin.sha256, "RenHDrum-9.9.9", pin.licence)
        with mock.patch.object(licences.deps, "RENHDRUM_SRC", moved):
            notice = next(p for p, name in licences.fetched() if name == "renhdrum/NOTICE")
        self.assertEqual(notice.parent.name, "RenHDrum-9.9.9")

    def test_the_kept_texts_are_all_in_the_repository_and_named(self):
        readme = (licences.TEXTS / "README.md").read_text("utf-8")
        for folder in (p for p in licences.TEXTS.iterdir() if p.is_dir()):
            self.assertIn(f"`{folder.name}/", readme)
            self.assertTrue(all(p.stat().st_size > 200 for p in folder.iterdir()))
        for folder in licences.CRATE_TEXTS.values():
            self.assertTrue((licences.TEXTS / folder).is_dir(), folder)

    def test_crates_are_the_linked_ones_only(self):
        def dep(name, kind):
            return {"pkg": name, "dep_kinds": [{"kind": kind}]}

        def package(name, source="registry"):
            return {"id": name, "name": name, "version": "1", "source": source}

        metadata = {"packages": [package("mtf-setup", None), package("a"), package("b"), package("built"),
                                 package("tested")],
                    "resolve": {"nodes": [
                        {"id": "mtf-setup", "deps": [dep("a", None), dep("tested", "dev"), dep("built", "build")]},
                        {"id": "a", "deps": [dep("b", None)]}, {"id": "b", "deps": []},
                        {"id": "built", "deps": []}, {"id": "tested", "deps": []}]}}  # fmt: skip
        self.assertEqual([p["name"] for p in licences.linked_crates(metadata)], ["a", "b"])

    def test_a_text_is_written_once_and_a_gpl_option_left_out(self):
        with tempfile.TemporaryDirectory() as tmp:
            made = [crate(Path(tmp), "one", {"LICENSE-MIT": "the text", "LICENSE-GPLv2": "copyleft"}),
                    crate(Path(tmp), "two", {"LICENSE": "the text\n"}), crate(Path(tmp), "egui", {})]  # fmt: skip
            text = licences.crates_file(made)
        self.assertEqual(text.count("the text"), 1)
        self.assertIn("one 1.0.0 (MIT), LICENSE-MIT\ntwo 1.0.0 (MIT), LICENSE\n", text)
        self.assertIn("Emil Ernerfeldt", text)
        self.assertNotIn("copyleft", text)

    def test_a_crate_without_a_text_stops_the_package(self):
        with tempfile.TemporaryDirectory() as tmp:
            with self.assertRaisesRegex(licences.NoLicence, "bare 1.0.0"):
                licences.crates_file([crate(Path(tmp), "bare", {"README.md": "no"})])

    def test_a_missing_text_is_reported_not_skipped(self):
        with tempfile.TemporaryDirectory() as tmp:
            with (mock.patch.object(licences, "crates", return_value=[]),
                  mock.patch.object(licences.deps, "DEPS", Path(tmp) / "none")):  # fmt: skip
                _, missing = licences.collect(Path(tmp), Path(tmp) / "work")
        self.assertTrue([m for m in missing if "stb_truetype.h" in m])
        self.assertTrue([m for m in missing if "COPYING.winpthreads.txt" in m])


if __name__ == "__main__":
    unittest.main()
