"""Verify the frame-link join and its press percentiles on a synthetic TSV with two controllers.
Run: uv run python -m unittest tests.test_frame_link
"""

import csv
import io
import tempfile
import unittest
from pathlib import Path

from tools.gfx import frame_link


class FrameLinkTest(unittest.TestCase):
    def setUp(self):
        with tempfile.NamedTemporaryFile(suffix=".tsv", delete=False) as file:
            self.trace = Path(file.name)
        self.addCleanup(self.trace.unlink, missing_ok=True)

    def fixture(self, rows):
        with self.trace.open("w", encoding="utf-8", newline="") as file:
            writer = csv.DictWriter(file, frame_link.COLUMNS, delimiter="\t")
            writer.writeheader()
            for event, ns, fields in rows:
                writer.writerow(dict.fromkeys(frame_link.COLUMNS, 0) | dict(event=event, ns=ns) | fields)

    def test_independent_clocks_and_ids(self):
        state = dict(pad=0, style=1, sample=11, buttons=1)
        other = dict(pad=1, style=4, sample=11, buttons=2)
        self.fixture([
            ("flip", 8_000_000, dict(frame=71, generation=1)),
            ("repeat", 9_000_000, dict(frame=71, generation=2)),
            ("sample", 1_000_000, state),
            ("sample", 1_000_001, other),
            ("read", 2_000_000, state | dict(step=51, sample=12)),
            ("skip", 3_000_000, dict(step=51)),
            ("read", 4_000_000, state | dict(step=52, sample=13)),
            ("read", 4_000_001, other | dict(step=52, uncertain=1)),
            ("draw", 5_000_000, dict(step=52, frame=71)),
            ("picture", 6_000_000, dict(step=52, frame=71)),
            ("sample", 10_000_000, state | dict(sample=14, buttons=0)),
            ("sample", 11_000_000, state | dict(sample=15)),
            ("read", 12_000_000, state | dict(sample=15, step=53)),
            ("draw", 13_000_000, dict(step=53, frame=72)),
            ("picture", 14_000_000, dict(step=53, frame=72)),
            ("flip-failed", 15_000_000, dict(frame=72)),
            ("end", 20_000_000, {}),
        ])
        rows = frame_link.join(self.trace)
        self.assertEqual([r["status"] for r in rows], ["linked", "uncertain", "unread", "unflipped"])
        self.assertEqual((rows[0]["step"], rows[0]["frame"], rows[0]["flip_ns"]), (51, 71, 8_000_000))
        output, summary = io.StringIO(), io.StringIO()
        frame_link.report(rows, output, summary)
        self.assertEqual(len(output.getvalue().splitlines()), 5)
        self.assertIn("n=1 p10=7.000 p50=7.000 p90=7.000", summary.getvalue())

    def test_incomplete(self):
        for rows in ([], [("end", 10, {"sample": 1})]):
            with self.subTest(rows=rows):
                self.fixture(rows)
                with self.assertRaisesRegex(ValueError, "incomplete"):
                    frame_link.join(self.trace)
