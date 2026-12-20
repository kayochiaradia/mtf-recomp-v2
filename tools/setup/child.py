"""Runs one step of the preparation in a process of its own, started by the runner (tools/setup/runner.py).

Why: a step is stopped with everything it started (the runner ends the process tree), a step that crashes or is
killed leaves the runner and the state file whole, and each step's memory is given back when it ends. This process
talks to the runner over its standard output (one JSON message per line: progress, warnings); everything else it or
its tools print goes to standard error, which the runner writes to the log. Its result (the step's record, or its
error) goes to a file, written last.
doc: docs/dev/reference/setup-steps.md#how-a-step-runs

Usage (the runner's): python tools/setup/child.py CONTEXT.json RESULT.json
"""

from __future__ import annotations

import errno
import json
import os
import signal
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path[0] = str(ROOT)   # the code root, not this folder (whose names must not shadow the standard library's)

from tools.setup import host, registry  # noqa: E402
from tools.setup.codes import SetupError  # noqa: E402
from tools.setup.state import write_atomic  # noqa: E402
from tools.setup.step import Context  # noqa: E402


def main(argv: list[str]) -> int:
    host.die_with_parent()
    host.lower_priority()
    if os.name != "nt":   # stopped by the runner or its end: take every process of this step with it
        signal.signal(signal.SIGTERM, lambda *_: os.killpg(0, signal.SIGKILL))
    channel = os.fdopen(os.dup(1), "w", encoding="utf-8", newline="\n")
    os.dup2(2, 1)   # whatever this process or its tools write to standard output goes to the log
    sys.stdout = sys.stderr
    ctx = Context.from_json(Path(argv[1]).read_text(encoding="utf-8"))
    ctx.channel = channel
    os.environ.update(ctx.env)
    step = {s.id: s for s in registry.load(ctx.options.get("steps_module") or None)}[ctx.step]
    try:
        if ctx.mode == "cleanup":
            step.cleanup(ctx)
            result: dict = {"ok": True, "record": {}}
        else:
            result = {"ok": True, "record": step.run(ctx) or {}}
    except (SetupError, OSError) as e:
        if isinstance(e, OSError):
            if e.errno != errno.ENOSPC:
                raise
            e = SetupError("disk-space", f"the drive is full: {e}", folder=str(ctx.layout.data))
        result = {"ok": False, "code": e.code, "text": e.text, "fields": e.fields}
    write_atomic(Path(argv[2]), json.dumps(result, ensure_ascii=False, default=str))
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
