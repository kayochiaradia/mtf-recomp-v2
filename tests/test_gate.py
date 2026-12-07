"""Tests for the coverage check of tools/gate.py, on temporary tables."""

import tempfile
import unittest
from pathlib import Path

from _load import load

gate = load("tools/gate.py", "gate")
mk = gate.coverage_make


class CoverageCheckTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name)
        (self.root / "runtime").mkdir()
        (self.root / "runtime" / "x.c").write_text("//\n")
        (self.root / "tests").mkdir()
        (self.root / "tests" / "t.py").write_text("#\n")
        self.survey = self.root / "imports.tsv"
        self.survey.write_text("m\tC\tmodule\t\ta\nm\tC\tmodule\t\tb\n", encoding="utf-8")
        self.table = self.root / "coverage.tsv"

    def tearDown(self):
        self.tmp.cleanup()

    def write(self, *rows):
        base = {"kind": "import", "namespace": "C", "state": "todo", "where": "", "test": "", "note": ""}
        mk.write_coverage(self.table, [{**base, **r} for r in rows])

    def check(self, **kw):
        return gate.check_coverage(self.root, self.survey, self.table, **kw)

    def test_all_todo_passes_but_strict_fails(self):
        self.write({"symbol": "a"}, {"symbol": "b"})
        errors, _, counts = self.check()
        self.assertEqual((errors, counts["todo"]), ([], 2))
        self.assertEqual(len(self.check(strict=True)[0]), 2)

    def test_missing_symbol_fails(self):
        self.write({"symbol": "a"})
        self.assertTrue(any("no row for imported symbol b" in e for e in self.check()[0]))

    def test_missing_table_fails_with_survey(self):
        self.assertTrue(self.check()[0])

    def test_state_needs_where_and_test(self):
        self.write({"symbol": "a", "state": "host"}, {"symbol": "b", "state": "lifted"})
        errors = self.check()[0]
        self.assertEqual(len(errors), 3)  # a: where + test, b: where
        self.write(
            {"symbol": "a", "state": "host", "where": "runtime/x.c", "test": "tests/t.py"},
            {"symbol": "b", "state": "kernel", "where": "runtime/x.c;tests/t.py"},
        )
        self.assertEqual(self.check()[0], [])

    def test_nonexistent_and_escaping_paths(self):
        for bad in ("runtime/nope.c", "../outside", str(Path(self.tmp.name).resolve()), ""):
            self.write({"symbol": "a", "state": "kernel", "where": bad}, {"symbol": "b"})
            self.assertTrue(self.check()[0], bad)

    def test_invalid_state_and_duplicates(self):
        self.write({"symbol": "a", "state": "stub"}, {"symbol": "b"}, {"symbol": "b"})
        errors = self.check()[0]
        self.assertTrue(any("stub" in e for e in errors))
        self.assertTrue(any("duplicate" in e for e in errors))

    def test_other_kinds_need_no_survey_and_bad_kind_fails(self):
        self.write(
            {"symbol": "a"}, {"symbol": "b"}, {"symbol": "ThreadX", "kind": "svc"}, {"symbol": "a", "kind": "nvn"}
        )
        errors, warnings, counts = self.check()
        self.assertEqual((errors, warnings), ([], []))  # same symbol in two kinds is fine, none is "extra"
        self.assertEqual(counts["todo"], 4)
        self.write({"symbol": "a"}, {"symbol": "b"}, {"symbol": "q", "kind": "gl"})
        self.assertTrue(any("kind 'gl'" in e for e in self.check()[0]))
        self.write({"symbol": "a"}, {"symbol": "b"}, {"symbol": "q", "kind": "svc", "state": "host"})
        self.assertEqual(len(self.check()[0]), 2)  # an svc host row still needs where and test

    def test_svc_row_does_not_satisfy_an_import(self):
        self.write({"symbol": "a"}, {"symbol": "b", "kind": "svc"})
        self.assertTrue(any("no row for imported symbol b" in e for e in self.check()[0]))
    def test_extra_rows_only_warn_and_no_survey_skips_completeness(self):
        self.write({"symbol": "a"}, {"symbol": "b"}, {"symbol": "z"})
        errors, warnings, _ = self.check()
        self.assertEqual(errors, [])
        self.assertTrue(warnings)
        self.survey.unlink()
        self.write({"symbol": "a"})
        self.assertEqual(self.check()[0], [])


class OverrideCheckTests(unittest.TestCase):
    """Step 10: the SDK overrides of the runtime against the import rows of the coverage table."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name)
        (self.root / "runtime" / "video").mkdir(parents=True)
        (self.root / "runtime" / "tests").mkdir()
        self.survey = self.root / "imports.tsv"
        self.survey.write_text("m\tnn::codec\tmodule\t\ta\nm\tnn::codec\tmodule\t\tb\nm\tnn::codec\tmodule\t\tc\n",
                               encoding="utf-8")
        self.table = self.root / "coverage.tsv"

    def tearDown(self):
        self.tmp.cleanup()

    def source(self, rel, *rows):
        body = "\n".join(f'    {{"{s}", fn_{i}, {why}, "test_video"}},' for i, (s, why) in enumerate(rows))
        (self.root / rel).write_text(f"#define WHY \"x\"\nconst OvrEntry t[] = {{\n{body}\n}};\n", encoding="utf-8")

    def write(self, *rows):
        base = {"kind": "import", "namespace": "nn::codec", "state": "todo", "where": "", "test": "", "note": ""}
        mk.write_coverage(self.table, [{**base, **r} for r in rows])

    def check(self):
        return gate.check_overrides(self.root, self.survey, self.table)

    def test_host_row_and_trap_pass_internal_counted(self):
        self.source("runtime/video/ov.c", ("a", "WHY"), ("b", "WHY"), ("internal", "WHY"))
        self.source("runtime/tests/test_x.c", ("c", "WHY"))   # self-tests' tables are not overrides
        self.write({"symbol": "a", "state": "host", "where": "runtime/video/ov.c"},
                   {"symbol": "b", "note": "a trap: stops the run"}, {"symbol": "c", "state": "lifted"})
        self.assertEqual(self.check(), ([], {"overrides": 3, "imported": 2, "internal": 1}))

    def test_wrong_rows_fail(self):
        self.source("runtime/video/ov.c", ("a", "WHY"), ("b", "WHY"), ("c", "NULL"))
        self.source("runtime/video/ov2.c", ("a", "WHY"))
        self.write({"symbol": "a", "state": "host", "where": "runtime/video/other.c"},
                   {"symbol": "b", "state": "lifted"}, {"symbol": "c", "note": "trap"})
        errors, counts = self.check()
        self.assertEqual(counts["imported"], 3)
        self.assertEqual(len(errors), 4, errors)
        self.assertIn("override of c has no why", errors[0])
        self.assertIn("a is overridden 2 times", errors[1])
        self.assertIn("does not name runtime/video/ov.c", errors[2])
        self.assertIn("its coverage.tsv row says lifted", errors[3])


class DocRefTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name)
        (self.root / "docs" / "dev").mkdir(parents=True)
        (self.root / "docs" / "dev" / "p.md").write_text("# Page\n\n## Memory order (C11)\n", encoding="utf-8")
        (self.root / "recomp").mkdir()

    def tearDown(self):
        self.tmp.cleanup()

    def refs(self, *lines):
        (self.root / "recomp" / "x.py").write_text("\n".join(lines) + "\n", encoding="utf-8")
        return gate.check_doc_refs(self.root)

    def test_anchor(self):
        self.assertEqual(gate.anchor("Memory order (C11)"), "memory-order-c11")
        self.assertEqual(gate.anchor("What we do the same, and where we differ"),
                         "what-we-do-the-same-and-where-we-differ")

    def test_good_and_bad_references(self):
        self.assertEqual(self.refs("# doc: docs/dev/p.md#memory-order-c11", "x = 1  # doc: not a reference"),
                         ([], 1))
        errors, n = self.refs("# doc: docs/dev/p.md#nope", "# doc: docs/dev/q.md", "# doc: ../outside.md")
        self.assertEqual(n, 3)
        self.assertEqual(len(errors), 3)
        self.assertIn("no heading with anchor #nope", errors[0])


class DocLinkTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name)
        ref = self.root / "docs" / "dev" / "reference"
        ref.mkdir(parents=True)
        (ref / "kernel.md").write_text("# Kernel\n\n### Transfer memory\n", encoding="utf-8")
        (self.root / "docs" / "dev" / "game").mkdir()
        (self.root / "docs" / "dev" / "game" / "boot.md").write_text("# Boot\n\n## The stop\n", encoding="utf-8")

    def tearDown(self):
        self.tmp.cleanup()

    def links(self, page, *lines):
        (self.root / page).parent.mkdir(parents=True, exist_ok=True)
        (self.root / page).write_text("\n".join(lines) + "\n", encoding="utf-8")
        return gate.check_doc_links(self.root)

    def test_found_from_folder_root_and_reference(self):
        errors, n = self.links("docs/dev/reference/memory.md", "see `kernel.md#transfer-memory` and",
                               "`docs/dev/game/boot.md#the-stop`, `../game/boot.md#the-stop`; `plain.md` is not a link")
        self.assertEqual((errors, n), ([], 3))
        errors, n = self.links("runtime/audio/README.md", "`kernel.md#transfer-memory`")
        self.assertEqual((errors, n), ([], 4))   # every page is read: the three links above and this one

    def test_missing_page_and_heading(self):
        errors, n = self.links("ARCHITECTURE.md", "`kernel.md#nope` `nowhere.md#x` `../../outside.md#x`")
        self.assertEqual(n, 3)
        self.assertEqual(len(errors), 3)
        self.assertIn("docs/dev/reference/kernel.md has no heading with anchor #nope", errors[0])
        self.assertIn("nowhere.md#x: no such page", errors[1])


if __name__ == "__main__":
    unittest.main()
