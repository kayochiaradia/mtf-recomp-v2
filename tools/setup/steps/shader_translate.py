"""Step `shader-translate`: every extracted shader translated to checked SPIR-V (tools/shaders/translate_all.py
translate_folder) into <data>/game/shaders/work/out, by as many workers as processors and free memory allow.

Why: the installed game never runs the translator (vk-translate 0); it reads the pack the next step makes. Each
translation is written whole (temporary names, renamed), so a stopped run resumes with the shaders not yet
translated. A shader the translator cannot take is a warning (shaders-untranslated: its draws are skipped), not a
failure. The worker count: tools/setup/workers.py (docs/dev/reference/setup-steps.md#the-memory-rule).
doc: docs/dev/reference/setup-steps.md#the-steps
"""

from __future__ import annotations

import importlib
import json

from tools.setup import host, workers
from tools.setup.codes import SetupError
from tools.setup.state import write_atomic
from tools.setup.step import MB, Context, Step

DONE = "done.json"


class ShaderTranslate(Step):
    id = "shader-translate"
    title = "Translating the game's shaders"
    weight = 298.0
    peak = space = 800 * MB
    inputs = ("shader-extract",)
    transient = True
    sources = ("sm86/**/*", "tools/shaders/translate_all.py", "tools/shaders/memory.py")

    def tools(self, ctx: Context) -> tuple[str, ...]:
        return ("shaderc",)

    def present(self, ctx: Context, record: dict) -> bool:
        return (ctx.layout.translations / DONE).is_file()

    def run(self, ctx: Context) -> dict:
        ta = importlib.import_module("tools.shaders.translate_all")
        lay = ctx.layout
        cpus = int(ctx.options.get("jobs") or 4)
        free = host.available_memory()
        jobs = workers.count(cpus, free, workers.TRANSLATE_WORKER)
        print(f"shader-translate: {jobs} workers ({cpus} processors, {free} bytes free)")
        if jobs < cpus:
            ctx.warn("memory-low", f"free memory allows {jobs} shader translators for {cpus} processors",
                     workers=jobs, cpus=cpus, free=free)  # fmt: skip
        (lay.translations / DONE).unlink(missing_ok=True)
        try:
            s = ta.translate_folder(lay.static_shaders, lay.translations, jobs, lay.shader_work / "results.tsv",
                                    lambda d, t: ctx.progress(done=d, total=t, unit="shaders",
                                                              text="Translating the game's shaders"))  # fmt: skip
        except ta.SdkMissing as e:
            raise SetupError("tool-missing", str(e), tools=[{"tool": "shaderc", "looked": [], "action": str(e)}]
                             ) from None  # fmt: skip
        except OSError as e:
            if e.errno == 28:
                raise
            raise SetupError("translate-failed", f"{e}") from None
        print(f"shader-translate: {s['whole']:,} of {s['keys']:,} whole ({s['skipped']:,} from an earlier run), "
              f"{s['wall_seconds']} s, worker peak {s['peak']} bytes; failed: {s['failed']}")
        if s["missing"]:
            ctx.warn("shaders-untranslated", f"{len(s['missing'])} of {s['keys']:,} shaders have no translation: "
                     "their draws are skipped", count=len(s["missing"]), keys=s["missing"][:20],
                     causes=[f["cause"] for f in s["failed"]][:10])  # fmt: skip
        record = {"shaders": s["keys"], "translated": s["whole"], "resumed": s["skipped"], "workers": jobs,
                  "worker_peak": s["peak"], "untranslated": s["missing"][:100]}  # fmt: skip
        write_atomic(lay.translations / DONE, json.dumps(record))
        return record
