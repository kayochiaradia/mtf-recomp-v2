"""A step of the preparation (the Command of tools/setup) and the context it runs with.

Why: every step has the same shape, so the runner plans, keys, skips, runs and resumes them all the same way; a new
step is a new file under tools/setup/steps/ and a row of tools/setup/registry.py. The context is what a step may
use: the layout, the tools found, the options, the records of the steps before it, and (in the step's own process)
the channel back to the runner for progress and warnings.
doc: docs/dev/reference/setup-steps.md#a-step

A step declares:
  id, title       its stable name (events, --force, --from, the state file) and a short English text
  weight          its measured seconds (the overall progress's weights: setup-steps.md#the-measured-table)
  peak, space     the bytes it needs free while it runs, and the bytes it leaves on the drive (negative: frees)
  inputs          the steps whose outputs it reads; their keys are part of its key, so a change runs it again
  needs           steps whose outputs it reads but whose change does not change its result (the program it boots)
  transient       its outputs are removed later in the run (the generated C, the loose shaders): it is current by
                  its key alone, and runs again only when a step that reads it runs and its outputs are gone
  always          it runs whenever another step runs (the environment checks)
  sources         the code files (relative to the code root, globs allowed) whose content is part of its key
and implements key_extra (what else its result depends on), tools (the tools it runs), present (its outputs are
there), run (the work; returns the record kept in the state file) and cleanup (what it removes once its record is
saved: the files earlier steps made for it alone).
"""

from __future__ import annotations

import json
import os
import subprocess
import sys
import threading
from collections import deque
from pathlib import Path
from typing import Callable, TextIO

from tools.setup.codes import BY_CODE, SetupError
from tools.setup.layout import Layout
from tools.setup.toolbox import CODE_ROOT

SPACE_PER_FILE = 4096   # a file's least cost on the drive, for estimates of many small files


class Context:
    """What a step sees. In the runner (planning) the channel is silent; in the step's process it reaches the
    runner."""

    def __init__(self, layout: Layout, tools: dict[str, str], options: dict, copy: dict, records: dict,
                 plan: list[str], env: dict[str, str] | None = None):  # fmt: skip
        self.layout = layout
        self.tools = tools            # name -> path ("" when missing)
        self.options = options        # jobs, ... (the runner's options a step reads)
        self.copy = copy              # the player's copy: path, kind, size, mtime_ns (the check step's record)
        self.records = records        # step id -> its record of the last run that finished
        self.plan = plan              # the ids of the steps this run runs
        self.env = env or {}          # set in every process a step starts (tools found in the installation)
        self.channel: TextIO | None = None
        self.step = ""
        self.mode = "run"             # run | cleanup

    # --- the hand-over to a step's process ------------------------------------------------------------------------
    def to_json(self) -> str:
        lay = self.layout
        return json.dumps({"install": str(lay.install), "data": str(lay.data), "target": lay.target,
                           "tools": self.tools, "options": self.options, "copy": self.copy, "records": self.records,
                           "plan": self.plan, "env": self.env, "step": self.step, "mode": self.mode},
                          ensure_ascii=False)  # fmt: skip

    @classmethod
    def from_json(cls, text: str) -> Context:
        d = json.loads(text)
        c = cls(Layout(Path(d["install"]), Path(d["data"]), d["target"]), d["tools"], d["options"], d["copy"],
                d["records"], d["plan"], d["env"])  # fmt: skip
        c.step, c.mode = d["step"], d["mode"]
        return c

    # --- the channel (a step's process) ---------------------------------------------------------------------------
    def _send(self, msg: dict) -> None:
        if self.channel:
            self.channel.write(json.dumps(msg, ensure_ascii=False) + "\n")
            self.channel.flush()

    def progress(self, fraction: float | None = None, done: int | None = None, total: int | None = None,
                 unit: str = "", text: str = "") -> None:  # fmt: skip
        """The step's progress: a fraction (0-1), or real counts (done of total, in `unit`) that make it."""
        if fraction is None and done is not None and total:
            fraction = done / total
        msg: dict = {"kind": "progress", "fraction": max(0.0, min(1.0, fraction or 0.0)), "text": text}
        if done is not None and total is not None:
            msg |= {"done": done, "total": total, "unit": unit}
        self._send(msg)

    def warn(self, code: str, text: str, **fields: object) -> None:
        if code not in BY_CODE or BY_CODE[code].kind != "warning":
            raise ValueError(f"{code!r} is not a warning code of tools/setup/codes.py")
        self._send({"kind": "warning", "code": code, "text": text, "fields": fields})

    def run_tool(self, cmd: list[str], code: str, what: str, timeout: float | None = None,
                 env: dict[str, str] | None = None, cwd: Path | None = None,
                 on_line: Callable[[str], None] | None = None) -> list[str]:  # fmt: skip
        """Runs a tool with its output going to the log (this process's stderr); returns its last lines. env: the
        environment to start from (default this process's); the context's env is set over it. A non-zero exit or a
        timeout raises SetupError(code) with the exit code and the last lines."""
        full_env = {**(env if env is not None else os.environ), **self.env}
        tail: deque[str] = deque(maxlen=12)
        print(f"setup: {what}: {' '.join(cmd)}", file=sys.stderr, flush=True)
        p = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=full_env,
                             cwd=cwd or CODE_ROOT, text=True, encoding="utf-8", errors="replace")  # fmt: skip

        def pump() -> None:
            assert p.stdout is not None
            for line in p.stdout:
                sys.stderr.write(line)
                tail.append(line.rstrip())
                if on_line is not None:
                    on_line(line.rstrip())
            sys.stderr.flush()

        reader = threading.Thread(target=pump, daemon=True)
        reader.start()
        try:
            rc = p.wait(timeout)
        except subprocess.TimeoutExpired:
            p.kill()
            p.wait()
            reader.join(5)
            raise SetupError(code, f"{what} did not end within {timeout:.0f} s", seconds=timeout,
                             last=list(tail)) from None  # fmt: skip
        reader.join(30)
        if rc:
            raise SetupError(code, f"{what} failed (exit {rc})", exit=rc, last=list(tail))
        return list(tail)


MB = 1000 * 1000   # the steps' disk figures: measured sizes rounded up (setup-steps.md#the-measured-table)


# doc: docs/dev/reference/setup-steps.md#a-step
class Step:
    id = ""
    title = ""
    weight = 1.0   # its share of the overall progress: its measured seconds
    peak = 0       # bytes it adds to the drive at most while it runs
    space = 0      # bytes it leaves (negative: it removes more than it writes)
    inputs: tuple[str, ...] = ()
    needs: tuple[str, ...] = ()
    transient = False
    optional = False  # runs after preparation and keeps durable receipts while retrying
    always = False
    live = False   # it rewrites in place files the installed game reads: the ready file goes before it runs
    sources: tuple[str, ...] = ()
    version = 1   # raised when the step's own logic changes in a way its sources' hash would not show

    def enabled(self, ctx: Context) -> bool:
        return True

    def key_extra(self, ctx: Context) -> object:
        """What the step's result depends on besides its inputs and sources (options, the copy, the kit)."""
        return None

    def tools(self, ctx: Context) -> tuple[str, ...]:
        return ()

    def present(self, ctx: Context, record: dict) -> bool:
        """Its outputs are there as its last run left them."""
        return True

    def run(self, ctx: Context) -> dict:
        raise NotImplementedError

    def cleanup(self, ctx: Context) -> None:
        """Run in a process of its own after the step's record is saved (a run killed before it leaves the files to
        the last step, which removes what is left)."""


def sources_of(step: Step) -> list[Path]:
    """The files whose content is part of the step's key: its own module and its declared sources."""
    import inspect

    own = inspect.getsourcefile(type(step))
    out = [Path(own)] if own else []
    for pattern in step.sources:
        found = sorted(p for p in CODE_ROOT.glob(pattern) if p.is_file() and "__pycache__" not in p.parts)
        out += found if found else [CODE_ROOT / pattern]   # a missing file is hashed as missing
    return out
