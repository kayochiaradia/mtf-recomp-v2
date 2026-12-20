"""Build the host's SMAA shaders so players need no shader compiler.
Run python runtime/gfx/vk/smaa/compile.py with glslc from the Vulkan SDK on PATH.
"""
import struct
import subprocess
from pathlib import Path

root = Path(__file__).resolve().parent
parts = ["// Generated from pass.comp by compile.py.\n"]
for stage in ("edges", "weights", "blend"):
    for level in (("low", "medium", "high") if stage != "blend" else ("high",)):
        name = stage if stage == "blend" else f"{stage}_{level}"
        shader = subprocess.check_output(
            ["glslc", "-O", f"-D{stage.upper()}", f"-DSMAA_PRESET_{level.upper()}", "pass.comp", "-o", "-"],
            cwd=root,
        )
        words = [f"0x{word:08x}" for (word,) in struct.iter_unpack("<I", shader)]
        parts.append(f"static const uint32_t {name}[] = {{")
        parts.extend("    " + ", ".join(words[i:i + 8]) + "," for i in range(0, len(words), 8))
        parts.append("};")
for source, name in (("gtao.comp", "ambient_occlusion"), ("gtao_filter.comp", "ambient_filter")):
    shader = subprocess.check_output(["glslc", "-O", source, "-o", "-"], cwd=root)
    words = [f"0x{word:08x}" for (word,) in struct.iter_unpack("<I", shader)]
    parts.append(f"static const uint32_t {name}[] = {{")
    parts.extend("    " + ", ".join(words[i:i + 8]) + "," for i in range(0, len(words), 8))
    parts.append("};")
(root / "programs.h").write_text("\n".join(parts) + "\n", encoding="ascii", newline="\n")
