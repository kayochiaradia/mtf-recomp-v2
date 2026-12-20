"""Finds the tools the preparation's steps run, and says for each missing one where it looked and what to do.

Why: on a player's PC every tool comes with the installation, in fixed places under the installation folder (the
release package of installer stage I4 puts them there); a developer runs the same steps from a checkout with the
tools of the checkout or explicit overrides. One module owns that lookup, so a missing tool is reported once, with
its name, before any step runs.
doc: docs/dev/reference/setup-steps.md#the-tools

Usage: found = find(layout, clang=None, kit=None); found["clang"].path; [t for t in found.values() if not t.ok]

Tools (name: where it is looked for, in order):
  python        the interpreter the runner runs under (sys.executable)
  python-zstd   its compression.zstd module (Python 3.14): the RomFS index of a .nup's compressed archive
  numpy         its numpy package: the lifter and the shader extraction
  clang         --clang, MTF_CLANG, <install>/tools/llvm/bin/clang(.exe), then (checkout) PATH, build/toolchain/
  kit           --kit, MTF_SETUP_KIT, <install>/kit, then (checkout) build/lib/<target>-avx2
  shaderc       libshaderc and SPIRV-Tools: MTF_VULKAN_SDK, <install>/tools/vulkan, then the SDK's own order
                (sm86/spirv/sdk.py: VULKAN_SDK, C:/VulkanSDK, the system's libraries)
  fonts         <install>/fonts, then (checkout) build/fonts
  pipeline-list <install>/pipeline-states.txt (the game reads it from beside the program)
  sdl3          Windows: <install>/SDL3.dll (the program loads it at the start: the capture and probe boots need it)
"""

from __future__ import annotations

import importlib.util
import os
import shutil
import sys
from dataclasses import dataclass, field
from pathlib import Path

from tools.setup.layout import Layout

CODE_ROOT = Path(__file__).resolve().parents[2]   # the folder holding recomp/, sm86/, tools/ (a checkout or a copy)
IS_CHECKOUT = (CODE_ROOT / "ARCHITECTURE.md").is_file()
REINSTALL = "the installation is incomplete: install it again from its release package"


@dataclass
class Tool:
    name: str
    path: str = ""
    looked: list[str] = field(default_factory=list)
    action: str = ""
    env: dict[str, str] = field(default_factory=dict)   # what the steps' processes need set to find it

    @property
    def ok(self) -> bool:
        return bool(self.path)

    def describe(self) -> dict:
        return {"tool": self.name, "looked": self.looked, "action": self.action}


def _exe(name: str, target: str) -> str:
    return name + (".exe" if target == "windows" and os.name == "nt" else "")


def _first(tool: Tool, candidates: list[tuple[str, Path | str | None]], want_dir: bool = False) -> Tool:
    for what, p in candidates:
        tool.looked.append(f"{what}: {p}" if p else f"{what}: not set")
        if p and (Path(p).is_dir() if want_dir else Path(p).is_file()):
            tool.path = str(p)
            return tool
    return tool


def find_clang(lay: Layout, given: str | None) -> Tool:
    t = Tool("clang", action=f"{REINSTALL}; a developer gives --clang or sets MTF_CLANG")
    cands: list[tuple[str, Path | str | None]] = [("--clang", given), ("MTF_CLANG", os.environ.get("MTF_CLANG")),
                                                  ("installation", lay.install / "tools" / "llvm" / "bin" /
                                                   _exe("clang", lay.target))]  # fmt: skip
    if IS_CHECKOUT:
        cands.append(("PATH", shutil.which("clang")))
        unpacked = sorted((CODE_ROOT / "build" / "toolchain").glob(f"*/bin/{_exe('clang', lay.target)}"))
        cands += [("checkout", p) for p in unpacked]
    return _first(t, cands)


def find_kit(lay: Layout, given: str | None) -> Tool:
    t = Tool("kit", action=f"{REINSTALL}; a developer gives --kit or sets MTF_SETUP_KIT (tools/build/build.py makes "
                           "one in build/lib/<target>-avx2)")  # fmt: skip
    cands: list[tuple[str, Path | str | None]] = [("--kit", given), ("MTF_SETUP_KIT", os.environ.get("MTF_SETUP_KIT")),
                                                  ("installation", lay.install / "kit")]  # fmt: skip
    if IS_CHECKOUT:
        cands.append(("checkout", CODE_ROOT / "build" / "lib" / f"{lay.target}-avx2"))
    for what, p in cands:
        t.looked.append(f"{what}: {p}" if p else f"{what}: not set")
        if p and (Path(p) / "kit.json").is_file():
            t.path = str(p)
            return t
    return t


def find_shaderc(lay: Layout) -> Tool:
    t = Tool("shaderc", action=f"{REINSTALL}; a developer installs the Vulkan SDK or sets MTF_VULKAN_SDK")
    bundled = lay.install / "tools" / "vulkan"
    if not os.environ.get("MTF_VULKAN_SDK") and bundled.is_dir():
        t.env["MTF_VULKAN_SDK"] = str(bundled)
    saved = {k: os.environ.get(k) for k in t.env}
    os.environ.update(t.env)
    try:
        from sm86.spirv import sdk

        t.path = sdk.library("shaderc")
        # Match sm86.spirv.validate.Validator. Ubuntu ships the command with static libraries.
        try:
            sdk.library("spirv-tools")
        except sdk.SdkMissing:
            t.looked.append(f"SPIR-V validator: {sdk.spirv_val()}")
        t.looked.append(f"found by sm86/spirv/sdk.py: {t.path}")
    except Exception as e:  # noqa: BLE001 - SdkMissing, or a broken SDK folder: reported as missing either way
        t.path = ""
        t.looked.append(str(e))
    finally:
        for k, v in saved.items():
            if v is None:
                os.environ.pop(k, None)
            else:
                os.environ[k] = v
    return t


# doc: docs/dev/reference/setup-steps.md#the-tools
def find(lay: Layout, clang: str | None = None, kit: str | None = None) -> dict[str, Tool]:
    """Every tool the steps may need, found or not."""
    out = {
        "python": Tool("python", sys.executable, [f"the runner's interpreter: {sys.executable}"]),
        "python-zstd": Tool("python-zstd", action=f"{REINSTALL} (its Python must be 3.14 or newer)"),
        "numpy": Tool("numpy", action=f"{REINSTALL} (its Python lacks numpy)"),
        "clang": find_clang(lay, clang),
        "kit": find_kit(lay, kit),
        "shaderc": find_shaderc(lay),
        "fonts": Tool("fonts", action=REINSTALL),
        "pipeline-list": Tool("pipeline-list", action=REINSTALL),
        "sdl3": Tool("sdl3", action=REINSTALL),
    }
    z = out["python-zstd"]
    z.looked.append(f"compression.zstd in Python {sys.version.split()[0]}")
    z.path = sys.executable if importlib.util.find_spec("compression") and _has_zstd() else ""
    n = out["numpy"]
    n.looked.append(f"numpy in {sys.executable}")
    spec = importlib.util.find_spec("numpy")
    n.path = str(spec.origin) if spec and spec.origin else ""
    fonts = [("installation", lay.install / "fonts")] + ([("checkout", CODE_ROOT / "build" / "fonts")]
                                                          if IS_CHECKOUT else [])  # fmt: skip
    _first(out["fonts"], fonts, want_dir=True)
    _first(out["pipeline-list"], [("installation", lay.install / "pipeline-states.txt")])
    if lay.target == "windows":
        _first(out["sdl3"], [("installation", lay.install / "SDL3.dll")])
    else:
        out["sdl3"].path = "the system's libSDL3.so.0"
    return out


def _has_zstd() -> bool:
    try:
        return importlib.util.find_spec("compression.zstd") is not None
    except ModuleNotFoundError:
        return False
