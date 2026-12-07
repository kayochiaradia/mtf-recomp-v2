"""NSO loader: header, segments (lz4), build id, memory image, MOD0 and the dynamic symbol table.

Why: every module of the game (`main`, `sdk`, later the NRO that `main` unpacks) is an NSO in the ExeFS; the build id
in its header names the exact build (recomp/versions.py), and the lifter works on the image built here. Adapted from
mkw-recomp recomp/nso.py (MIT, commit 6de36c19aea8e8818a0b20ae403e7e72a40a162a; itself adapted from LAS Recomp
tools/nso.py @ da35b83, MIT, Copyright (c) 2026 Peiikai; see THIRD_PARTY_NOTICES.md). Changes: no third-party lz4
(a pure Python block decoder here, so setup needs no extra package), explicit errors instead of asserts, the segment
SHA-256 check of the header, and a header-only entry point for detection.

NSO header (little endian): "NSO0", u32 version, u32 reserved, u32 flags @0x0C (bit i: segment i is lz4; bit 3+i:
the header holds the segment's SHA-256 to check), then text/rodata/data segment headers @0x10 (u32 file offset,
u32 memory offset, u32 decompressed size, 4 more bytes: module name size / bss size @0x3C), build id 32 bytes @0x40,
compressed sizes u32 x3 @0x60, segment hashes 3 x 32 bytes @0xA0.

Usage: uv run python recomp/nso.py FILE...   prints the segments, build id and symbol counts.
"""

from __future__ import annotations

import hashlib
import struct
import sys
from pathlib import Path

HEADER_SIZE = 0x100
DT_NULL, DT_NEEDED, DT_PLTRELSZ, DT_HASH, DT_STRTAB, DT_SYMTAB, DT_RELA, DT_RELASZ = 0, 1, 2, 4, 5, 6, 7, 8
DT_INIT, DT_FINI, DT_JMPREL = 12, 13, 23
DT_RELRSZ, DT_RELR, DT_GNU_HASH = 0x23, 0x24, 0x6FFFFEF5
R_AARCH64_ABS64, R_AARCH64_GLOB_DAT, R_AARCH64_JUMP_SLOT, R_AARCH64_RELATIVE = 257, 1025, 1026, 1027


class NsoError(ValueError):
    """The bytes are not a readable NSO (wrong magic, cut short, a segment that does not decompress...)."""


def build_id_of(head: bytes, where: str = "exefs/main") -> str:
    """The build id of an NSO as hex, from its first 0x60 bytes (a file's or a package entry's). The header holds 32
    bytes; trailing zeros are dropped (the real ones are 20 bytes)."""
    if len(head) < 0x60 or head[:4] != b"NSO0":
        raise NsoError(f"{where} is not an NSO: decrypted exefs needed")
    return head[0x40:0x60].rstrip(b"\0").hex()


def lz4_block_decompress(src: bytes | memoryview, size: int) -> bytes:
    """Decompress one raw LZ4 block (no frame header) whose decoded size is `size`."""
    out = bytearray()
    i, n = 0, len(src)
    try:
        while i < n:
            token = src[i]
            i += 1
            lit = token >> 4
            if lit == 15:
                while True:
                    b = src[i]
                    i += 1
                    lit += b
                    if b != 255:
                        break
            out += src[i : i + lit]
            i += lit
            if i >= n:  # the last sequence has literals only
                break
            offset = src[i] | src[i + 1] << 8
            i += 2
            length = token & 15
            if length == 15:
                while True:
                    b = src[i]
                    i += 1
                    length += b
                    if b != 255:
                        break
            length += 4
            if offset == 0 or offset > len(out):
                raise NsoError("lz4 block: match offset points before the start")
            start = len(out) - offset
            if offset >= length:
                out += out[start : start + length]
            else:  # overlapping copy repeats the last `offset` bytes
                chunk = out[start:]
                out += (chunk * (length // offset + 1))[:length]
    except IndexError:
        raise NsoError("lz4 block is cut short") from None
    if len(out) != size:
        raise NsoError(f"lz4 block decoded to {len(out)} bytes, the header says {size}")
    return bytes(out)


class Nso:
    """An NSO read whole. Attributes: build_id (hex, trailing zero bytes dropped), text/rodata/data as (memory offset,
    size), bss_size,
    size (image size, page aligned), image (bytearray), and after MOD0: dynamic, bss_start, bss_end, eh_start, eh_end,
    module_obj, needed (library names), syms [(name, info, shndx, value, size)], relocs [(offset, type, symbol index,
    addend)] (RELA, JMPREL and the packed DT_RELR, whose addend is the word in place), init / fini (DT_INIT / DT_FINI
    module offsets, 0 when absent). `kind` is "nso" (recomp/nro.py's Nro shares the MOD0 part and says "nro")."""

    kind = "nso"
    # Bytes at the start of .text that belong to the container, not to the code: none for an NSO (its header sits in
    # the file, before the compressed segments). recomp/nro.py's Nro has 0x80 there. Module (recomp/module.py) starts
    # the code after them, so the generator never lifts a header word as an instruction.
    # doc: docs/dev/reference/layout.md#module-kinds
    header_size = 0

    def __init__(self, raw: bytes, where: str = "NSO", *, verify: bool = True):
        if len(raw) < HEADER_SIZE or raw[:4] != b"NSO0":
            raise NsoError(f"{where} is not an NSO (magic {bytes(raw[:4])!r}): decrypted exefs needed")
        self.where = where
        flags = struct.unpack_from("<I", raw, 0xC)[0]
        self.build_id = raw[0x40:0x60].rstrip(b"\0").hex()
        segs = []
        for i in range(3):
            file_off, mem_off, dec_size = struct.unpack_from("<III", raw, 0x10 + i * 0x10)
            comp_size = struct.unpack_from("<I", raw, 0x60 + i * 4)[0]
            if file_off + comp_size > len(raw):
                raise NsoError(f"{where}: segment {i} runs past the end of the file (cut short)")
            data = raw[file_off : file_off + comp_size]
            if flags & (1 << i):
                data = lz4_block_decompress(data, dec_size)
            elif len(data) != dec_size:
                raise NsoError(f"{where}: segment {i} is stored with {len(data)} bytes, the header says {dec_size}")
            if verify and flags & (1 << (3 + i)):
                want = raw[0xA0 + i * 32 : 0xC0 + i * 32]
                if hashlib.sha256(data).digest() != want:
                    raise NsoError(f"{where}: segment {i} does not match the hash in the header (damaged file)")
            segs.append((mem_off, data))
        self.bss_size = struct.unpack_from("<I", raw, 0x3C)[0]
        self.text = (segs[0][0], len(segs[0][1]))
        self.rodata = (segs[1][0], len(segs[1][1]))
        self.data = (segs[2][0], len(segs[2][1]))
        end = segs[2][0] + len(segs[2][1]) + self.bss_size
        self.size = (end + 0xFFF) & ~0xFFF
        img = bytearray(self.size)
        for off, d in segs:
            img[off : off + len(d)] = d
        self.image = img
        self._parse_mod0()

    @classmethod
    def from_file(cls, path: Path, **kw) -> Nso:
        return cls(Path(path).read_bytes(), str(path), **kw)

    def u32(self, off: int) -> int:
        return struct.unpack_from("<I", self.image, off)[0]

    def u64(self, off: int) -> int:
        return struct.unpack_from("<Q", self.image, off)[0]

    def _parse_mod0(self) -> None:
        mod0 = self.u32(4)
        if mod0 + 0x1C > self.size or self.image[mod0 : mod0 + 4] != b"MOD0":
            raise NsoError(f"{self.where}: no MOD0 header at {mod0:#x}")

        def rel(i: int) -> int:
            return mod0 + struct.unpack_from("<i", self.image, mod0 + 4 + i * 4)[0]

        self.dynamic, self.bss_start, self.bss_end = rel(0), rel(1), rel(2)
        self.eh_start, self.eh_end, self.module_obj = rel(3), rel(4), rel(5)
        dyn: dict[int, int] = {}
        needed = []
        off = self.dynamic
        while off + 16 <= self.size:
            tag, val = self.u64(off), self.u64(off + 8)
            off += 16
            if tag == DT_NULL:
                break
            if tag == DT_NEEDED:
                needed.append(val)
            dyn.setdefault(tag, val)
        self.dyn = dyn
        strtab = dyn.get(DT_STRTAB, 0)
        self.needed = [self.cstr(strtab + n) for n in needed]
        self.syms: list[tuple[str, int, int, int, int]] = []
        nsyms = self.symbol_count()
        if nsyms and DT_SYMTAB in dyn and strtab:
            st = dyn[DT_SYMTAB]
            if st + nsyms * 24 > self.size:
                raise NsoError(f"{self.where}: dynamic symbol table runs past the image")
            for i in range(nsyms):
                o = st + i * 24
                name, info, _other, shndx = struct.unpack_from("<IBBH", self.image, o)
                value, size = struct.unpack_from("<QQ", self.image, o + 8)
                self.syms.append((self.cstr(strtab + name), info, shndx, value, size))
        self.init, self.fini = dyn.get(DT_INIT, 0), dyn.get(DT_FINI, 0)
        self._parse_relocs()

    def _parse_relocs(self) -> None:
        """RELA and JMPREL tables (24-byte entries), then DT_RELR: packed RELATIVE relocations whose addend is the word
        in place. An even RELR entry is an address (relocate it, continue after it); an odd entry is a bitmap of the
        next 63 words. Adapted from mkw-recomp recomp/nso.py (same commit as above); bounds are checked here."""
        dyn = self.dyn
        self.relocs: list[tuple[int, int, int, int]] = []
        for base_tag, size_tag in ((DT_RELA, DT_RELASZ), (DT_JMPREL, DT_PLTRELSZ)):
            if base_tag not in dyn:
                continue
            b, n = dyn[base_tag], dyn.get(size_tag, 0) // 24
            if b + n * 24 > self.size:
                raise NsoError(f"{self.where}: relocation table at {b:#x} runs past the image")
            for i in range(n):
                r_off, r_info, r_add = struct.unpack_from("<QQq", self.image, b + i * 24)
                self.relocs.append((r_off, r_info & 0xFFFFFFFF, r_info >> 32, r_add))
        if DT_RELR in dyn:
            start, count = dyn[DT_RELR], dyn.get(DT_RELRSZ, 0) // 8
            if start + count * 8 > self.size:
                raise NsoError(f"{self.where}: DT_RELR table at {start:#x} runs past the image")
            where = 0
            for i in range(count):
                e = self.u64(start + i * 8)
                if e & 1 == 0:
                    if e + 8 > self.size:
                        raise NsoError(f"{self.where}: DT_RELR entry {e:#x} is outside the image")
                    self.relocs.append((e, R_AARCH64_RELATIVE, 0, self.u64(e)))
                    where = e + 8
                    continue
                for k in range(63):
                    if e >> (k + 1) & 1:
                        a = where + k * 8
                        if a + 8 > self.size:
                            raise NsoError(f"{self.where}: DT_RELR bitmap word {a:#x} is outside the image")
                        self.relocs.append((a, R_AARCH64_RELATIVE, 0, self.u64(a)))
                where += 63 * 8

    def symbol_count(self) -> int:
        """Number of .dynsym entries: DT_HASH nchain, else one past the last symbol a DT_GNU_HASH chain reaches."""
        dyn = self.dyn
        if DT_HASH in dyn:
            return self.u32(dyn[DT_HASH] + 4)
        if DT_GNU_HASH not in dyn:
            return 0
        h = dyn[DT_GNU_HASH]
        nbuckets, symoffset, bloom_size = self.u32(h), self.u32(h + 4), self.u32(h + 8)
        buckets = h + 16 + bloom_size * 8
        last = max([self.u32(buckets + 4 * i) for i in range(nbuckets)] + [0])
        if last < symoffset:
            return symoffset
        chains = buckets + 4 * nbuckets
        while not self.u32(chains + 4 * (last - symoffset)) & 1:
            last += 1
        return last + 1

    def cstr(self, off: int) -> str:
        end = self.image.index(b"\0", off)
        return self.image[off:end].decode("utf-8", "replace")

    def imports(self):
        return [s for s in self.syms if s[0] and s[2] == 0]

    def exports(self):
        return [s for s in self.syms if s[0] and s[2] != 0]


def main(argv: list[str] | None = None) -> int:
    args = sys.argv[1:] if argv is None else argv
    if not args:
        print(__doc__.split("\n\n")[0], file=sys.stderr)
        return 2
    for p in args:
        try:
            n = Nso.from_file(Path(p))
        except (NsoError, OSError) as e:
            print(f"nso: {e}", file=sys.stderr)
            return 1
        print(f"== {p}  build {n.build_id}  image {n.size:#x}")
        print(
            f"  text {n.text[0]:#x}+{n.text[1]:#x}  ro {n.rodata[0]:#x}+{n.rodata[1]:#x}  "
            f"data {n.data[0]:#x}+{n.data[1]:#x}  bss {n.bss_size:#x}"
        )
        print(f"  needed {n.needed}  syms {len(n.syms)}  imports {len(n.imports())}  exports {len(n.exports())}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
