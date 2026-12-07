"""Tests for tools/coverage/make.py: survey reading, merge keeping human edits, added/removed reporting."""

import tempfile
import unittest
from pathlib import Path

from _load import load

mk = load("tools/coverage/make.py", "coverage_make")

SURVEY = "main\tC\tmodule\t\tfoo\nnro\tnn::os\tmodule\thost\t_ZN2nn2os3barEv\n"


class MakeTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = Path(self.tmp.name)
        self.survey = self.dir / "imports.tsv"
        self.out = self.dir / "out" / "coverage.tsv"
        self.survey.write_text(SURVEY, encoding="utf-8")

    def tearDown(self):
        self.tmp.cleanup()

    def run_make(self):
        return mk.main(["--survey", str(self.survey), "--out", str(self.out)])

    def test_first_run_all_todo(self):
        self.assertEqual(self.run_make(), 0)
        rows = mk.read_coverage(self.out)
        self.assertEqual(set(rows), {("import", "foo"), ("import", "_ZN2nn2os3barEv")})
        self.assertTrue(all(r["state"] == "todo" and r["kind"] == "import" for r in rows.values()))
        self.assertEqual(rows[("import", "foo")]["namespace"], "C")

    def test_rerun_keeps_edits_adds_and_removes(self):
        self.run_make()
        rows = mk.read_coverage(self.out)
        rows[("import", "foo")].update(state="host", where="runtime/x.c", test="tests/t.py", note="n\tab")
        mk.write_coverage(self.out, list(rows.values()))
        self.survey.write_text("main\tC\tmodule\t\tfoo\nmain\tC\tmodule\t\tnew\n", encoding="utf-8")
        self.assertEqual(self.run_make(), 0)
        again = mk.read_coverage(self.out)
        self.assertEqual(set(again), {("import", "foo"), ("import", "new")})
        self.assertEqual(again[("import", "foo")]["state"], "host")
        self.assertEqual(again[("import", "foo")]["note"], "n\tab")
        self.assertEqual(again[("import", "new")]["state"], "todo")

    def test_merge_reports(self):
        _, added, removed = mk.merge({"a": "C", "b": "C"}, {("import", "b"): {}, ("import", "c"): {}})
        self.assertEqual((added, removed), (["a"], ["c"]))

    def test_other_kinds_survive_rerun(self):
        self.run_make()
        rows = mk.read_coverage(self.out)
        rows[("svc", "SetThreadActivity")] = {
            "symbol": "SetThreadActivity", "kind": "svc", "namespace": "", "state": "kernel",
            "where": "runtime/x.c", "test": "", "note": "kept",
        }  # fmt: skip
        mk.write_coverage(self.out, list(rows.values()))
        self.survey.write_text("main\tC\tmodule\t\tfoo\n", encoding="utf-8")  # bar left the survey
        self.assertEqual(self.run_make(), 0)
        again = mk.read_coverage(self.out)
        self.assertEqual(set(again), {("import", "foo"), ("svc", "SetThreadActivity")})
        self.assertEqual(again[("svc", "SetThreadActivity")]["note"], "kept")

    def test_same_symbol_in_two_kinds_is_two_rows(self):
        old = {("svc", "foo"): {"symbol": "foo", "kind": "svc", "namespace": "", "state": "kernel"}}
        rows, added, removed = mk.merge({"foo": "C"}, old)
        self.assertEqual(sorted(r["kind"] for r in rows), ["import", "svc"])
        self.assertEqual((added, removed), (["foo"], []))

    def test_phase0_table_without_kind_is_migrated(self):
        self.out.parent.mkdir(parents=True)
        self.out.write_text(
            "symbol\tnamespace\tstate\twhere\ttest\tnote\nfoo\tC\tlifted\truntime/x.c\t\told\n", encoding="utf-8"
        )
        self.assertEqual(self.run_make(), 0)
        rows = mk.read_coverage(self.out)
        self.assertEqual(rows[("import", "foo")]["state"], "lifted")
        self.assertEqual(rows[("import", "foo")]["note"], "old")
        self.assertEqual(self.out.read_text(encoding="utf-8").splitlines()[0].split("\t")[1], "kind")
    def test_malformed_survey_rejected(self):
        self.survey.write_text("only\tthree\tcolumns\n", encoding="utf-8")
        with self.assertRaises(SystemExit):
            self.run_make()

    def test_missing_survey_is_error(self):
        self.survey.unlink()
        self.assertEqual(self.run_make(), 1)


if __name__ == "__main__":
    unittest.main()
