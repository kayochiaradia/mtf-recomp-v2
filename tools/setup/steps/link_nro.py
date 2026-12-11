"""Step `link-nro`: the game's program with its NRO, linked from the runtime kit as <install>/mtf-recomp-new(.exe);
the last step renames it over the program. Its cleanup removes the generated C and the objects.

Why: a preparation that stops or fails before the end leaves the program the player had working (it is replaced
only by the last step, in one rename). The generated C and the objects (about 0.6 GB) are needed by no later step;
removing them here, once the record is saved, keeps them out of the peak of the shader steps.
doc: docs/dev/reference/setup-steps.md#the-steps
"""

from __future__ import annotations

from tools.setup.step import MB, Context, Step
from tools.setup.steps._link import SOURCES, compile_and_link
from tools.setup.steps._tools import clang_identity, kit_identity, remove, same_file


class LinkNro(Step):
    id = "link-nro"
    title = "Compiling the game"
    weight = 55.0
    peak = 400 * MB
    space = -500 * MB   # the program stays; the generated C and the objects go
    inputs = ("lift-nro", "lift")
    transient = True
    sources = SOURCES

    def key_extra(self, ctx: Context) -> object:
        return {"kit": kit_identity(ctx), "clang": clang_identity(ctx)}

    def tools(self, ctx: Context) -> tuple[str, ...]:
        return ("clang", "kit")

    def present(self, ctx: Context, record: dict) -> bool:
        """Its program is there under its own name, or already renamed by the last step (a rename keeps the size
        and the date it recorded)."""
        lay = ctx.layout
        return lay.new_program.is_file() or same_file(lay.program, record.get("program"))

    def run(self, ctx: Context) -> dict:
        return compile_and_link(ctx, nro=True, exe=ctx.layout.new_program)

    def cleanup(self, ctx: Context) -> None:
        remove(ctx.layout.code)
