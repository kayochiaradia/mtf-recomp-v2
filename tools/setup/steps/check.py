"""Step `check`: the player's copy is this game, decrypted, complete, and the version this release prepares.

Why: every later step reads the copy; a wrong one is refused here with a stable code per reason (copy-encrypted,
copy-wrong-game, copy-wrong-version, copy-incomplete, copy-damaged, copy-not-found), which the RecompLauncher's
front end turns into its `wrong-input game <why>` line. Its key is the copy's path, size and date (a folder's: those of
its files too), so a moved or changed copy is checked again (tools/prepare/gamesource.py does the checking; the
version comes from the build ids).
doc: docs/dev/reference/setup-steps.md#the-steps
"""

from __future__ import annotations

from pathlib import Path

from tools.setup.codes import COPY_CODES, SetupError
from tools.setup.step import Context, Step
from tools.setup.steps._tools import tool

SOURCES = ("tools/prepare/gamesource.py", "tools/prepare/nup.py", "recomp/versions.py", "recomp/nso.py")


def check_path(path: str):
    """gamesource.check of the context's copy, its refusals as the runner's codes."""
    gs = tool("tools/prepare", "gamesource")
    nup = tool("tools/prepare", "nup")
    try:
        return gs.check(path)
    except gs.GameSourceError as e:
        raise SetupError(COPY_CODES[e.code], str(e), path=path, reason=e.code) from None
    except nup.NupError as e:
        raise SetupError("copy-damaged", f"{path}: {e}", path=path, reason="damaged") from None


def folder_files(path: Path) -> str:
    """GameSource.files_stamp of a folder copy, "" without one (a folder with no game: the step says so)."""
    gs = tool("tools/prepare", "gamesource")
    try:
        src = gs.find_game(path)
    except gs.GameSourceError:
        return ""
    return src.files_stamp() if src.kind == "folder" else ""


def checked(ctx: Context):
    return check_path(ctx.copy["path"])


class Check(Step):
    id = "check"
    title = "Checking your copy of the game"
    weight = 0.5
    sources = SOURCES

    def key_extra(self, ctx: Context) -> object:
        return ctx.copy

    def run(self, ctx: Context) -> dict:
        c = checked(ctx)
        r = c.romfs
        return {"copy": ctx.copy | {"version": c.version.name}, "version": c.version.name,
                "kind": c.source.kind, "romfs": "zstd" if r.zstd else "raw"}  # fmt: skip
