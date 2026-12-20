"""Step `graphics` builds Vulkan pipelines with the installed program before the game is marked ready.

The program owns device selection, validation and cache writes. Setup owns progress and the receipt, so the
same work runs for both installers, and replacing a driver, list or cache needs no shader translation.
Usage: tools/setup/run.py --install FOLDER --force graphics
doc: docs/dev/reference/setup-steps.md#graphics-preparation
"""

from __future__ import annotations

import json
import re
import struct
from pathlib import Path

from tools.setup import workers
from tools.setup.codes import SetupError
from tools.setup.plan import hash_files
from tools.setup.step import MB, Context, Step
from tools.setup.steps._link import linked_program
from tools.setup.steps.environment import vulkan

CACHE = re.compile(r"vk-pipelines-([0-9a-f]{4,8})-([0-9a-f]{4,8})-[0-9a-f]{8}-([0-9a-f]{16})\.bin")
HEADER = struct.Struct("<4I16s")
RESULT = "mtf-graphics-result "
COUNTS = ("loaded", "refused", "listed", "processed", "shipped", "made", "compute", "missing", "unsupported",
          "failed", "motion", "motion_failed", "extra_failed", "programs", "programs_done", "programs_failed",
          "programs_skipped", "libraries")  # fmt: skip


def valid_cache(folder: Path, name: str, devices: list[dict]) -> bool:
    """The game rewrites the cache. Check its Vulkan header and current driver, never its timestamp."""
    m = CACHE.fullmatch(name) if isinstance(name, str) else None
    if not m:
        return False
    try:
        with (folder / name).open("rb") as stream:
            size, version, vendor, device, uuid = HEADER.unpack(stream.read(HEADER.size))
    except (OSError, struct.error):
        return False
    if (size, version, vendor, device) != (HEADER.size, 1, int(m[1], 16), int(m[2], 16)):
        return False
    return uuid.hex().startswith(m[3]) and any(
        d.get("ok") and d.get("cache") == name and d.get("uuid") == uuid.hex() for d in devices)


def receipt(lines: list[str]) -> dict:
    """A failed process or partial log must never certify an old cache."""
    try:
        row = json.loads(next(s[len(RESULT):] for s in reversed(lines) if s.startswith(RESULT)))
        if (isinstance(row, dict) and isinstance(row.get("cache"), str)
                and all(type(row.get(k)) is int and row[k] >= 0 for k in COUNTS)
                and row["compute"] <= row["made"] <= row["processed"] <= row["listed"]
                and row["made"] + row["failed"] + row["missing"] + row["unsupported"] <= row["processed"]
                and row["programs_failed"] + row["programs_skipped"] <= row["programs_done"] <= row["programs"]):
            return {k: row[k] for k in (*COUNTS, "cache")}
    except (ValueError, StopIteration):
        pass
    raise SetupError("graphics-failed", "the graphics program did not report a valid result", last=lines)


class Graphics(Step):
    id = "graphics"
    title = "Preparing graphics pipelines for this PC"
    weight = 14.0
    # The complete 1440p court list and fast-link libraries took 266 MiB on the test PC.
    # An atomic refresh can have the current file and its replacement on disk together.
    space = 320 * MB
    peak = 2 * space
    inputs = ("shader-pack", "link-nro")
    sources = ("tools/setup/vulkan.py",)

    def tools(self, ctx: Context) -> tuple[str, ...]:
        return ("sdl3", "pipeline-list")

    def key_extra(self, ctx: Context) -> object:
        return hash_files([ctx.layout.install / "pipeline-states.txt"])

    def present(self, ctx: Context, record: dict) -> bool:
        devices = vulkan().get("devices", [])
        if record.get("deferred"):
            return not any(d.get("ok") for d in devices)
        return valid_cache(ctx.layout.graphics_cache, record.get("cache", ""), devices)

    def run(self, ctx: Context) -> dict:
        lay = ctx.layout
        devices = ctx.records["environment"]["record"]["vulkan"]
        if not any(d.get("ok") for d in devices):
            # Environment has already raised vulkan-missing. The portable pack remains usable on another PC.
            return {"deferred": True}

        def progress(line: str) -> None:
            m = re.fullmatch(r"mtf-graphics-progress (\d{1,2})", line)
            if m:
                ctx.progress(int(m[1]) / 100, text=self.title)

        exe = linked_program(lay, ctx.records["link-nro"]["record"])
        if exe is None:
            raise SetupError("graphics-failed", "the linked program is missing or changed, run Setup again")
        threads = workers.graphics_threads(int(ctx.options.get("jobs") or 4))
        cmd = [str(exe), "--prepare-graphics", "--vk-shaders", str(lay.shaders), "--vk-cache-dir",
               str(lay.graphics_cache), "--vk-pipeline-states", ctx.tools["pipeline-list"], "--log-dir",
               str(lay.logs), "--timeout", "0", "--vk-prewarm-threads", str(threads)]  # fmt: skip
        try:
            lines = ctx.run_tool(cmd, "graphics-failed", self.title, env=lay.child_env(), on_line=progress)
        except SetupError as e:
            if e.fields.get("exit") != 2:
                raise
            ctx.warn("graphics-incomplete", "no usable device for graphics preparation", last=e.fields.get("last"))
            return {"deferred": True}
        result = receipt(lines)
        if not valid_cache(lay.graphics_cache, result["cache"], devices):
            raise SetupError("graphics-failed", "missing or incompatible Vulkan cache after preparation")
        packed = ctx.records["shader-pack"]["record"]
        problems = ("refused", "missing", "unsupported", "failed", "motion_failed", "extra_failed",
                    "programs_failed", "programs_skipped")
        if (not result["shipped"] or result["processed"] != result["listed"]
                or result["programs_done"] != result["programs"]
                or result["loaded"] != packed["count"] or packed.get("left_out")
                or any(result[k] for k in problems)):
            ctx.warn("graphics-incomplete", "some entries were not prepared on this PC", **result)
        ctx.progress(1.0, text=self.title)
        return result
