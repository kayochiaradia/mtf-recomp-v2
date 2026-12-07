"""The one loader interface of a module file: an NSO or an NRO, opened by its magic, seen through the same attributes.

Why: the generator, the layout and the tools lift an NRO exactly like an NSO; only the container differs (recomp/nso.py
for the ExeFS modules, recomp/nro.py for the NRO `main` unpacks). Everything past this point uses Executable and never
asks which kind it holds, except recomp/layout.py, whose job is to place each kind (ExeFS slot or reserved NRO slot).

Usage: from executable import load; exe = load(path)
"""

from __future__ import annotations

from pathlib import Path
from typing import Protocol

from nro import Nro
from nso import Nso, NsoError


class Executable(Protocol):
    """What the generator and its analyses read of a module (recomp/nso.py documents each attribute)."""

    kind: str                     # 'nso' or 'nro'
    build_id: str
    text: tuple[int, int]         # (memory offset, size)
    header_size: int              # bytes at the start of .text that are the container's header (NRO 0x80, NSO 0)
    rodata: tuple[int, int]
    data: tuple[int, int]
    size: int                     # image size, page aligned
    image: bytearray
    eh_start: int                 # .eh_frame_hdr module offset (0: none)
    syms: list[tuple[str, int, int, int, int]]
    relocs: list[tuple[int, int, int, int]]
    init: int                     # DT_INIT module offset (0: none)
    fini: int


# doc: docs/dev/reference/layout.md#module-kinds
def load(path: Path) -> Executable:
    """An NSO ("NSO0" at 0) or an NRO ("NRO0" at 0x10); NsoError for anything else, naming what is needed."""
    raw = Path(path).read_bytes()
    if raw[:4] == b"NSO0":
        return Nso(raw, str(path))
    if raw[0x10:0x14] == b"NRO0":
        return Nro(raw, str(path))
    raise NsoError(f"{path} is neither an NSO nor an NRO: give a decrypted module (an ExeFS file or a captured NRO)")
