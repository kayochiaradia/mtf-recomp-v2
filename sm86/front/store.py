"""A folder of shaders by key: `<key>.ctl` (the 0xd8-byte control section), `<key>.code` (the code cut at the game's
padding) and, when the extraction found any, `<key>.c1` (the shader's own constants, bank 1).

Why: the runtime's dump (`--shader-dump`, build/shaders) and the static extraction (tools/shaders/extract.py,
build/shaders-static) write the same layout, so every tool reads both through this one class; a file whose bytes do
not hash to its name is refused, so a translation is never filed under another shader's key.
"""

from __future__ import annotations

from pathlib import Path

from .container import ContainerError, Shader, from_dump


class ShaderStore:
    def __init__(self, folder: Path | str) -> None:
        self.folder = Path(folder)

    def exists(self) -> bool:
        return self.folder.is_dir() and any(self.folder.glob("*.ctl"))

    def keys(self) -> list[str]:
        return sorted(p.stem for p in self.folder.glob("*.ctl"))

    def load(self, key: str) -> Shader:
        base = self.folder / key
        try:
            control = base.with_suffix(".ctl").read_bytes()
            code = base.with_suffix(".code").read_bytes()
        except OSError as e:
            raise ContainerError(f"{base}: {e.strerror or e}") from e
        c1_path = base.with_suffix(".c1")
        shader = from_dump(control, code, c1_path.read_bytes() if c1_path.is_file() else b"")
        if shader.key != key:
            raise ContainerError(f"{base}.ctl/.code hash to {shader.key[:16]}..., not to their name: written by "
                                 "another tool or damaged; dump or extract them again")
        return shader

    def save(self, shader: Shader) -> None:
        """Writes one shader (the extraction's output); the folder must be under build/."""
        self.folder.mkdir(parents=True, exist_ok=True)
        base = self.folder / shader.key
        base.with_suffix(".ctl").write_bytes(shader.control)
        base.with_suffix(".code").write_bytes(shader.code)
        if shader.c1:
            base.with_suffix(".c1").write_bytes(shader.c1)
