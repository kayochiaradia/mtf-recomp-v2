"""Step `capture`: the program without the NRO boots the game once, until ldr:ro hands over the NRO main builds;
the runtime writes it to <data>/game/nro/<sha256>.nro with capture.json and ends (tools/build/nro_setup.py).

Why: the NRO is the game's real code and exists only at run time (docs/dev/reference/nro-capture.md). The boot runs
with no graphics (`--gpu null`, as a checkout's build does) and reads the game's data through the RomFS index.
doc: docs/dev/reference/setup-steps.md#the-steps
"""

from __future__ import annotations

from tools.setup.codes import SetupError
from tools.setup.step import MB, Context, Step
from tools.setup.steps._tools import file_id, remove, tool

TIMEOUT = 300   # seconds; the measured boot takes under 10


class Capture(Step):
    id = "capture"
    title = "Booting the game once to capture its NRO"
    weight = 5.0
    peak = space = 30 * MB
    inputs = ("extract",)
    live = True   # rewrites the captured NRO the game loads
    needs = ("link", "nvn", "romfs")
    sources = ("tools/build/nro_setup.py",)

    def tools(self, ctx: Context) -> tuple[str, ...]:
        return ("sdl3",)

    def present(self, ctx: Context, record: dict) -> bool:
        try:
            return tool("tools/build", "nro_setup").captured_in(ctx.layout.game) is not None
        except ValueError:
            return False

    def run(self, ctx: Context) -> dict:
        ns = tool("tools/build", "nro_setup")
        lay = ctx.layout
        remove(lay.nro)   # an NRO of another copy or version must not be taken for this one's
        ctx.run_tool(ns.capture_command(lay.capture_program, lay.game, TIMEOUT, ("--gpu", "null")), "capture-failed",
                     "the capture boot", timeout=TIMEOUT + 60, env=lay.child_env())  # fmt: skip
        try:
            nro = ns.captured_in(lay.game)
        except ValueError as e:
            raise SetupError("capture-failed", str(e)) from None
        if not nro:
            raise SetupError("capture-failed", "the capture boot ended without writing the NRO (its log says why)")
        return {"nro": nro.name, "file": file_id(nro)}
