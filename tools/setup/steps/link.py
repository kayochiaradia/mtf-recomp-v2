"""Step `link`: the game's program without its NRO (main and sdk only), linked from the runtime kit as
<install>/mtf-recomp-capture(.exe).

Why: the game's real code is an NRO that main builds at run time (docs/dev/reference/nro-capture.md); this program
boots once to capture it, and runs the NVN probe before that. It sits in the installation beside the libraries and
the marker so it runs as the installation does; the last step removes it.
doc: docs/dev/reference/setup-steps.md#the-steps
"""

from __future__ import annotations

from tools.setup.step import MB, Context, Step
from tools.setup.steps._link import SOURCES, compile_and_link
from tools.setup.steps._tools import clang_identity, kit_identity, same_file


class Link(Step):
    id = "link"
    title = "Compiling the game (without its NRO)"
    weight = 27.0
    peak = space = 150 * MB
    inputs = ("lift",)
    transient = True
    sources = SOURCES

    def key_extra(self, ctx: Context) -> object:
        return {"kit": kit_identity(ctx), "clang": clang_identity(ctx)}

    def tools(self, ctx: Context) -> tuple[str, ...]:
        return ("clang", "kit")

    def present(self, ctx: Context, record: dict) -> bool:
        return same_file(ctx.layout.capture_program, record.get("program"))

    def run(self, ctx: Context) -> dict:
        return compile_and_link(ctx, nro=False, exe=ctx.layout.capture_program)
