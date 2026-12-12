"""Check the temporal census report on a synthetic split scene, shadow, post and late HUD.
Run: uv run python -m unittest tests.test_temporal_facts
"""

import csv
import struct
import tempfile
import unittest
from pathlib import Path

from tools.gfx.temporal_facts import (
    COLUMNS,
    LEGACY_COLUMNS,
    clear_value,
    frames,
    identity_report,
    perspective_candidate,
    position_report,
    summary,
    unknown_report,
)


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
            r = base | {"pass": p} | changes
            if r["position_banks"] == "unknown":
                r.update(position_reason="loop", attributes="unknown", builtins="unknown")
            else:
                r["position_reason"] = "ok"
            mask = r["position_banks"]
            exact = "20" if mask == "60" else mask
            r.update(
                position_ranges=(
                    "unknown" if mask == "unknown" else ",".join(f"c{i}=*" for i in range(32) if int(mask, 16) >> i & 1)
                ),
                position_resources="unknown" if mask == "unknown" else "0",
                position_exact_banks=exact,
                position_exact_attributes=r["attributes"],
                position_exact_builtins=r["builtins"],
                position_exact_reason=r["position_reason"],
            )
            emit("draw", n, **r)

        def bank(n, p, b, size, data):
            emit("bank", n, **{"pass": p}, bank=f"vs.c{b}", address=frame, size=size, bytes=data)

        shadow = dict(colors="", color_fmt="", depth=1, depth_fmt=125, extent="1024,1024,4")
        draw(1, frame, **shadow, rect=f"{frame}.1,0,400,400")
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
        draw(13, 5, colors="6:window/0/0", test=0, write=0)
        emit("present", 13, colors=6)

    def test_identity_collisions_changed_count_and_missing_address(self):
        with self.path.open(newline="") as f:
            rows = list(csv.DictReader(f, delimiter="\t"))
        for r in rows:
            if r["event"] == "bank" and r["bank"] == "vs.c6":
                r["address"] = "1"
            if r["vs"] == "programe0":
                r.update(position_banks="60", position_ranges="c5=*,c6=*")
            if r["frame"] == "13" and r["vs"] == "program60":
                r["geometry"] = "4,7,1,direct"
        with self.path.open("w", newline="") as f:
            writer = csv.DictWriter(f, COLUMNS, delimiter="\t")
            writer.writeheader()
            writer.writerows(rows)
        report = {r["candidate"]: r for r in identity_report(self.path)}
        addr = report["bank-address"]
        self.assertEqual((addr["draws"], addr["matched"], addr["unique"], addr["unambiguous"]), (3, 2, 0, 0))
        buffers = report["buffers-program-ordinal"]
        self.assertEqual((buffers["matched"], buffers["same_count"], buffers["plausible"]), (3, 2, 2))
        self.assertEqual(report["buffers-family-geometry"]["matched"], 2)
        self.assertEqual(buffers["p95_frame_bytes"], "unrecorded")  # whole c13 with no bound size

    def test_two_views_and_late_hud_with_scene_depth(self):
        rows = list(summary(self.path, "synthetic"))
        by = {r["pass_kind"]: r for r in rows}
        self.assertEqual(len(rows), 4)
        compact = list(summary(self.path, "synthetic", details=False))
        self.assertNotIn("previous_matrix_candidates", compact[0])
        self.assertEqual(compact, [{key: r[key] for key in compact[0]} for r in rows])
        scene = by["main-scene"]
        self.assertEqual(scene["skinned_candidate_fraction"], "2/18")
        self.assertEqual(scene["object_candidate_fraction"], "4/18")
        self.assertEqual(scene["unknown_draws"], 2)
        self.assertEqual(scene["unknown_percent"], "11.11")
        self.assertEqual(scene["draws_per_frame"], "9.00")
        self.assertEqual(scene["unknown_motion_draws"], 4)
        self.assertIn("c5+c6=2", scene["draws_by_position_banks"])
        self.assertEqual(scene["transparent_candidates"], 2)
        self.assertEqual(scene["fullscreen_candidates"], 2)
        self.assertEqual(scene["repeat_object_address"], "0/2")
        self.assertIn("c13-camera-candidate=2", scene["draws_by_position"])
        self.assertIn("c5+c6+c7/a0=1", scene["vertex_programs_by_banks_and_attributes"])
        self.assertIn("129/LESS/1/1", scene["depth_format_compare_write_clear"])
        self.assertEqual(scene["vp_candidates"], "vs.c5[0:64]/128")
        self.assertEqual(scene["previous_matrix_candidates"], "vs.c5[64]=previous[0]")
        self.assertEqual(scene["repeat_buffer_program_ordinal"], "8/8")
        self.assertEqual(by["shadow-cascade"]["draws"], 2)
        self.assertEqual(by["UI"]["draws"], 2)
        self.assertEqual(by["composite"]["draws"], 4)

    def test_unknown_report_uses_position_mask_and_program_identity(self):
        report = {(r["breakdown"], r["value"]): r for r in unknown_report(self.path, first=13)}
        self.assertEqual(report["total", "all"]["unknown_draws"], 1)
        self.assertEqual(report["programs_for_90_percent", "1"]["percent"], "100.00")
        program = report["program/vs", "1/programunknown"]
        self.assertEqual(
            (program["vs_banks"], program["attributes"], program["position_reason"]), ("unknown", "unknown", "loop")
        )
        self.assertIn(("vs_banks", "unknown"), report)
        self.assertIn(("attributes", "unknown"), report)
        self.assertIn(("reason", "loop"), report)

    def test_position_report_and_legacy_headers(self):
        rows = list(position_report(self.path))
        row = next(r for r in rows if r["vs"] == "program60")
        self.assertEqual((row["extra_banks"], row["position_exact_banks"], row["draws"]), ("40", "20", 2))
        self.assertEqual(row["position_ranges"], "c5=*,c6=*")
        self.assertEqual(next(r["extra_banks"] for r in rows if r["vs"] == "programunknown"), "unknown")
        with self.path.open(newline="") as f:
            original = list(csv.DictReader(f, delimiter="\t"))
        for columns in (LEGACY_COLUMNS, [c for c in LEGACY_COLUMNS if c != "position_reason"]):
            with self.path.open("w", newline="") as f:
                table = csv.DictWriter(f, columns, delimiter="\t", extrasaction="ignore")
                table.writeheader()
                table.writerows(original)
            row = next(r for r in position_report(self.path) if r["vs"] == "program60")
            self.assertEqual(row["position_banks"], "unrecorded")
            self.assertEqual(row["position_exact_banks"], "60")
            reason = "loop" if "position_reason" in columns else "unrecorded"
            self.assertIn(reason, [r["value"] for r in unknown_report(self.path) if r["breakdown"] == "reason"])

    def test_resource_read_is_visible_in_position_report_and_motion_counts(self):
        with self.path.open(newline="") as f:
            rows = list(csv.DictReader(f, delimiter="\t"))
        for r in rows:
            if r["vs"] == "program0":
                r.update(
                    position_resources="10000000000", position_exact_banks="unknown", position_exact_reason="resource"
                )
                r.update(position_exact_attributes="unknown", position_exact_builtins="unknown")
        with self.path.open("w", newline="") as f:
            table = csv.DictWriter(f, COLUMNS, delimiter="\t")
            table.writeheader()
            table.writerows(rows)
        row = next(r for r in position_report(self.path) if r["vs"] == "program0")
        self.assertEqual(row["position_resources"], "10000000000")
        self.assertEqual(row["position_exact_reason"], "resource")
        scene = next(r for r in summary(self.path) if r["pass_kind"] == "main-scene")
        self.assertEqual(scene["fullscreen_candidates"], 0)
        self.assertEqual(scene["unknown_motion_draws"], 6)

    def test_program_cutoff_combines_vertex_variants_and_includes_exactly_ninety_percent(self):
        with self.path.open(newline="") as f:
            template = next(r for r in csv.DictReader(f, delimiter="\t") if r["position_banks"] == "unknown")
        with self.path.open("w", newline="") as f:
            table = csv.DictWriter(f, COLUMNS, delimiter="\t")
            table.writeheader()
            variants = [("a", "v1")] * 4 + [("a", "v2")] * 4 + [("b", "v3"), ("c", "v3")]
            for i, (program, vs) in enumerate(variants, 1):
                table.writerow(template | dict(draw=i, program=program, vs=vs))
                if i == 1:
                    table.writerow(
                        dict(event="bank", frame=12, draw=i, bank="vs.c7", size=16384, bytes="unknown")
                        | {"pass": template["pass"]}
                    )
            table.writerow(dict(event="present", frame=12, draw=10))
            table.writerow(dict(event="end", frame=12, draw=0))
        report = {(r["breakdown"], r["value"]): r["unknown_draws"] for r in unknown_report(self.path)}
        self.assertEqual(report["programs_for_90_percent", "2"], 9)
        self.assertEqual(report["program", "a"], 8)
        self.assertEqual(report["program/vs", "a/v2"], 4)
        self.assertEqual(report["vs", "v3"], 2)
        self.assertEqual(report["recorded_vs_range_over_8KiB", "yes"], 1)
        self.assertEqual(report["reason", "loop"], 10)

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
