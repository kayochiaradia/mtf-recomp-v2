"""Step `lift`: the game's main and sdk modules translated to C (recomp/gen.py --exefs) into <data>/game/code.

Why: the game's code runs as native C compiled on the player's PC from the runtime kit (docs/dev/reference/lifter.md).
The generated C is large (about 480 MB) and needed only to compile: the step is transient, its folder is removed once
the program is linked, and it runs again only when a link must.
doc: docs/dev/reference/setup-steps.md#the-steps
"""

from __future__ import annotations

import sys

from tools.setup import host, workers
from tools.setup.step import MB, Context, Step
from tools.setup.steps._tools import remove
from tools.setup.toolbox import CODE_ROOT


class Lift(Step):
    id = "lift"
    title = "Translating the game's code to C"
    weight = 9.0
    peak = space = 170 * MB
    inputs = ("extract",)
    transient = True
    sources = ("recomp/**/*",)

    def tools(self, ctx: Context) -> tuple[str, ...]:
        return ("numpy",)

    def present(self, ctx: Context, record: dict) -> bool:
        gen = ctx.layout.generated
        return all((gen / p).is_file() for p in ("layout.json", "main/manifest.json", "sdk/manifest.json"))

    def run(self, ctx: Context) -> dict:
        gen = ctx.layout.generated
        remove(gen)   # a fresh folder: no NRO slot of an earlier run is left in it
        jobs = workers.count(int(ctx.options.get("jobs") or 4), host.available_memory(), workers.LIFT_WORKER)
        ctx.run_tool([sys.executable, str(CODE_ROOT / "recomp" / "gen.py"), "--exefs", str(ctx.layout.exefs),
                      "--out", str(gen), "--jobs", str(jobs)], "lift-failed", "recomp/gen.py")  # fmt: skip
        return {"workers": jobs}
