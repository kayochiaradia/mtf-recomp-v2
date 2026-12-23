"""Synthetic game files for the tests: tiny NSOs, an npdm, and a game folder / .nup built from them. No game content:
every byte here is made up (the build ids are the public identifiers of the supported builds, nothing more).

Also puts recomp/ and tools/prepare/ on sys.path, so a test can `import nup`, `import nso`, `import versions`.
"""

from __future__ import annotations

import hashlib
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
for sub in ("recomp", "tools/prepare"):
    if str(ROOT / sub) not in sys.path:
        sys.path.insert(0, str(ROOT / sub))

import versions  # noqa: E402

MAIN_ID = bytes.fromhex("104bce6874603701935eb76cb7d8b59e3ef14511")
SDK_ID = bytes.fromhex("32a9ac1480a6f0e9e2e8a813ae9cd73181897bb0")
TITLE = 0x0400D4201C6EA000
UPDATE_VERSION = 327680


def lz4_literals(data: bytes) -> bytes:
    """A valid LZ4 block holding only literals (the smallest encoder that exercises the length extension bytes)."""
    n = len(data)
    token = min(n, 15) << 4
    out = bytearray([token])
    if n >= 15:
        rest = n - 15
        while rest >= 255:
            out.append(255)
            rest -= 255
        out.append(rest)
    return bytes(out) + data


def module_text(*, mod0_at: int = 0x10, code: bytes = b"", code_at: int = 0x40) -> bytearray:
    """The text segment of the fake modules: MOD0 at mod0_at, a dynamic section, string table, 3 symbols and a
    DT_HASH. Symbols: "" (null), "foo" defined at code_at (an exported function: a seed of the generator), "bar"
    undefined. code (instruction words, little endian) is placed at code_at."""
    text = bytearray(0x1000)
    struct.pack_into("<I", text, 4, mod0_at)  # offset of MOD0
    text[mod0_at : mod0_at + 4] = b"MOD0"
    # dynamic, bss_start, bss_end, eh_start, eh_end, module_obj: relative to the MOD0 offset
    for i, target in enumerate((0x100, 0x3000, 0x3100, 0x800, 0x810, 0x900)):
        struct.pack_into("<i", text, mod0_at + 4 + i * 4, target - mod0_at)
    strtab = b"\0libx.nss\0foo\0bar\0"
    dyn = [(1, 1), (5, 0x200), (6, 0x300), (4, 0x400), (0, 0)]  # NEEDED "libx.nss", STRTAB, SYMTAB, HASH, NULL
    for i, (tag, val) in enumerate(dyn):
        struct.pack_into("<QQ", text, 0x100 + i * 16, tag, val)
    text[0x200 : 0x200 + len(strtab)] = strtab
    struct.pack_into("<IBBHQQ", text, 0x300 + 24, 10, 0x12, 0, 1, code_at, 8)  # foo: defined (shndx 1)
    struct.pack_into("<IBBHQQ", text, 0x300 + 48, 14, 0x12, 0, 0, 0, 0)  # bar: undefined (shndx 0)
    struct.pack_into("<II", text, 0x400, 1, 3)  # nbucket 1, nchain 3
    if code:
        if not (0x600 <= code_at and code_at + len(code) <= 0x800) and code_at != 0x40:
            raise ValueError("code goes at 0x40 (up to 0xc0 bytes) or inside [0x600, 0x800)")
        text[code_at : code_at + len(code)] = code
    return text


def words(*ws: int) -> bytes:
    """Instruction words as little-endian bytes."""
    return b"".join(struct.pack("<I", w) for w in ws)


def make_nso(build_id: bytes, *, compress: bool = False, hashes: bool = True, bad_hash: bool = False,
             code: bytes = b"", code_at: int = 0x40) -> bytes:
    """A small but complete NSO: text 0x1000 (module_text()), rodata and data of 0x10 bytes; bss 0x100."""
    text = module_text(code=code, code_at=code_at)
    rodata, data = bytes(range(16)), bytes(range(16, 32))
    segs = [bytes(text), rodata, data]
    stored = [lz4_literals(s) if compress else s for s in segs]
    head = bytearray(0x100)
    head[:4] = b"NSO0"
    flags = (0b111 if compress else 0) | (0b111000 if hashes else 0)
    struct.pack_into("<I", head, 0xC, flags)
    file_off, mem_off = 0x100, (0, 0x1000, 0x2000)
    for i, s in enumerate(segs):
        struct.pack_into("<III", head, 0x10 + i * 0x10, file_off, mem_off[i], len(s))
        struct.pack_into("<I", head, 0x60 + i * 4, len(stored[i]))
        file_off += len(stored[i])
        digest = hashlib.sha256(s).digest()
        head[0xA0 + i * 32 : 0xC0 + i * 32] = bytes(32) if bad_hash else digest
    struct.pack_into("<I", head, 0x3C, 0x100)  # bss size
    head[0x40 : 0x40 + len(build_id)] = build_id
    return bytes(head) + b"".join(stored)


def make_nro(build_id: bytes, *, code: bytes = b"", code_at: int = 0x600) -> bytes:
    """A small but complete NRO: the 0x80-byte header at the start of text (MOD0 after it, at 0x80), text 0x1000,
    rodata and data of 0x10 bytes on their own pages, bss 0x100."""
    text = module_text(mod0_at=0x80, code=code, code_at=code_at)
    text[0x10:0x14] = b"NRO0"
    size = 0x2000 + 0x10
    struct.pack_into("<III", text, 0x14, 0, size, 0)  # version, file size, flags
    struct.pack_into("<IIIIII", text, 0x20, 0, 0x1000, 0x1000, 0x10, 0x2000, 0x10)
    struct.pack_into("<I", text, 0x38, 0x100)  # bss size
    text[0x40 : 0x40 + len(build_id)] = build_id
    raw = bytearray(size)
    raw[:0x1000] = text
    raw[0x1000:0x1010] = bytes(range(16))
    raw[0x2000:0x2010] = bytes(range(16, 32))
    return bytes(raw)


def make_npdm(title_id: int = TITLE) -> bytes:
    npdm = bytearray(0x300)
    npdm[:4] = b"META"
    struct.pack_into("<II", npdm, 0x70, 0x100, 0x40)
    npdm[0x100:0x104] = b"ACI0"
    struct.pack_into("<Q", npdm, 0x110, title_id)
    return bytes(npdm)


# A one-build table used by the tests that cannot afford an 8 GB archive: the real build ids, a small `42`.
TEST_ARCHIVE_SIZE = 5000
TEST_VERSION = versions.Version(
    "1.1.1", UPDATE_VERSION, "0400D4201C6EA000", MAIN_ID.hex(), SDK_ID.hex(), TEST_ARCHIVE_SIZE,
    versions.VERSIONS[0].nro_build_id,
)


def write_exefs(d: Path, *, main_id: bytes = MAIN_ID, sdk_id: bytes = SDK_ID, title_id: int = TITLE) -> None:
    d.mkdir(parents=True, exist_ok=True)
    (d / "main").write_bytes(make_nso(main_id, compress=True))
    (d / "sdk").write_bytes(make_nso(sdk_id))
    (d / "rtld").write_bytes(make_nso(bytes(range(20))))
    (d / "main.npdm").write_bytes(make_npdm(title_id))


def write_romfs(d: Path, *, archive: bytes | None = None, nrr: bool = True) -> None:
    d.mkdir(parents=True, exist_ok=True)
    if archive is None:
        archive = bytes((i * 7) % 251 for i in range(TEST_ARCHIVE_SIZE))
    (d / "42").write_bytes(archive)
    if nrr:
        (d / ".nrr").mkdir(exist_ok=True)
        (d / ".nrr" / "nrr.nrr").write_bytes(b"NRR0" + bytes(60))


def write_game(d: Path, *, exefs_kw: dict | None = None, **romfs_kw) -> Path:
    write_exefs(d / "exefs", **(exefs_kw or {}))
    write_romfs(d / "romfs", **romfs_kw)
    return d
