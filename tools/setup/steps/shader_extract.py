"""Step `shader-extract`: every shader of the game, read from its data (through the RomFS index) and from the NRO,
into <data>/game/shaders/work/static by key (tools/shaders/extract.py extract_all).

Why: the game's shaders are translated ahead, all of them (35,045 in 1.1.1), so the installed game never starts the
translator (docs/dev/reference/vk-shaders.md#the-static-pack). Transient: the folder is removed with the
translations once the pack is in place. A stopped extraction starts over (its files are not written whole one by
one, and it is the shorter of the two shader steps).
doc: docs/dev/reference/setup-steps.md#the-steps
"""

from __future__ import annotations

import importlib

from tools.setup import host, workers
from tools.setup.codes import SetupError
from tools.setup.step import MB, Context, Step
from tools.setup.steps._tools import remove


class ShaderExtract(Step):
    id = "shader-extract"
    title = "Reading the game's shaders"
    weight = 178.0
    peak = space = 190 * MB
    inputs = ("romfs", "capture")
    transient = True
    sources = ("tools/shaders/extract.py", "tools/shaders/programs.py", "tools/shaders/memory.py",
               "tools/survey/cra.py", "tools/survey/shader_census.py", "sm86/front/*.py",
               "tools/prepare/zstd_index.py")  # fmt: skip

    def tools(self, ctx: Context) -> tuple[str, ...]:
        return ("numpy",)

    def present(self, ctx: Context, record: dict) -> bool:
        return all((ctx.layout.static_shaders / f).is_file() for f in ("index.tsv", "programs.bin"))

    def run(self, ctx: Context) -> dict:
        ex = importlib.import_module("tools.shaders.extract")
        lay = ctx.layout
        cpus = int(ctx.options.get("jobs") or 4)
        jobs = workers.count(cpus, host.available_memory(), workers.EXTRACT_WORKER)
        print(f"shader-extract: {jobs} workers ({cpus} processors, {host.available_memory()} bytes free)")
        remove(lay.static_shaders)
        try:
            index, errors, peak = ex.extract_all(lay.game, lay.static_shaders, jobs, lambda d, t: ctx.progress(
                done=d, total=t, unit="files", text="Reading the game's shaders"))  # fmt: skip
        except (ex.cra.CraError, OSError, ValueError) as e:
            if getattr(e, "errno", None) == 28:
                raise
            raise SetupError("shaders-extract-failed", f"the game's data cannot be read: {e}") from None
        for e in errors:
            print(f"shader-extract: {e}")
        if errors:
            raise SetupError("shaders-extract-failed", f"{len(errors)} of the game's files could not be read for "
                             "their shaders (the log names them)", failed=len(errors),
                             first=errors[0])  # fmt: skip
        return {"shaders": len(index), "workers": jobs, "worker_peak": peak}
