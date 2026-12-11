"""Step `extract`: the game's programs (its ExeFS) copied from the copy into <data>/game/exefs, verified.

Why: the lifter and the runtime read the ExeFS modules as plain files (tools/prepare/extract.py write_exefs: each
file written whole and checked against its package hash; main and sdk parsed). The RomFS is not copied: it is read
in place (the next step indexes it).
doc: docs/dev/reference/setup-steps.md#the-steps
"""

from __future__ import annotations

import json

from tools.setup.codes import SetupError
from tools.setup.step import MB, Context, Step
from tools.setup.steps._tools import tool
from tools.setup.steps.check import SOURCES, checked


class Extract(Step):
    id = "extract"
    title = "Copying the game's programs"
    weight = 1.0
    peak = space = 24 * MB
    inputs = ("check",)
    live = True   # rewrites the ExeFS and its state.json, which the game loads
    sources = ("tools/prepare/extract.py", *SOURCES)

    def present(self, ctx: Context, record: dict) -> bool:
        exefs = ctx.layout.exefs
        try:
            files = json.loads((ctx.layout.game / "state.json").read_text(encoding="utf-8"))["files"]
        except (OSError, ValueError, KeyError):
            return False
        return all((exefs / n).is_file() and (exefs / n).stat().st_size == f["size"] for n, f in files.items())

    def run(self, ctx: Context) -> dict:
        c = checked(ctx)
        ext = tool("tools/prepare", "extract")
        try:
            state = ext.write_exefs(c, ctx.layout.game, force=True)
        except ext.GameSourceError as e:
            raise SetupError("copy-damaged", str(e), path=ctx.copy["path"], reason=e.code) from None
        except ext.NupError as e:
            raise SetupError("copy-damaged", str(e), path=ctx.copy["path"], reason="damaged") from None
        except OSError as e:
            if e.errno == 28:   # ENOSPC: the child turns it into disk-space
                raise
            raise SetupError("extract-failed", f"writing {ctx.layout.exefs}: {e}", folder=str(ctx.layout.exefs)) from e
        return {"files": {n: f["size"] for n, f in state["files"].items()}, "version": state["version"]}
