"""Step `shader-pack`: the translations packed into <data>/game/shaders/shaders.pack (tools/shaders/pack.py), put
in place in one rename, and the loose files removed (its cleanup).

Why: the runtime reads its shaders from the one pack at the start (docs/dev/reference/vk-shaders.md#the-pack) and
keeps using it only while no loose file of a key it holds has another size: loose files of an earlier preparation
are removed first. A translation the pack cannot hold keeps its loose files beside it, where the runtime reads them.
doc: docs/dev/reference/setup-steps.md#the-steps
"""

from __future__ import annotations

import importlib
import os
import re
import shutil

from tools.setup import host, workers
from tools.setup.codes import SetupError
from tools.setup.step import MB, Context, Step
from tools.setup.steps._tools import file_id, remove, same_file
from tools.shaders import programs

LOOSE = re.compile(r"[0-9a-f]{64}\.(spv|json|glsl)")


class ShaderPack(Step):
    id = "shader-pack"
    title = "Packing the shaders"
    weight = 79.0
    peak = 700 * MB
    space = -240 * MB   # the pack stays; the extracted shaders and the loose translations go
    inputs = ("shader-translate",)
    needs = ("shader-extract",)   # programs.bin lives beside the static index
    live = True   # rewrites the shader pack the game reads
    sources = ("tools/shaders/pack.py",)

    def present(self, ctx: Context, record: dict) -> bool:
        return (same_file(ctx.layout.pack, record.get("pack"))
                and same_file(ctx.layout.shaders / programs.NAME, record.get("programs")))

    def run(self, ctx: Context) -> dict:
        pk = importlib.import_module("tools.shaders.pack")
        ta = importlib.import_module("tools.shaders.translate_all")
        lay = ctx.layout
        out = lay.translations
        ctx.progress(0.1, text="Packing the shaders")
        try:
            readers = workers.readers(ctx.options.get("jobs", 4), ctx.options.get("cpus", 4), host.available_memory())
            n, size, left_out = pk.pack(out, readers=readers)
            packed = pk.index_keys(out / pk.NAME)
        except (OSError, ValueError, RuntimeError) as e:
            if getattr(e, "errno", None) == 28:
                raise
            raise SetupError("pack-failed", f"{e}") from None
        left = sorted(ta.whole(out) - packed)
        for line in left_out:
            print(f"shader-pack: left out of the pack (the runtime reads its loose files): {line}")
        lay.shaders.mkdir(parents=True, exist_ok=True)
        for name in os.listdir(lay.shaders):
            if LOOSE.fullmatch(name):
                (lay.shaders / name).unlink()
        os.replace(out / pk.NAME, lay.pack)
        programs.publish(lay.static_shaders, lay.shaders)
        for key in left:
            for ext in (".json", ".spv"):
                shutil.copy2(out / (key + ext), lay.shaders / (key + ext))
        ctx.progress(1.0, text="Packing the shaders")
        return {"pack": file_id(lay.pack), "count": n, "left_out": left, "readers": readers,
                "programs": file_id(lay.shaders / programs.NAME)}

    def cleanup(self, ctx: Context) -> None:
        remove(ctx.layout.shader_work)
