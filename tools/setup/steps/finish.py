"""Step `finish`: the new program renamed over the old one, what the run no longer needs removed, and the ready file
written last (<data>/game/ready.json, in one rename): the game is prepared.

Why: until this step the player's earlier program and everything it reads stay as they were, so a stopped or failed
preparation leaves the game that worked (setup-steps.md#what-an-interrupted-run-leaves). ready.json is the file the
RecompLauncher's manifest names in `prepare.done`. A program that is running cannot be replaced: in-use.
doc: docs/dev/reference/setup-steps.md#the-steps
"""

from __future__ import annotations

import json
import os
from datetime import datetime, timezone

from tools.setup import host
from tools.setup.codes import SetupError
from tools.setup.state import write_atomic
from tools.setup.step import MB, Context, Step
from tools.setup.steps._link import linked_program
from tools.setup.steps._tools import file_id, remove, same_file, version_of

FORMAT = 1


class Finish(Step):
    id = "finish"
    title = "Putting the prepared game in place"
    weight = 0.5
    peak = 0
    space = -65 * MB
    inputs = ("link-nro", "nvn", "romfs", "extract", "shader-pack", "graphics")

    def tools(self, ctx: Context) -> tuple[str, ...]:
        return ("fonts", "pipeline-list", "sdl3")   # the game reads them from beside the program: they ship with it

    def present(self, ctx: Context, record: dict) -> bool:
        return ctx.layout.ready.is_file() and same_file(ctx.layout.program, record.get("program"))

    def run(self, ctx: Context) -> dict:
        lay = ctx.layout
        program = linked_program(lay, ctx.records["link-nro"]["record"])
        if program is None:
            raise SetupError("finish-failed", "the linked program is missing or changed, run Setup again",
                             path=str(lay.program))  # fmt: skip
        if program == lay.new_program:
            if host.program_in_use(lay.program):
                raise SetupError("in-use", f"{lay.program} is running (the game is open): close it and prepare again",
                                 what="game", path=str(lay.program))  # fmt: skip
            try:
                os.replace(lay.new_program, lay.program)
            except OSError as e:
                raise SetupError("finish-failed", f"{lay.new_program} cannot replace {lay.program}: {e}",
                                 path=str(lay.program)) from None  # fmt: skip
        for leftover in (lay.capture_program, lay.code, lay.shader_work):
            remove(leftover)
        ready = {"format": FORMAT, "version": version_of(ctx), "program": lay.program.name,
                 "copy": ctx.copy.get("path", ""), "at": datetime.now(timezone.utc).isoformat(timespec="seconds")}
        write_atomic(lay.ready, json.dumps(ready, indent=1, ensure_ascii=False) + "\n")
        return {"program": file_id(lay.program)}
