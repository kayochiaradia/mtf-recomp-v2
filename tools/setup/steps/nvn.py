"""Step `nvn`: the NVN driver's tables (procs.tsv, devinfo.tsv) written by the program's own probe
(`mtf-recomp-capture --nvn-probe`), into <data>/game/nvn.

Why: the runtime does not start without them (docs/dev/reference/nvn-objects.md#the-probe); the probe runs the
driver's lifted code and stops before anything that needs them, so it is the program that makes its own tables. The
capture boot needs them: this step comes first. Its key holds the kit, whose library holds the probe's code.
doc: docs/dev/reference/setup-steps.md#the-steps
"""

from __future__ import annotations

from tools.setup.step import MB, Context, Step
from tools.setup.steps._tools import file_id, kit_identity

TIMEOUT = 120   # the probe takes 0.2 s


class Nvn(Step):
    id = "nvn"
    title = "Reading the graphics driver's tables"
    weight = 0.5
    peak = space = 1 * MB
    inputs = ("extract",)
    live = True   # rewrites the NVN tables the program reads at its start
    needs = ("link",)

    def key_extra(self, ctx: Context) -> object:
        return {"kit": kit_identity(ctx)}

    def tools(self, ctx: Context) -> tuple[str, ...]:
        return ("sdl3",)

    def present(self, ctx: Context, record: dict) -> bool:
        return all((ctx.layout.nvn / n).is_file() for n in ("procs.tsv", "devinfo.tsv"))

    def run(self, ctx: Context) -> dict:
        lay = ctx.layout
        ctx.run_tool([str(lay.capture_program), "--nvn-probe", "--game-dir", str(lay.game), "--window-focus", "0",
                      "--timeout", str(TIMEOUT)], "probe-failed", "the NVN probe", timeout=TIMEOUT + 60,
                     env=lay.child_env())  # fmt: skip
        return {n: file_id(lay.nvn / n) for n in ("procs.tsv", "devinfo.tsv")}
