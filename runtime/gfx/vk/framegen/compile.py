"""Build frame generation's compute shaders into programs.h, so that players need no shader compiler.

Why: the runtime embeds its own SPIR-V. Run `python runtime/gfx/vk/framegen/compile.py` after an edit of a shader, with
glslc from the Vulkan SDK on PATH.
"""
import struct
import subprocess
from pathlib import Path

root = Path(__file__).resolve().parent
parts = ["// Generated from the .comp files by compile.py.\n"]
for name in ("fg_luma", "fg_flow", "fg_median", "fg_synth"):
    shader = subprocess.check_output(["glslc", "-O", f"{name}.comp", "-o", "-"], cwd=root)
    words = [f"0x{word:08x}" for (word,) in struct.iter_unpack("<I", shader)]
    parts.append(f"static const uint32_t {name}[] = {{")
    parts.extend("    " + ", ".join(words[i:i + 8]) + "," for i in range(0, len(words), 8))
    parts.append("};")
(root / "programs.h").write_text("\n".join(parts) + "\n", encoding="ascii", newline="\n")
