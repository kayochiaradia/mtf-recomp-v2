"""The release package's lists (tools/release/make_release.py), without assembling one: the steps' code is whole, and
nothing of the game can enter. doc: docs/dev/reference/release-package.md
"""

import ast
import sys
import unittest
from pathlib import Path
from unittest import mock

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


if __name__ == "__main__":
    unittest.main()
