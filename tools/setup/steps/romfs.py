"""Step `romfs`: the index of the game's data (its RomFS), read in place from the copy: the image's tables, the map
of where each file's bytes are, and the block index of the big zstd archive `42` (tools/prepare/romfs.py).

Why: the runtime serves the game's data storage from this index (docs/dev/reference/fs.md#the-romfs-image); the
.nup is not copied (it would be 8 GB more). The index names the copy's path, so the step's key holds the copy's
path, size and date: a moved or changed copy is indexed again (and a missing one is copy-moved before any step).
doc: docs/dev/reference/setup-steps.md#the-steps
"""

from __future__ import annotations

from tools.setup.codes import COPY_CODES, SetupError
from tools.setup.step import MB, Context, Step
from tools.setup.steps._tools import tool
from tools.setup.steps.check import SOURCES

MIB = 1 << 20


class Romfs(Step):
    id = "romfs"
    title = "Indexing the game's data"
    weight = 15.0
    peak = space = 260 * MB
    inputs = ("check",)
    live = True   # rewrites the RomFS index the game reads its data through
    sources = ("tools/prepare/romfs.py", "tools/prepare/zstd_index.py", *SOURCES)

    def tools(self, ctx: Context) -> tuple[str, ...]:
        return ("python-zstd",) if ctx.copy.get("kind") == "file" else ()

    def present(self, ctx: Context, record: dict) -> bool:
        romfs = ctx.layout.romfs
        if not all((romfs / n).is_file() for n in ("map.tsv", "meta.bin", "state.json")):
            return False
        return all((romfs / n).is_file() for n in record.get("side_files", []))

    def run(self, ctx: Context) -> dict:
        rom = tool("tools/prepare", "romfs")
        gs = tool("tools/prepare", "gamesource")
        zi = tool("tools/prepare", "zstd_index")
        path = ctx.copy["path"]

        def progress(done: int, total: int) -> None:
            ctx.progress(done=done // MIB, total=max(1, total // MIB), unit="MiB", text="Indexing the game's data")

        try:
            r = rom.write(gs.find_game(path), ctx.layout.romfs, force=True, progress=progress)
        except gs.GameSourceError as e:
            raise SetupError(COPY_CODES[e.code], str(e), path=path, reason=e.code) from None
        except zi.ZstdIndexError as e:
            raise SetupError("copy-damaged", f"the archive of {path}: {e}", path=path, reason="damaged") from None
        except OSError as e:
            if e.errno == 28:
                raise
            raise SetupError("romfs-failed", f"writing {ctx.layout.romfs}: {e}", folder=str(ctx.layout.romfs)) from e
        side = [f.src for f in r.get("list", []) if f.kind in ("side", "zidx")]
        side += [s[:-5] + ".side" for s in side if s.endswith(".zidx")]
        return {"files": r["files"], "image_size": r.get("image_size"), "side_files": sorted(side)}
