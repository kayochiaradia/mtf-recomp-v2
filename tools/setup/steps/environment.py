"""Step `environment`: can this PC prepare and run the game? The folders can be written, the data folder's path is
short enough, every tool the steps to run need is there, the processor has the x86-64-v3 level, and (a warning
only) a Vulkan 1.3 device is present.

Why: these fail in seconds here instead of after minutes of work in a later step. It runs whenever another step
runs (it has no outputs to keep). Free space is the runner's own check, after the plan (it knows the steps to run).
doc: docs/dev/reference/setup-steps.md#the-steps
"""

from __future__ import annotations

import json
import os
import subprocess
import sys

from tools.setup import cpu_level
from tools.setup.codes import SetupError
from tools.setup.layout import LONGEST, WINDOWS_PATH_LIMIT
from tools.setup.step import Context, Step
from tools.setup.toolbox import CODE_ROOT


def writable(folder) -> str:
    """"" when a file can be made and removed in folder (made first if missing), else why not."""
    probe = folder / f".setup-probe-{os.getpid()}"
    try:
        folder.mkdir(parents=True, exist_ok=True)
        probe.write_bytes(b"probe")
        probe.unlink()
        return ""
    except OSError as e:
        return str(e)


class Environment(Step):
    id = "environment"
    title = "Checking this PC"
    weight = 0.5
    always = True

    def run(self, ctx: Context) -> dict:
        lay = ctx.layout
        for which, folder in (("installation", lay.install), ("data", lay.data)):
            why = writable(folder)
            if why:
                raise SetupError("folder-not-writable", f"the {which} folder {folder} cannot be written: {why}",
                                 folder=str(folder), which=which)  # fmt: skip
        if lay.target == "windows":
            longest = len(str(lay.data)) + 1 + len(LONGEST)
            if longest > WINDOWS_PATH_LIMIT:
                raise SetupError("path-too-long", f"the data folder {lay.data} is too long: the preparation writes "
                                 f"paths of {longest} characters there, Windows' limit is {WINDOWS_PATH_LIMIT}",
                                 folder=str(lay.data), length=longest, limit=WINDOWS_PATH_LIMIT)  # fmt: skip
        needed = ctx.options.get("tools_needed", {})
        missing = [ctx.options["missing"][t] | {"steps": steps} for t, steps in needed.items() if not ctx.tools.get(t)]
        if missing:
            names = ", ".join(m["tool"] for m in missing)
            raise SetupError("tool-missing", f"the steps to run need tools that are not there: {names}",
                             tools=missing)  # fmt: skip
        ctx.progress(0.3, text="Checking the processor")
        lacks, how = cpu_level.lacking(ctx.tools.get("clang", ""))
        print(f"environment: processor checked with {how}: lacks {lacks or 'nothing'}", file=sys.stderr)
        if lacks:
            raise SetupError("cpu-level", f"this processor lacks {', '.join(lacks)} of the x86-64-v3 level the game is "
                             "built for", lacks=lacks)  # fmt: skip
        ctx.progress(0.6, text="Looking for a Vulkan 1.3 device")
        vk = vulkan()
        print(f"environment: vulkan: {vk}", file=sys.stderr)
        if not vk.get("ok"):
            ctx.warn("vulkan-missing", f"the game will not start on this PC as it is: {vk.get('why')}",
                     devices=vk.get("devices", []))  # fmt: skip
        return {"cpu_checked_with": how, "vulkan": vk.get("devices", [])}


def vulkan() -> dict:
    """tools/setup/vulkan.py's answer, from a process of its own (a driver may crash while asked)."""
    try:
        r = subprocess.run([sys.executable, str(CODE_ROOT / "tools" / "setup" / "vulkan.py")], capture_output=True,
                           text=True, timeout=60, check=False)  # fmt: skip
        return json.loads(r.stdout.strip().splitlines()[-1]) if r.returncode == 0 and r.stdout.strip() else {
            "ok": False, "why": f"the Vulkan check ended with exit {r.returncode}", "devices": []}  # fmt: skip
    except (OSError, ValueError, subprocess.TimeoutExpired) as e:
        return {"ok": False, "why": f"the Vulkan check failed: {e}", "devices": []}
