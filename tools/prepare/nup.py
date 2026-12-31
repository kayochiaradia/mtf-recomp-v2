"""Read and write a Switch 2 .nup package: the dump format that packs a title's exefs/ and romfs/ into one file.

Why: the player's decrypted dump comes as one .nup (base game and update together). Setup reads the ExeFS out of it
and the RomFS in place. Adapted from mkw-recomp tools/prepare/nup.py (MIT, commit
6de36c19aea8e8818a0b20ae403e7e72a40a162a, see THIRD_PARTY_NOTICES.md); the layout comes from its
runtime/sdk/fs/nup.c, which documents it (little endian, no public spec):
  0x00  "NUP\\x01"; u32 @0x08 = offset of the table of contents (TOC); 32 bytes @0x18 not read here
  TOC   "TOC\\x01", u32 title count, u64 dir count, u64 file count, u64 name-pool offset (from the TOC), u64 pool size
  TOC+0x30: titles, 0x40 bytes each: u64 title id, u32 root dir, u32 exefs dir, u32 romfs dir, u32 version
  then dirs (24 bytes): u32 name offset, u32 name length, u32 first child, u32 child count
  then files (80 bytes): u32 name offset, u32 name length, u64 size, u64 absolute offset, u64 stored size,
                         32-byte hash, u8 codec @0x40 (0 raw, 1 one zstd frame)
  then a u32 child list: an index below the dir count is a dir, else a file (index - dir count)

Titles (measured 06/12/2026 on Mario Tennis Fever 1.1.1's package): a package with the base game and its update holds
TWO titles with the SAME title id and different versions (0 and 327680); mkw-recomp's reader (where a title id of the
base and of the update differ in the low 12 bits) also accepts that, because it compares ids with the low 12 bits
masked. A DLC's id is higher and is left out. As on the console, the update's ExeFS replaces the base game's whole
(an update's modules are other builds) and the RomFS is layered: a path comes from the newest title that has it.

Usage: uv run python tools/prepare/nup.py list GAME.nup
       uv run python tools/prepare/nup.py extract GAME.nup DIR [--part exefs|romfs] [--no-verify]
       uv run python tools/prepare/nup.py pack SRC GAME.nup --title 0400D4201C6EA000 [--version 0]
           [--update SRC2 --update-version N]    (SRC/exefs and SRC/romfs; --update adds a second title)
As a module: Nup(path).files("exefs") -> {path: Entry}, .read(entry) -> bytes, .extract("exefs", dir, progress).
Needs Python 3.14 (`compression.zstd`) only for entries stored as zstd; raw ones work without it.
"""

from __future__ import annotations

import argparse
import hashlib
import struct
import sys
from collections.abc import Callable
from dataclasses import dataclass
from pathlib import Path

MAGIC = b"NUP\x01"
TOC_MAGIC = b"TOC\x01"
CHUNK = 8 << 20
TOC_MAX = 256 << 20  # a table is read whole; the real one is a few hundred bytes to ~24 MiB
MAX_DEPTH = 64
Progress = Callable[[int, int], None]


class NupError(ValueError):
    """The package is not a readable .nup (wrong magic, cut short, a table that points outside itself...)."""


def _zstd():
    """compression.zstd with the long-window option the frames may need (zstd --long); Python 3.14+."""
    try:
        from compression import zstd
    except ImportError:
        raise NupError(
            "this package stores files compressed with zstd, which needs Python 3.14 or newer (`compression.zstd`); "
            "run the tool with `uv run`, which picks it"
        ) from None
    return zstd, {zstd.DecompressionParameter.window_log_max: 31}


@dataclass(frozen=True)
class Entry:
    path: str  # under the part, '/'-separated
    offset: int  # of the stored bytes, in the package
    size: int  # once decoded
    stored: int  # bytes in the package
    zstd: bool
    hash: bytes  # 32 bytes from the table (all zero when the writer left it blank)


@dataclass(frozen=True)
class Title:
    id: int
    version: int
    exefs_dir: int
    romfs_dir: int


# doc: docs/dev/reference/setup-steps.md#names-in-a-package
def name_problem(name: str) -> str:
    """Why one component of a path from the table cannot be used, or "". The names become files on the PC and lines of
    romfs/map.tsv, and the table's writer chose them: a `..`, a drive or a separator would write elsewhere, a tab or a
    line end would add a line to the map. Windows drops a dot or a space at the end, so `.. ` is `..` there."""
    if not name:
        return "is empty"
    if name[-1] in ". ":
        return "ends in a dot or a space"
    if any(c in '/\\:' or ord(c) < 0x20 or ord(c) == 0x7F for c in name):
        return "holds a separator or a control character"
    return ""


def is_nup(path: Path) -> bool:
    try:
        with open(path, "rb") as f:
            return f.read(4) == MAGIC
    except OSError:
        return False


def game_titles(titles: list[Title]) -> list[Title]:
    """The game's titles, oldest version first. The base game and its update differ only in the low 12 bits of the id
    (0x800 on the console) or not at all (Mario Tennis Fever's package); a DLC's id is higher, so the lowest id names
    the game and DLC is not layered into its RomFS."""
    game = min(t.id for t in titles) & ~0xFFF
    return sorted((t for t in titles if t.id & ~0xFFF == game), key=lambda t: t.version)


class Nup:
    def __init__(self, path: Path):
        self.path = Path(path)
        with open(self.path, "rb") as f:
            self.file_size = f.seek(0, 2)
            f.seek(0)
            head = f.read(12)
            if head[:4] != MAGIC:
                raise NupError(f"{path}: not a NUP package (magic {head[:4]!r})")
            if len(head) < 12:
                raise NupError(f"{path}: NUP header is cut short")
            toc = struct.unpack_from("<I", head, 8)[0]
            f.seek(toc)
            th = f.read(0x30)
            if len(th) < 0x30 or th[:4] != TOC_MAGIC:
                raise NupError(f"{path}: no table of contents at {toc:#x} (file cut short or damaged)")
            nt = struct.unpack_from("<I", th, 4)[0]
            self._nd, nf, pool, pool_size = struct.unpack_from("<QQQQ", th, 8)
            total = pool + pool_size
            if not 0 < nt < 64 or total > TOC_MAX or toc + total > self.file_size:
                raise NupError(f"{path}: table of contents is cut short or damaged ({nt} titles, {total} bytes)")
            f.seek(toc)
            self._t = f.read(total)
            if len(self._t) < total:
                raise NupError(f"{path}: table of contents is cut short")
        self._pool, self._pool_size = pool, pool_size
        self._dirs = 0x30 + nt * 0x40
        self._files = self._dirs + self._nd * 24
        self._children = self._files + nf * 80
        self._nf = nf
        if self._children > pool:
            raise NupError(f"{path}: table of contents is inconsistent (counts exceed the table)")
        recs = [struct.unpack_from("<QIIII", self._t, 0x30 + i * 0x40) for i in range(nt)]
        all_titles = [Title(r[0], r[4], r[2], r[3]) for r in recs]
        self.all_titles = all_titles
        self.titles = game_titles(all_titles)  # oldest first
        self._parts: dict[str, dict[str, Entry]] = {}

    @property
    def title_id(self) -> str:
        """The game's title id as 16 hex digits."""
        return f"{self.titles[-1].id:016X}"

    @property
    def version(self) -> int:
        """The newest title's version (the update's, when the package holds one)."""
        return self.titles[-1].version

    def _name(self, rec: int) -> str:
        off, n = struct.unpack_from("<II", self._t, rec)
        if off + n > self._pool_size:
            raise NupError(f"{self.path}: a name points outside the name pool")
        try:
            name = self._t[self._pool + off : self._pool + off + n].decode("utf-8")
        except UnicodeDecodeError as e:
            raise NupError(f"{self.path}: a name in the table is not UTF-8") from e
        if why := name_problem(name):
            raise NupError(f"{self.path}: the name {name!r} in the table {why} (not a copy made by a console)")
        return name

    def _walk(self, top: int) -> dict[str, Entry]:
        """Files under one title's part dir; none when the title has no such part (dir index past the table)."""
        out: dict[str, Entry] = {}
        stack = [(top, "", 0)] if top < self._nd else []
        child_room = (self._pool - self._children) // 4
        while stack:
            d, prefix, depth = stack.pop()
            if depth > MAX_DEPTH:
                raise NupError(f"{self.path}: directories nested deeper than {MAX_DEPTH}")
            first, count = struct.unpack_from("<2I", self._t, self._dirs + d * 24 + 8)
            if first + count > child_room:
                raise NupError(f"{self.path}: a directory's child list is outside the table")
            for k in range(first, first + count):
                c = struct.unpack_from("<I", self._t, self._children + k * 4)[0]
                if c < self._nd:
                    stack.append((c, prefix + self._name(self._dirs + c * 24) + "/", depth + 1))
                    continue
                if c - self._nd >= self._nf:
                    raise NupError(f"{self.path}: a file index is outside the table")
                rec = self._files + (c - self._nd) * 80
                size, off, stored = struct.unpack_from("<QQQ", self._t, rec + 8)
                name = prefix + self._name(rec)
                codec = self._t[rec + 0x40]
                if codec > 1:
                    raise NupError(f"{self.path}: unknown codec {codec} for {name}")
                if off + stored > self.file_size:
                    raise NupError(
                        f"{self.path}: {name} ends at {off + stored} but the package has {self.file_size} bytes "
                        "(the file is truncated: copy it again)"
                    )
                out[name] = Entry(name, off, size, stored, codec == 1, bytes(self._t[rec + 0x20 : rec + 0x40]))
        return out

    def files(self, part: str, *, title: Title | None = None) -> dict[str, Entry]:
        """{path under the part: Entry} of "exefs" or "romfs", sorted by path. With `title`, only that title's own
        files (no layering). Layering: the ExeFS is the newest title's that has one, whole; the RomFS is every title's
        from the oldest, newer ones replacing paths (this is how the console applies an update)."""
        if part not in ("exefs", "romfs"):
            raise ValueError(f"part must be exefs or romfs, not {part!r}")
        if title is not None:
            return dict(sorted(self._walk(title.exefs_dir if part == "exefs" else title.romfs_dir).items()))
        if part not in self._parts:
            out: dict[str, Entry] = {}
            if part == "exefs":
                for t in reversed(self.titles):  # the update's ExeFS over the base game's
                    if out := self._walk(t.exefs_dir):
                        break
            else:
                for t in self.titles:
                    out.update(self._walk(t.romfs_dir))
            self._parts[part] = dict(sorted(out.items()))
        return self._parts[part]

    def read(self, e: Entry) -> bytes:
        with open(self.path, "rb") as f:
            f.seek(e.offset)
            data = f.read(e.stored)
        if len(data) != e.stored:
            raise NupError(f"{self.path}: short read at {e.offset:#x}")
        if e.zstd:
            zstd, opts = _zstd()
            data = zstd.decompress(data, options=opts)
        if len(data) != e.size:
            raise NupError(f"{self.path}: {e.path} has {len(data)} bytes, its table says {e.size}")
        return data

    def read_head(self, e: Entry, n: int) -> bytes:
        """The first n decoded bytes of e, without decoding the rest (a 14 MB module's header costs one chunk)."""
        out = bytearray()
        with open(self.path, "rb") as f:
            for block in self.chunks(f, e):
                out += block
                if len(out) >= n:
                    break
        return bytes(out[:n])

    def zstd_blocks(self, e: Entry) -> dict[str, int] | None:
        """Block census of an entry stored as ONE zstd frame, by walking the 3-byte block headers (a seek per block,
        no decoding: 1.9 s for the real 8 GB archive). Returns counts and stored bytes of raw/rle/compressed blocks, or
        None when the entry is raw or not a single plain frame. Why: raw blocks are stored as they are, so a frame that
        is mostly raw blocks can be read at an offset where it is raw (see the plan's in-place strategy)."""
        if not e.zstd:
            return None
        with open(self.path, "rb") as f:
            f.seek(e.offset)
            head = f.read(14)
            if head[:4] != b"\x28\xb5\x2f\xfd":
                return None
            fhd = head[4]
            single, dict_id, fcs = (fhd >> 5) & 1, fhd & 3, fhd >> 6
            pos = 5 + (0 if single else 1) + (0, 1, 2, 4)[dict_id] + ((1 if single else 0), 2, 4, 8)[fcs]
            at, end = e.offset + pos, e.offset + e.stored
            out = {"raw_blocks": 0, "rle_blocks": 0, "compressed_blocks": 0, "raw_bytes": 0, "compressed_bytes": 0}
            last = False
            while not last:
                f.seek(at)
                b = f.read(3)
                if len(b) < 3:
                    return None
                v = b[0] | b[1] << 8 | b[2] << 16
                last, kind, size = v & 1, (v >> 1) & 3, v >> 3
                if kind == 0:
                    out["raw_blocks"] += 1
                    out["raw_bytes"] += size
                    at += 3 + size
                elif kind == 1:
                    out["rle_blocks"] += 1
                    out["raw_bytes"] += size
                    at += 4
                elif kind == 2:
                    out["compressed_blocks"] += 1
                    out["compressed_bytes"] += size
                    at += 3 + size
                else:
                    return None
            if fhd & 4:  # content checksum follows the last block
                at += 4
            return out if at == end else None

    def chunks(self, f, e: Entry):
        """e's decoded bytes from the open package f, CHUNK stored bytes at a time."""
        f.seek(e.offset)
        left = e.stored
        dec = None
        if e.zstd:
            zstd, opts = _zstd()
            dec = zstd.ZstdDecompressor(options=opts)
        while left:
            buf = f.read(min(left, CHUNK))
            if not buf:
                raise NupError(f"{self.path}: short read in {e.path}")
            left -= len(buf)
            yield dec.decompress(buf) if dec else buf

    def extract(
        self,
        part: str,
        dst: Path,
        progress: Progress | None = None,
        prefix: str = "",
        *,
        verify: bool = True,
    ) -> int:
        """The part's files (those under prefix) into dst, each written to NAME.part and renamed when whole.
        Checks the size, and the table's hash when the entry has one (see `hash_matches`). progress(done, total) counts
        bytes. Returns the bytes written."""
        files = [e for e in self.files(part).values() if e.path.startswith(prefix)]
        if part == "exefs" and (deep := next((e.path for e in files if "/" in e.path), None)):
            raise NupError(f"{self.path}: {deep} is in a folder: an ExeFS has none")
        total = sum(e.size for e in files)
        done = 0
        with open(self.path, "rb") as f:
            for e in files:
                out = Path(dst, e.path)
                out.parent.mkdir(parents=True, exist_ok=True)
                tmp = out.with_name(out.name + ".part")
                h = hashlib.sha256()
                with open(tmp, "wb") as o:
                    for block in self.chunks(f, e):
                        o.write(block)
                        h.update(block)
                        done += len(block)
                        if progress:
                            progress(done, total)
                if tmp.stat().st_size != e.size:
                    raise NupError(f"{self.path}: {e.path} has {tmp.stat().st_size} bytes, its table says {e.size}")
                if verify and e.hash != bytes(32) and not hash_matches(e, h.digest()):
                    tmp.unlink()
                    raise NupError(f"{self.path}: {e.path} does not match the hash in the package (damaged copy)")
                tmp.replace(out)
        return done


def hash_matches(e: Entry, sha256_of_decoded: bytes) -> bool:
    """Whether the decoded bytes' SHA-256 is the entry's table hash. (Which bytes the console's tool hashes was
    measured on the real package; see the module notes.)"""
    return sha256_of_decoded == e.hash


def pack(
    src: Path,
    dst: Path,
    title_id: int,
    version: int,
    progress: Progress | None = None,
    *,
    update: tuple[Path, int] | None = None,
    compress: set[str] | None = None,
) -> None:
    """src/exefs and src/romfs into dst, laid out like a dumped package: a 0x80-byte header, the TOC at 0x80, the data
    after it. With `update=(src2, version2)` a second title with the same id (as the real package) holds src2's files.
    Files are raw, except those whose package path ("exefs/main", "romfs/x") is in `compress`, stored as one zstd
    frame (tests). The 32-byte hash is SHA-256 of the decoded bytes. Written to dst.part, renamed when whole."""
    compress = compress or set()
    titles = [(src, version)] + ([update] if update else [])
    # directories: index 0 is unused root of the package; per title root, exefs, romfs
    dirs: list[tuple[str, Path | None]] = []
    files: list[tuple[Path, str]] = []  # (source path, package path)
    kids: list[list[tuple[str, int]]] = []
    title_dirs = []
    for s, _ in titles:
        base = len(dirs)
        dirs += [("", None), ("exefs", s / "exefs"), ("romfs", s / "romfs")]
        kids += [[("d", base + 1), ("d", base + 2)], [], []]
        title_dirs.append((base, base + 1, base + 2))
    d = 0
    while d < len(dirs):
        _, path = dirs[d]
        if path is not None and path.is_dir():
            entries = sorted(path.iterdir(), key=lambda p: p.name)
            mine: list[tuple[str, int]] = []
            for p in entries:
                if p.is_dir():
                    dirs.append((p.name, p))
                    kids.append([])
                    mine.append(("d", len(dirs) - 1))
            for p in entries:
                if p.is_file():
                    files.append((p, ""))
                    mine.append(("f", len(files) - 1))
            kids[d] = mine
        d += 1
    # package paths of the files (for `compress`): walk the kid lists from each part dir
    def label(di: int, prefix: str) -> None:
        for kind, i in kids[di]:
            if kind == "d":
                label(i, prefix + dirs[i][0] + "/")
            else:
                files[i] = (files[i][0], prefix + files[i][0].name)

    for _root, ex, ro in title_dirs:
        label(ex, "exefs/")
        label(ro, "romfs/")
    pool = bytearray()

    def name(s: str) -> tuple[int, int]:
        b = s.encode("utf-8")
        pool.extend(b)
        return len(pool) - len(b), len(b)

    nd, nf, nchild = len(dirs), len(files), sum(len(k) for k in kids)
    dir_names = [name(n) for n, _ in dirs]
    file_names = [name(p.name) for p, _ in files]
    nt = len(titles)
    pool_off = 0x30 + nt * 0x40 + nd * 24 + nf * 80 + nchild * 4
    toc_size = pool_off + len(pool)
    data = (0x80 + toc_size + 0xFFF) & ~0xFFF
    # stored bytes, hashes and offsets
    stored_info = []  # (size, stored size, codec, hash)
    blobs: list[bytes | None] = []
    for p, label_ in files:
        raw = p.read_bytes() if label_ in compress else None
        if raw is not None:
            zstd, _opts = _zstd()
            blob = zstd.compress(raw)
            stored_info.append((len(raw), len(blob), 1, hashlib.sha256(raw).digest()))
            blobs.append(blob)
        else:
            h = hashlib.sha256()
            with open(p, "rb") as f:
                while buf := f.read(CHUNK):
                    h.update(buf)
            size = p.stat().st_size
            stored_info.append((size, size, 0, h.digest()))
            blobs.append(None)
    offsets, at = [], data
    for info in stored_info:
        offsets.append(at)
        at = (at + info[1] + 15) & ~15
    toc = bytearray(TOC_MAGIC)
    toc = (toc + struct.pack("<IQQQQ", nt, nd, nf, pool_off, len(pool))).ljust(0x30, b"\0")
    for (root, ex, ro), (_, ver) in zip(title_dirs, titles, strict=True):
        toc += struct.pack("<QIIII", title_id, root, ex, ro, ver).ljust(0x40, b"\0")
    first = 0
    for (off, n), k in zip(dir_names, kids, strict=True):
        toc += struct.pack("<4I8x", off, n, first, len(k))
        first += len(k)
    for (off, n), (size, stored, codec, digest), at_ in zip(file_names, stored_info, offsets, strict=True):
        toc += struct.pack("<IIQQQ", off, n, size, at_, stored) + digest + bytes([codec]) + b"\0" * 15
    for k in kids:
        toc += b"".join(struct.pack("<I", i if kind == "d" else nd + i) for kind, i in k)
    toc += pool
    part = dst.with_name(dst.name + ".part")
    with open(part, "wb") as o:
        o.write((MAGIC + struct.pack("<II", 0x10080, 0x80) + struct.pack("<Q", toc_size)).ljust(0x80, b"\0"))
        o.write(toc)
        for n, ((p, _), blob, at_) in enumerate(zip(files, blobs, offsets, strict=True), 1):
            o.seek(at_)
            if blob is not None:
                o.write(blob)
            else:
                with open(p, "rb") as f:
                    while buf := f.read(CHUNK):
                        o.write(buf)
            if progress and (n % 2000 == 0 or n == nf):
                progress(n, nf)
        o.truncate(at)
    part.replace(dst)


def describe(n: Nup) -> list[str]:
    """Lines for the `list` command: every title with its version and parts, then the layered parts."""
    lines = [f"{n.path.name}: {n.file_size} bytes, {len(n.all_titles)} titles"]
    for t in n.all_titles:
        game = t in n.titles
        ex, ro = n.files("exefs", title=t), n.files("romfs", title=t)
        lines.append(
            f"  title {t.id:016X} version {t.version}{'' if game else ' (other game or DLC, ignored)'}: "
            f"exefs {len(ex)} files {sum(e.size for e in ex.values())} bytes, "
            f"romfs {len(ro)} files {sum(e.size for e in ro.values())} bytes"
        )
    lines.append(f"  used: title {n.title_id}, version {n.version} (ExeFS of the newest title, RomFS layered)")
    for part in ("exefs", "romfs"):
        fs = n.files(part)
        lines.append(f"  {part}: {len(fs)} files")
        for e in list(fs.values())[:40]:
            lines.append(f"    {e.path}  {e.size} bytes  {'zstd, stored ' + str(e.stored) if e.zstd else 'raw'}")
        if len(fs) > 40:
            lines.append(f"    ... and {len(fs) - 40} more")
    return lines


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("list").add_argument("nup", type=Path)
    ex = sub.add_parser("extract")
    ex.add_argument("nup", type=Path)
    ex.add_argument("out", type=Path)
    ex.add_argument("--part", choices=("exefs", "romfs"), action="append")
    ex.add_argument("--no-verify", action="store_true", help="skip the table's hash check")
    pk = sub.add_parser("pack")
    pk.add_argument("src", type=Path)
    pk.add_argument("out", type=Path)
    pk.add_argument("--title", required=True, help="title id, hex (Mario Tennis Fever: 0400D4201C6EA000)")
    pk.add_argument("--version", type=int, default=0)
    pk.add_argument("--update", type=Path, help="folder with the update's exefs/ and romfs/ (a second title)")
    pk.add_argument("--update-version", type=int, default=0x50000)
    a = ap.parse_args(argv)
    try:
        if a.cmd == "pack":
            upd = (a.update, a.update_version) if a.update else None
            pack(a.src, a.out, int(a.title, 16), a.version, update=upd)
            print(f"{a.out}: done")
            return 0
        n = Nup(a.nup)
        if a.cmd == "list":
            print("\n".join(describe(n)))
            return 0
        for part in a.part or ("exefs", "romfs"):
            last = [0.0]

            def show(d: int, t: int, part=part, last=last) -> None:
                if d == t or d - last[0] >= 256 << 20:
                    last[0] = d
                    print(f"  {part} {d}/{t} bytes", end="\r", file=sys.stderr)

            size = n.extract(part, a.out / part, show, verify=not a.no_verify)
            print(f"{part}: {size} bytes done{' ' * 20}")
        return 0
    except (NupError, OSError) as e:
        print(f"nup: {e}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
