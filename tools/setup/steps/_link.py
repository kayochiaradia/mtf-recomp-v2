"""What the two link steps share: compile the generated C against the runtime kit and link the program
(tools/build/link_game.py's functions, the link-only mode), with the units counted as progress.

Why: the program without the NRO (to capture it and run the NVN probe) and the program with it are linked the same
way from the same objects folder, so the second compiles only the NRO's C and the glue.
doc: docs/dev/reference/setup-steps.md#the-steps
"""

from __future__ import annotations

from pathlib import Path

from tools.setup.codes import SetupError
from tools.setup.step import Context
from tools.setup.steps._tools import file_id, tool, version_of

SOURCES = ("tools/build/link_game.py", "tools/build/objects.py", "tools/build/runtime_kit.py")


def compile_and_link(ctx: Context, nro: bool, exe: Path) -> dict:
    rk = tool("tools/build", "runtime_kit")
    lg = tool("tools/build", "link_game")
    objects = tool("tools/build", "objects")
    lay = ctx.layout
    try:
        kit = rk.load(Path(ctx.tools["kit"]))
    except rk.KitError as e:
        raise SetupError("tool-missing", str(e), tools=[{"tool": "kit", "looked": [ctx.tools["kit"]],
                                                         "action": str(e)}]) from None  # fmt: skip
    b = objects.Builder(ctx.tools["clang"], kit.target, lay.objects, int(ctx.options.get("jobs") or 4))
    b.progress = lambda done, total: ctx.progress(done=done, total=total, unit="files", text="Compiling the game")
    units = lg.game_units(b, kit, kit.root, lay.generated, version_of(ctx), lay.objects, nro=nro)
    b.run(units)
    if b.errors:
        raise SetupError("compile-failed", f"{len(b.errors)} of {len(units)} files did not compile",
                         failed=len(b.errors), first=b.errors[0][:3000])  # fmt: skip
    exe.unlink(missing_ok=True)   # never a program a stopped link left behind: link() skips one newer than its inputs
    ctx.progress(1.0, text="Linking the game")
    err = lg.link(b, kit, [u[1] for u in units], exe, lay.objects / "link.rsp")
    if err:
        raise SetupError("link-failed", err[:3000])
    return {"program": file_id(exe), "compiled": b.compiled, "cached": b.cached, "units": len(units)}
