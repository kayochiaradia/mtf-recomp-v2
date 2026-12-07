"""NRO loader: header, segments, build id, memory image, and the MOD0 / dynamic part shared with recomp/nso.py.

Why: the real game is not in the ExeFS. `main` unpacks a 24.7 MiB NRO at run time and loads it through `nn::ro`
(notes/plano-1, section 1); a later phase captures that NRO as a file and the lifter translates it like an NSO. An NRO
differs from an NSO only in its container: the file is the image itself (no compression, segments at their memory
offsets), so after the header everything (MOD0, dynamic symbols, relocations, .eh_frame_hdr) is read by the same code.

NRO header (little endian), at the start of the text segment: u32 @0x0 (unused), u32 MOD0 offset @0x4, "NRO0" @0x10,
u32 version @0x14, u32 file size @0x18, u32 flags @0x1C, then text/ro/data as (u32 memory offset, u32 size) @0x20,
u32 bss size @0x38, module id (build id) 32 bytes @0x40. Written from the format as switchbrew documents it; no code
taken from elsewhere.

Usage: uv run python recomp/nro.py FILE...   prints the segments, build id and symbol counts.
"""

from __future__ import annotations

import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from nso import Nso, NsoError  # noqa: E402  (this folder first)

NRO_HEADER = 0x80


class Nro(Nso):
    """An NRO read whole, with the attributes of recomp/nso.py's Nso (build_id, text/rodata/data, bss_size, size,
    image, MOD0 fields, syms, relocs, init / fini). `kind` is "nro"."""

    kind = "nro"
    # The NRO's own header is the first 0x80 bytes of its .text (switchbrew "NRO": the 0x10-byte start block, then
    # the 0x70-byte NroHeader with "NRO0", the segment table and the build id). It is data: Module (recomp/module.py)
    # lifts .text from after it. On 1.1.1's NRO the build id's word at +0x48 decodes as no instruction the lifter knows
    # (phase 3's one unhandled word); excluding the header is what the format says, not a list of addresses.
    # doc: docs/dev/reference/layout.md#module-kinds
    header_size = NRO_HEADER

    # `verify` keeps Nso's signature: an NRO header carries no segment hashes to check (the NRR's hash of the whole
    # file is checked where the NRO is captured, a later phase).
    def __init__(self, raw: bytes, where: str = "NRO", *, verify: bool = True):
        if len(raw) < NRO_HEADER or raw[0x10:0x14] != b"NRO0":
            raise NsoError(f"{where} is not an NRO (magic {bytes(raw[0x10:0x14])!r} at 0x10)")
        self.where = where
        file_size = struct.unpack_from("<I", raw, 0x18)[0]
        if file_size > len(raw):
            raise NsoError(f"{where}: the header says {file_size} bytes, the file has {len(raw)} (cut short)")
        segs = [struct.unpack_from("<II", raw, 0x20 + 8 * i) for i in range(3)]
        for i, (off, size) in enumerate(segs):
            if off + size > file_size:
                raise NsoError(f"{where}: segment {i} ({off:#x}+{size:#x}) runs past the file")
            if off % 0x1000:
                raise NsoError(f"{where}: segment {i} starts at {off:#x}, not on a page")
        if not segs[0][0] < segs[1][0] < segs[2][0] or segs[0][0] + segs[0][1] > segs[1][0] \
                or segs[1][0] + segs[1][1] > segs[2][0]:
            raise NsoError(f"{where}: segments are not text < ro < data without overlap")
        self.bss_size = struct.unpack_from("<I", raw, 0x38)[0]
        self.build_id = raw[0x40:0x60].rstrip(b"\0").hex()
        (t_off, t_size), (r_off, r_size), (d_off, d_size) = segs
        self.text, self.rodata, self.data = (t_off, t_size), (r_off, r_size), (d_off, d_size)
        end = d_off + d_size + self.bss_size
        self.size = (end + 0xFFF) & ~0xFFF
        img = bytearray(self.size)
        img[: d_off + d_size] = raw[: d_off + d_size]
        self.image = img
        self._parse_mod0()


def main(argv: list[str] | None = None) -> int:
    args = sys.argv[1:] if argv is None else argv
    if not args:
        print(__doc__.split("\n\n")[0], file=sys.stderr)
        return 2
    for p in args:
        try:
            n = Nro(Path(p).read_bytes(), p)
        except (NsoError, OSError) as e:
            print(f"nro: {e}", file=sys.stderr)
            return 1
        print(f"== {p}  {n.kind}  build {n.build_id}  image {n.size:#x}")
        print(
            f"  text {n.text[0]:#x}+{n.text[1]:#x}  ro {n.rodata[0]:#x}+{n.rodata[1]:#x}  "
            f"data {n.data[0]:#x}+{n.data[1]:#x}  bss {n.bss_size:#x}  relocs {len(n.relocs)}"
        )
        print(f"  needed {n.needed}  syms {len(n.syms)}  imports {len(n.imports())}  exports {len(n.exports())}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
