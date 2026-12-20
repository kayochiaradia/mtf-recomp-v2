"""Where the SPIR-V tools are: libshaderc (GLSL -> SPIR-V) and SPIRV-Tools (validation), from the Vulkan SDK.

Order: MTF_VULKAN_SDK, then VULKAN_SDK (the SDK's own installer sets it on Windows, its setup-env.sh on Linux), then
the newest C:/VulkanSDK/<version> on Windows, then the system's libraries (Ubuntu: libshaderc1; its spirv-tools package
has the spirv-val program but no shared library, so validate.py runs the program there).
"""

from __future__ import annotations

import ctypes.util
import os
import shutil
import sys
from pathlib import Path

HOW = ("install the Vulkan SDK (https://vulkan.lunarg.com/sdk/home) and set VULKAN_SDK to its folder, or set "
       "MTF_VULKAN_SDK; on Ubuntu the packages libshaderc1 (libshaderc.so.1) and spirv-tools (the spirv-val "
       "program, used when no shared SPIRV-Tools library is found) may do instead")  # fmt: skip
# file names per system: (folder in the SDK, shaderc, SPIRV-Tools, spirv-val)
NAMES = {
    "win32": ("Bin", "shaderc_shared.dll", "SPIRV-Tools-shared.dll", "spirv-val.exe"),
    "linux": ("lib", "libshaderc_shared.so.1", "libSPIRV-Tools-shared.so", "spirv-val"),
}


class SdkMissing(RuntimeError):
    pass


def roots() -> list[Path]:
    out = [Path(os.environ[v]) for v in ("MTF_VULKAN_SDK", "VULKAN_SDK") if os.environ.get(v)]
    if sys.platform == "win32":
        base = Path("C:/VulkanSDK")
        if base.is_dir():
            out += sorted((p for p in base.iterdir() if p.is_dir()), key=lambda p: [int(x) if x.isdigit() else 0
                                                                                   for x in p.name.split(".")],
                          reverse=True)  # fmt: skip
    return out


def _names() -> tuple[str, str, str, str]:
    return NAMES.get(sys.platform, NAMES["linux"])


def library(which: str) -> str:
    """Path of 'shaderc' or 'spirv-tools'."""
    sub, shaderc, tools, _ = _names()
    name = shaderc if which == "shaderc" else tools
    # LunarG uses shaderc_shared. Ubuntu's libshaderc1 exports the same C API as libshaderc.so.1.
    # doc: docs/dev/reference/setup-program.md#package-layout
    distro = sys.platform.startswith("linux") and which == "shaderc"
    for root in roots():
        for folder in (root / sub, root / "Bin", root / "lib", root / "x86_64" / "lib"):
            for candidate in ((name, "libshaderc.so.1") if distro else (name,)):
                if (folder / candidate).is_file():
                    return str(folder / candidate)
    found = ctypes.util.find_library("shaderc_shared" if which == "shaderc" else "SPIRV-Tools-shared")
    if not found and distro:
        found = ctypes.util.find_library("shaderc")
    if found:
        return found
    raise SdkMissing(f"no {name}: {HOW}")


def spirv_val() -> str:
    exe = _names()[3]
    for root in roots():
        for folder in (root / "Bin", root / "bin", root / "x86_64" / "bin"):
            if (folder / exe).is_file():
                return str(folder / exe)
    found = shutil.which("spirv-val")
    if found:
        return found
    raise SdkMissing(f"no {exe}: {HOW}")
