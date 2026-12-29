"""Build the passes around the neural rendering model so players need no shader compiler.
Run python runtime/gfx/vk/neural/compile.py with glslc from the Vulkan SDK on PATH.
"""
import struct
import subprocess
from pathlib import Path

root = Path(__file__).resolve().parent
parts = ["// Generated from neural.comp by compile.py."]
for define, name in (("PREPARE", "neural_prepare"), ("COMPOSE", "neural_compose")):
    shader = subprocess.check_output(["glslc", "-O", "--target-env=vulkan1.3", f"-D{define}", "neural.comp", "-o", "-"],
                                     cwd=root)
    words = [f"0x{word:08x}" for (word,) in struct.iter_unpack("<I", shader)]
    parts.append(f"static const uint32_t {name}[] = {{")
    parts.extend("    " + ", ".join(words[i:i + 8]) + "," for i in range(0, len(words), 8))
    parts.append("};")
(root / "programs.h").write_text("\n".join(parts) + "\n", encoding="ascii", newline="\n")
