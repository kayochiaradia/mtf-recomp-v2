"""Step `lift-nro`: the captured NRO translated to C into its reserved slot nro0 (recomp/gen.py --module).

Why: with it the program runs the NRO's code natively instead of capturing it (docs/dev/reference/nro-module.md).
Transient like `lift`: the C is removed once the program is linked.
doc: docs/dev/reference/setup-steps.md#the-steps
"""

from __future__ import annotations

import sys

from tools.setup import host, workers
from tools.setup.codes import SetupError
from tools.setup.step import MB, Context, Step
from tools.setup.steps._tools import remove, tool
from tools.setup.toolbox import CODE_ROOT


class LiftNro(Step):
    id = "lift-nro"
    title = "Translating the game's NRO to C"
    weight = 14.0
    peak = space = 360 * MB
    inputs = ("capture", "lift")
    transient = True
    sources = ("recomp/**/*",)

    def tools(self, ctx: Context) -> tuple[str, ...]:
        return ("numpy",)

    def present(self, ctx: Context, record: dict) -> bool:
        return (ctx.layout.generated / "nro0" / "manifest.json").is_file()

    def run(self, ctx: Context) -> dict:
        ns = tool("tools/build", "nro_setup")
        nro = ns.captured_in(ctx.layout.game)
        if not nro:
            raise SetupError("capture-failed", "no captured NRO to lift: the capture step's output is gone")
        remove(ctx.layout.generated / ns.SLOT)
        jobs = workers.count(int(ctx.options.get("jobs") or 4), host.available_memory(), workers.LIFT_WORKER)
        ctx.run_tool([sys.executable, str(CODE_ROOT / "recomp" / "gen.py"), "--module", str(nro), "--name", ns.SLOT,
                      "--out", str(ctx.layout.generated), "--jobs", str(jobs)],
                     "lift-failed", "recomp/gen.py --module")  # fmt: skip
        return {"workers": jobs}
