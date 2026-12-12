"""Check the temporal census report on a synthetic split scene, shadow, post and late HUD.
Run: uv run python -m unittest tests.test_temporal_facts
"""

import csv
import struct
import tempfile
import unittest
from pathlib import Path

from tools.gfx.temporal_facts import COLUMNS, clear_value, frames, perspective_candidate, summary


class CensusTest(unittest.TestCase):
    def setUp(self):
        with tempfile.NamedTemporaryFile(suffix=".tsv", delete=False) as tmp:
            self.path = Path(tmp.name)
        self.addCleanup(self.path.unlink, missing_ok=True)
        self.make_fixture()

    def make_fixture(self):
        with self.path.open("w", newline="", encoding="utf-8") as f:
            table = csv.DictWriter(f, COLUMNS, delimiter="\t")
            table.writeheader()
            for frame in (12, 13):
                self.write_frame(table, frame)
            table.writerow(dict(event="end", frame=14, draw=0))

    @staticmethod
    def write_frame(table, frame):
        def emit(event, ordinal=0, **kw):
            table.writerow(dict(event=event, frame=frame, draw=ordinal) | kw)

        emit("clear", depth=2, clear=1, rect="0,0,800,400", geometry="0,1")
        base = dict(
            rect="0,0,400,400",
            scissor="0,0,800,400",
            extent="800,400,1",
            depth=2,
            depth_fmt=129,
            test=1,
            write=1,
            compare=1,
            blend=0,
            program=1,
            vs="v",
            fs="f",
            composite=0,
            last_stage="vertex",
            position_banks="20",
            attributes="1",
            vs_banks="0",
            builtins="0",
            geometry="4,3,1,direct",
            ib="bb",
            vb="0=aa,",
            sampled="",
            colors="3:scene/0/0",
            color_fmt=97,
        )

        def draw(n, p, **changes):
            emit("draw", n, **(base | {"pass": p} | changes))

        def bank(n, p, b, size, data):
            emit("bank", n, **{"pass": p}, bank=f"vs.c{b}", address=frame, size=size, bytes=data)

        draw(1, 1, colors="", depth=1)
        for n, bits in enumerate(("20", "60", "e0", "2000", "400", "unknown", "0"), start=2):
            draw(n, 2, vs=f"program{bits}", position_banks=bits, vs_banks=bits, blend=int(n == 8), write=int(n != 8))
            if n in (3, 4):
                bank(n, 2, 6, 64, "00" * 64)
            if n == 4:
                bank(n, 2, 7, 64, "00" * 64)
        draw(9, 2, rect="400,0,400,400", vs="other-camera")

        def matrix(zoom):
            return struct.pack("<16f", zoom, 0, 0, 0, 0, zoom, 0, 0, 0, 0, -1, -1, 0, 0, -1, 0).hex()

        data = matrix(frame) + ("00" * 64 if frame == 12 else matrix(12))
        bank(9, 2, 5, 128, data)
        draw(10, 2, rect="400,0,400,400", vs="other-camera")
        bank(10, 2, 5, 128, "@9")
        color = dict(depth_fmt=0, depth=0, test=0, write=0, position_banks="0")
        draw(11, 3, **color, colors="4:post/0/0", sampled="scene/0/0")
        draw(12, 4, **color, colors="5:window/0/0", sampled="post/0/0", composite=1)
        draw(13, 5, colors="5:window/0/0", test=0, write=0)
        emit("present", 13, colors=5)

    def test_two_views_and_late_hud_with_scene_depth(self):
        rows = list(summary(self.path, "synthetic"))
        by = {(r["pass_kind"], r["view_rect"]): r for r in rows}
        left, right = "0,0,400,400", "400,0,400,400"
        scene = by["scene-to-post", left]
        self.assertEqual(scene["skinned_candidate_fraction"], "2/14")
        self.assertEqual(scene["object_candidate_fraction"], "4/14")
        self.assertEqual(scene["unknown_draws"], 4)
        self.assertEqual(scene["transparent_candidates"], 2)
        self.assertEqual(scene["fullscreen_candidates"], 2)
        self.assertEqual(scene["repeat_object_address"], "0/2")
        self.assertIn("c13-camera-candidate=2", scene["draws_by_position"])
        self.assertIn("c5+c6+c7/a0=1", scene["vertex_programs_by_banks_and_attributes"])
        self.assertIn("unknown/a0=1", scene["vertex_programs_by_banks_and_attributes"])
        self.assertIn("129/LESS/1/1", scene["depth_format_compare_write_clear"])
        other = by["scene-to-post", right]
        self.assertEqual(other["vp_candidates"], "vs.c5[0:64]/128")
        self.assertEqual(other["previous_matrix_candidates"], "vs.c5[64]=previous[0]")
        self.assertEqual(other["repeat_buffer_program_ordinal"], "2/2")
        self.assertEqual(by["depth-only", left]["draws"], 2)
        self.assertEqual(by["window-overlay", left]["draws"], 2)
        self.assertEqual(by["post-to-composite", left]["draws"], 2)

    def test_clear_only_when_it_covers_the_effective_view(self):
        draw = dict(rect="0,400,800,-400", scissor="400,0,400,400", extent="800,400,1", depth_fmt="129")
        full = dict(rect="0,0,800,400", geometry="0,1", clear="1")
        self.assertEqual(clear_value(draw, [full, full | dict(rect="0,0,400,400", clear="0")]), "1")
        self.assertEqual(clear_value(draw, [full, full | dict(rect="390,0,20,400", clear="0")]), "unknown")
        self.assertFalse(perspective_candidate(bytes(64)))
        self.assertFalse(perspective_candidate(struct.pack("<16f", *([float("nan")] * 16))))

    def test_clean_shutdown_keeps_preceding_complete_frames(self):
        original = self.path.read_text(encoding="utf-8")
        partial = next(line for line in original.splitlines() if line.startswith("draw\t12"))
        self.path.write_text(
            original.replace("end\t14", partial.replace("draw\t12", "draw\t14") + "\nend\t14"), encoding="utf-8"
        )
        with self.assertWarnsRegex(UserWarning, "before present"):
            self.assertEqual([frame for frame, _, _ in frames(self.path)], [12, 13])

    def test_reject_interrupted_or_dangling_reference(self):
        original = self.path.read_text(encoding="utf-8")
        for damaged in (original[: original.rfind("end\t")], original.replace("@9", "@99")):
            self.path.write_text(damaged, encoding="utf-8")
            with self.assertRaises((ValueError, KeyError)):
                list(frames(self.path))
