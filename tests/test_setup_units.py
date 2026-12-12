"""The step runner's parts, without processes: the code table (against the sources' raise sites and the reference
page), the exit codes (against the runtime's and the launcher's), the plan (keys, transient steps), the memory rule,
the processor check's parsing, the front ends' wording, the emitter's promises, the tool lookup's failures, the
state file and the layout's marker. docs/dev/reference/setup-steps.md#how-to-test-it
"""

from __future__ import annotations

import ast
import io
import json
import os
import re
import tempfile
import unittest
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
import sys  # noqa: E402

sys.path.insert(0, str(ROOT))

from tools.setup import codes, cpu_level, frontends, layout, plan, state, toolbox, workers  # noqa: E402
from tools.setup.codes import SetupError  # noqa: E402
from tools.setup.events import Emitter  # noqa: E402
from tools.setup.step import Context, Step  # noqa: E402
from tools.setup.steps.environment import Environment  # noqa: E402

SETUP = ROOT / "tools" / "setup"
RAISERS = {"VendorFailure": 0, "SetupError": 0, "warn": 0, "warning": 0, "error": 0, "run_tool": 1}


def raised_codes() -> dict[str, list[str]]:
    """code -> where it is raised: the code argument of SetupError(...), ctx.warn(...), em.warning/error(...) and
    ctx.run_tool(cmd, code, ...) in tools/setup, and the values of codes.COPY_CODES."""
    found: dict[str, list[str]] = {}
    for path in sorted(SETUP.rglob("*.py")):
        tree = ast.parse(path.read_text(encoding="utf-8"))
        for node in ast.walk(tree):
            if not isinstance(node, ast.Call):
                continue
            name = node.func.id if isinstance(node.func, ast.Name) else getattr(node.func, "attr", "")
            at = RAISERS.get(name)
            if at is None or len(node.args) <= at or not isinstance(node.args[at], ast.Constant):
                continue
            value = node.args[at].value
            if isinstance(value, str) and re.fullmatch(r"[a-z0-9]+(-[a-z0-9]+)*", value):
                found.setdefault(value, []).append(f"{path.relative_to(ROOT).as_posix()}:{node.lineno}")
    for c in codes.COPY_CODES.values():
        found.setdefault(c, []).append("tools/setup/codes.py COPY_CODES")
    return found


class CodeTableTest(unittest.TestCase):
    def test_every_code_raised_is_in_the_table_and_every_row_is_raised(self):
        raised = raised_codes()
        unknown = {c: w for c, w in raised.items() if c not in codes.BY_CODE}
        self.assertFalse(unknown, f"codes raised without a row in tools/setup/codes.py: {unknown}")
        dead = [c.code for c in codes.TABLE if c.code not in raised]
        self.assertFalse(dead, f"rows of tools/setup/codes.py that nothing raises: {dead}")

    def test_the_reference_page_lists_the_table(self):
        text = (ROOT / "docs" / "dev" / "reference" / "setup-events.md").read_text(encoding="utf-8")
        section = text.split("### The codes", 1)[1].split("\n### ", 1)[0]
        rows = {}
        for line in section.splitlines():
            m = re.match(r"\| `([a-z0-9-]+)` \| (error|warning) \| (\d+|-) \|", line)
            if m:
                rows[m.group(1)] = (m.group(2), 0 if m.group(3) == "-" else int(m.group(3)))
        self.assertEqual(rows, {c.code: (c.kind, c.exit) for c in codes.TABLE})

    def test_exit_codes_are_distinct_from_the_runtimes_and_the_launchers(self):
        doc = (ROOT / "docs" / "dev" / "reference" / "build.md").read_text(encoding="utf-8")
        table = doc.split("### Running")[1].split("\n### ")[0]
        runtime = set()
        for row in table.splitlines():
            if row.startswith("| ") and not row.startswith("| Code"):
                a, _, b = row.split("|")[1].strip().partition("-")
                runtime |= set(range(int(a), int(b or a) + 1))
        report = (ROOT / "launcher" / "core" / "src" / "report.rs").read_text(encoding="utf-8")
        launcher = {int(n) for n in re.findall(r"pub const EXIT_\w+: i32 = (\d+);", report)}
        self.assertTrue(launcher, "no launcher exit code found")
        mine = set(codes.EXIT_CODES) - {codes.EXIT_OK}
        self.assertEqual(len(mine), len(codes.EXIT_CODES) - 1)
        self.assertFalse(mine & runtime, "an exit code of the runner is the runtime's")
        self.assertFalse(mine & launcher, "an exit code of the runner is the launcher's")
        self.assertTrue(all(c < 128 for c in mine), "a POSIX signal's exit code is 128 + its number")

    def test_a_setup_error_needs_an_error_code(self):
        with self.assertRaises(ValueError):
            SetupError("memory-low", "a warning is not an error")
        self.assertEqual(SetupError("copy-moved", "x").exit, codes.EXIT_WRONG_INPUT)


class Made(Step):
    """A step whose outputs are a flag of a shared dict."""

    def __init__(self, id, inputs=(), transient=False, needs=(), out=None, weight=1.0, peak=0, space=0):
        self.id, self.title, self.inputs, self.needs, self.transient = id, id, inputs, needs, transient
        self.out, self.weight, self.peak, self.space = out if out is not None else {}, weight, peak, space

    def key_extra(self, ctx):
        return ctx.options.get(f"option-{self.id}")

    def present(self, ctx, record):
        return self.out.get(self.id, False)


def made(out: dict) -> list[Made]:
    return [Made("a", out=out), Made("gen", ("a",), True, out=out), Made("link", ("gen",), True, out=out),
            Made("probe", ("a",), needs=("link",), out=out), Made("pack", ("a",), out=out)]  # fmt: skip


class PlanTest(unittest.TestCase):
    def ctx(self, **options) -> Context:
        return Context(layout.Layout(Path("i"), Path("d")), {}, options, {}, {}, [])

    def records(self, steps, ctx) -> dict:
        return {p.step.id: {"key": p.key, "record": {}} for p in plan.make(steps, ctx, {})}

    def runs(self, steps, ctx, records, **kw) -> list[str]:
        return [p.step.id for p in plan.make(steps, ctx, records, **kw) if p.run]

    def test_current_steps_are_skipped_and_transient_ones_are_not_needed(self):
        out = {"a": True, "probe": True, "pack": True}   # gen and link removed their outputs
        steps, ctx = made(out), self.ctx()
        recs = self.records(steps, ctx)
        self.assertEqual(self.runs(steps, ctx, recs), [])

    def test_a_step_that_must_run_brings_back_the_transient_steps_it_reads(self):
        out = {"a": True, "pack": True}   # probe's output is gone: it reads link, which reads gen
        steps, ctx = made(out), self.ctx()
        recs = self.records(steps, ctx)
        self.assertEqual(self.runs(steps, ctx, recs), ["gen", "link", "probe"])

    def test_a_changed_input_runs_the_steps_keyed_on_it(self):
        out = {"a": True, "probe": True, "pack": True}
        steps = made(out)
        recs = self.records(steps, self.ctx())
        self.assertEqual(self.runs(steps, self.ctx(**{"option-a": 2}), recs), ["a", "gen", "link", "probe", "pack"])
        self.assertEqual(self.runs(steps, self.ctx(), recs, force={"pack"}), ["pack"])
        self.assertEqual(self.runs(steps, self.ctx(), recs, force={"a"}), ["a", "gen", "link", "probe", "pack"])
        self.assertEqual(self.runs(steps, self.ctx(), recs, start="probe"), ["gen", "link", "probe", "pack"])

    def test_the_space_a_plan_needs(self):
        steps = [Made("a", peak=10, space=10), Made("b", peak=50, space=40), Made("c", peak=5, space=-30),
                 Made("d", peak=20, space=0)]  # fmt: skip
        planned = plan.make(steps, self.ctx(), {})
        self.assertEqual(plan.needed_space(planned), 60)   # b: 10 left by a + its 50


class WorkersTest(unittest.TestCase):
    def test_the_memory_rule(self):
        g = 1 << 30
        self.assertEqual(workers.count(16, 64 * g, g // 2), 16)
        self.assertEqual(workers.count(16, 4 * g, g // 2, reserve=g), 6)
        self.assertEqual(workers.count(16, g // 4, g // 2), 1)
        self.assertEqual(workers.count(8, None, g), 8)


class CpuLevelTest(unittest.TestCase):
    def test_clangs_macros_and_proc_cpuinfo(self):
        full = "\n".join(f"#define {m} 1" for m, _ in cpu_level.V3.values())
        self.assertEqual(cpu_level.from_macros(full), [])
        self.assertEqual(cpu_level.from_macros(full.replace("#define __MOVBE__ 1", "")), ["MOVBE"])
        flags = "flags\t\t: fpu sse " + " ".join(f for _, f in cpu_level.V3.values() if f != "avx2")
        self.assertEqual(cpu_level.from_cpuinfo(flags), ["AVX2"])


class FrontEndTest(unittest.TestCase):
    def feed(self, kind: str, events: list[dict]) -> list[str]:
        out = io.StringIO()
        front = frontends.make(kind, out)
        for e in events:
            front.event(e)
        return out.getvalue().splitlines()

    PLAN = {"type": "plan", "steps": [{"id": "x", "title": "Doing x", "weight": 1, "run": True, "why": ""}]}

    def test_recomplauncher_progress_wrong_input_and_failure(self):
        prog = {"type": "progress", "step": "x", "fraction": 0.5, "overall": 0.12345, "text": "t", "done": 3,
                "total": 9, "unit": "files"}  # fmt: skip
        self.assertEqual(self.feed("recomplauncher", [self.PLAN, prog]), ["progress 0.123 Doing x (3 of 9 files)"])
        err = {"type": "error", "code": "copy-wrong-game", "step": "check", "text": "this is another game",
               "action": "give a copy of Mario Tennis Fever", "log": "L", "fields": {}}  # fmt: skip
        done = {"type": "done", "result": "refused", "exit": 122}
        self.assertEqual(self.feed("recomplauncher", [self.PLAN, err, done]),
                         ["wrong-input game this is another game (give a copy of Mario Tennis Fever)"])
        action = codes.BY_CODE["link-failed"].action
        err |= {"code": "link-failed", "step": "x", "text": "it broke\nbadly", "action": action}
        lines = self.feed("recomplauncher", [self.PLAN, err, done | {"result": "failed"}])
        self.assertEqual(lines, ["Log: L", "Step: Doing x (link-failed)", f"What to do: {action}",
                                 "Error: it broke badly"])  # fmt: skip
        self.assertEqual(self.feed("recomplauncher", [{"type": "done", "result": "current", "exit": 0}]),
                         ["progress 1 Already built"])

    def test_json_is_one_utf8_object_per_line(self):
        lines = self.feed("json", [{"v": 1, "type": "warning", "text": "pasta é ü"}])
        self.assertEqual(json.loads(lines[0])["text"], "pasta é ü")

    def test_the_emitter_never_goes_back(self):
        out = io.StringIO()
        em = Emitter(frontends.make("json", out))
        em.progress("x", 0.5, 0.5, "t")
        em.progress("y", 0.1, 0.3, "t")
        em.last_at -= 3600
        em.heartbeat()
        values = [json.loads(x) for x in out.getvalue().splitlines()]
        self.assertEqual([v["overall"] for v in values], [0.5, 0.5, 0.5])
        self.assertTrue(values[-1]["heartbeat"])


class ToolLookupTest(unittest.TestCase):
    def test_missing_tools_say_where_they_were_looked_for_and_what_to_do(self):
        with tempfile.TemporaryDirectory(prefix="vazia é ") as d, mock.patch.object(toolbox, "IS_CHECKOUT", False), \
                mock.patch.dict(os.environ, {"MTF_CLANG": "", "MTF_SETUP_KIT": ""}):  # fmt: skip
            lay = layout.Layout(Path(d), Path(d), "windows")
            found = toolbox.find(lay, clang=str(Path(d) / "no-clang.exe"))
            for name in ("clang", "kit", "fonts", "pipeline-list", "sdl3"):
                self.assertFalse(found[name].ok, name)
                self.assertTrue(found[name].action)
            self.assertEqual(found["clang"].looked[0], f"--clang: {Path(d) / 'no-clang.exe'}")
            self.assertIn("installation", found["kit"].looked[-1])
            ctx = Context(lay, {n: t.path for n, t in found.items()},
                          {"tools_needed": {"clang": ["link"], "kit": ["link"]},
                           "missing": {n: t.describe() for n, t in found.items() if not t.ok}}, {}, {}, [])  # fmt: skip
            with self.assertRaises(SetupError) as e:
                Environment().run(ctx)
            self.assertEqual(e.exception.code, "tool-missing")
            self.assertEqual([t["tool"] for t in e.exception.fields["tools"]], ["clang", "kit"])
            self.assertEqual(e.exception.fields["tools"][0]["steps"], ["link"])


class StateAndLayoutTest(unittest.TestCase):
    def test_a_damaged_state_file_is_a_reset_and_a_save_is_whole(self):
        with tempfile.TemporaryDirectory(prefix="estado ü ") as d:
            p = Path(d) / "setup-state.json"
            self.assertEqual(state.load(p), (state.empty(), ""))
            p.write_text("{not json", encoding="utf-8")
            st, why = state.load(p)
            self.assertEqual(st, state.empty())
            self.assertIn("cannot be read", why)
            st["steps"]["a"] = {"key": "k"}
            state.save(p, st)
            self.assertEqual(state.load(p)[0]["steps"]["a"]["key"], "k")
            self.assertFalse(p.with_name(p.name + ".tmp").exists())

    def test_state_write_keeps_a_preexisting_temp_link_untouched(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            original = root / "original"
            original.write_bytes(b"keep")
            (root / "setup-state.json.tmp").hardlink_to(original)
            state.save(root / "setup-state.json", state.empty())
            self.assertEqual(original.read_bytes(), b"keep")
            self.assertEqual(state.load(root / "setup-state.json"), (state.empty(), ""))

    def test_the_marker_is_the_runtimes(self):
        header = (ROOT / "runtime" / "core" / "base" / "folders.h").read_text(encoding="utf-8")
        self.assertIn(f'#define FOLDERS_MARKER "{layout.MARKER}"', header)
        self.assertIn(f'#define FOLDERS_DATA_ENV "{layout.DATA_ENV}"', header)

    def test_the_data_folder_rule(self):
        self.assertEqual(layout.default_data(Path("i"), {}), Path("i"))
        self.assertEqual(layout.default_data(Path("i"), {layout.DATA_ENV: ""}), Path("i"))
        self.assertEqual(layout.default_data(Path("i"), {layout.DATA_ENV: "d"}), Path("d"))
        lay = layout.Layout(Path("i"), Path("d"), "linux")
        self.assertEqual(lay.child_env({})[layout.DATA_ENV], "d")
        self.assertNotIn(layout.DATA_ENV, layout.Layout(Path("i"), Path("i")).child_env({layout.DATA_ENV: "x"}))
        self.assertEqual(lay.program.name, "mtf-recomp")
        self.assertEqual(layout.Layout(Path("i"), Path("d"), "windows").new_program.name, "mtf-recomp-new.exe")


if __name__ == "__main__":
    unittest.main()
