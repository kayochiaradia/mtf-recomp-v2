"""Keep graphics programs from BNSH and vertex input types from FSHA for Vulkan library preparation.

The player already owns the stage combinations. A flat set of shader hashes loses them, and a product of all
vertex and fragment stages would pair unrelated interfaces. Compute needs only the pack index. The side file
contains no driver handles and stays with the player's translations. Usage: tools/shaders/extract.py creates it,
tools/shaders/translate_all.py publishes it beside shaders.pack.
doc: docs/dev/reference/vk-pipelines.md#programs-from-the-game
"""

from __future__ import annotations

import hashlib
import os
import shutil
import struct
from pathlib import Path

NAME = "programs.bin"
HEADER = struct.Struct("<8sII32s")
MAGIC = b"MTFPROG\0"
VERSION = 1
ENTRY = struct.Struct("<160sI")
LIMIT = 131072
# Role bits name a pass, never a shader hash. Some programs have two names. A blur shared
# with bloom needs the source image of this draw to distinguish the two jobs.
ROLES = {b"primitive_pseudo_occlusion": 1, b"primitive_pseudo_occlusion_stadium": 1,
         b"pfx_ssao": 2, b"pfx_ssaomask": 2, b"pfx_ssao_composite": 4, b"pfx_ssao_blur": 8,
         b"primitive_wideao_blur_1": 16, b"primitive_wideao_blur_2": 16}  # fmt: skip


def program_flags(blob: bytes) -> dict[int, int]:
    """FSHA 8 shader models map semantic names to locations. Bone indices are unsigned, weights are floats.
    A raw BNSH has no such dictionary. Validate every pointer before trusting it as an offset in this archive.
    """
    if blob[:8] != b"FSHA    " or blob[8:12] != b"\x00\x00\x08\x00":
        return {}

    def value(at: int, size: int) -> int:
        if at + size > len(blob):
            raise ValueError(f"FSHA offset {at:#x} is outside its {len(blob):#x} bytes")
        return int.from_bytes(blob[at:at + size], "little")

    def name(offset: int) -> bytes:
        if not offset:
            return b""
        length = value(offset, 2)
        if offset + 2 + length > len(blob):
            raise ValueError(f"FSHA string at {offset:#x} extends outside the archive")
        return bytes(blob[offset + 2:offset + 2 + length])

    masks = {}
    table = value(0x48, 8)
    for i in range(value(0x78, 2)):
        model = table + 0x100 * i
        base = value(model + 0xA8, 8)
        if blob[base:base + 8] != b"BNSH\0\0\0\0":
            raise ValueError(f"FSHA model {i} has no BNSH at {base:#x}")
        locations, names = value(model + 0x28, 8), value(model + 0x30, 8)
        count = value(model + 0xEC, 1)
        if count and value(names + 4, 4) != count:
            raise ValueError(f"FSHA model {i} has an inconsistent vertex input dictionary")
        mask = ROLES.get(name(value(model, 8)), 0) << 16
        for j in range(count):
            offset = value(names + 32 + j * 16, 8)
            if name(offset) in (b"_i0", b"_i1"):
                loc = value(locations + 2 * j + 1, 1)
                if loc >= 16:
                    raise ValueError(f"FSHA model {i} has an invalid vertex input location {loc}")
                mask |= 1 << loc
        masks[base] = masks.get(base, 0) | mask
    return masks


def write(folder: Path, rows: dict[bytes, int]) -> None:
    """One sorted row per distinct program. Only locations read by its vertex stage count at load time."""
    if len(rows) > LIMIT:
        raise ValueError(f"{len(rows)} graphics programs exceed the reader's limit of {LIMIT}")
    h = hashlib.sha256()
    temp = folder / (NAME + ".tmp")
    with temp.open("wb") as stream:
        stream.write(bytes(HEADER.size))
        for key, mask in sorted(rows.items()):
            if len(key) != 160 or not any(key[:32]) or not 0 <= mask < 1 << 21:
                raise ValueError("invalid graphics program or vertex input mask")
            data = ENTRY.pack(key, mask)
            h.update(data)
            stream.write(data)
        stream.seek(0)
        stream.write(HEADER.pack(MAGIC, VERSION, len(rows), h.digest()))
    os.replace(temp, folder / NAME)


def publish(source: Path, target: Path) -> None:
    """Publish the stage combinations atomically. A loose capture may have no program index."""
    index = source / NAME
    if index.is_file():
        temp = target / (NAME + ".tmp")
        shutil.copyfile(index, temp)
        os.replace(temp, target / NAME)
