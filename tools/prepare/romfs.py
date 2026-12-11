"""Prepare the game's RomFS for the runtime: a RomFS image's metadata and a map of where each file's bytes are.

Why: the console hands the game its RomFS as one storage (fsp-srv OpenDataStorageByCurrentProcess), and the SDK reads
the header, the tables and the files out of it. The player's copy does not hold that image: a .nup packs the RomFS's
files one by one (some zstd-compressed), a dump folder holds them as files. This step builds the image's header and
tables with the rules of the console's RomFS builder, lays the files out in it, and writes where each file's bytes
are: in place in the package (raw entries), in place in a folder, decoded into a side file (small zstd entries:
`.nrr/nrr.nrr`), or through a block index (large zstd entries: the archive `42`, one zstd frame of 7.5 GiB, almost all
raw blocks; tools/prepare/zstd_index.py). The runtime (runtime/sdk/fs/romfs.c) serves the storage from that.

Output, under build/game/<version>/romfs/:
  meta.bin    the image's header (0x50 bytes) followed by its four tables
  map.tsv     one line per piece of the image: offset, size, kind, source offset, source, RomFS path
  files/      side files (decoded zstd entries), named by their index in the file table; for a large zstd entry its
              block index <i>.zidx and the decoded bytes of its compressed blocks, <i>.side
  state.json  the step's key (inputs and this tool's hash): an unchanged key skips the step

Usage: uv run python tools/prepare/romfs.py [--game-dir build/game/1.1.1] [--force]
"""

from __future__ import annotations

import argparse
import hashlib
import json
import struct
import sys
import time
from dataclasses import dataclass
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import zstd_index  # noqa: E402
from gamesource import GameSource, GameSourceError, find_game  # noqa: E402
from nup import Entry  # noqa: E402

# doc: docs/dev/reference/fs.md#the-romfs-image

ROOT = Path(__file__).resolve().parents[2]
SCHEMA = 1
HEADER_SIZE = 0x50
DATA_OFFSET = 0x200  # the console's builder starts the file data here, after the header's block
FILE_ALIGN = 0x10
SIDE_MAX = 64 << 20  # a zstd entry up to this size is decoded into a side file; a larger one gets a block index
EMPTY = 0xFFFFFFFF
MAP_HEADER = "# mtf-recomp RomFS map v1: offset\tsize\tkind\tsource offset\tsource\tpath"


@dataclass
class RomFile:
    path: str  # '/'-separated, no leading slash
    size: int
    kind: str  # package | file | side | zidx | unread
    src_off: int = 0
    src: str = ""  # package or file path; for side: relative to the romfs folder
    entry: Entry | None = None  # .nup entry to decode for a side file
    offset: int = 0  # in the file data, set by build()


def path_hash(parent: int, name: bytes) -> int:
    """RomFS name hash (the console builder's CalcPathHash): parent offset ^ 123456789, rotated right by 5 and xored
    with each byte of the name."""
    h = parent ^ 123456789
    for b in name:
        h = ((h >> 5) | (h << 27)) & 0xFFFFFFFF
        h ^= b
    return h


def bucket_count(n: int) -> int:
    """Hash table size for n entries (the builder's GetHashTableCount)."""
    if n < 3:
        return 3
    if n < 19:
        return n | 1
    c = n
    while any(c % p == 0 for p in (2, 3, 5, 7, 11, 13, 17)):
        c += 1
    return c


def _align(v: int, a: int) -> int:
    return (v + a - 1) // a * a


def build(files: list[RomFile]) -> tuple[bytes, bytes, int, int]:
    """Lays the files out (sorted by path, data 16-byte aligned from 0x200) and builds the header and the tables.
    Returns (header, tables, offset of the tables in the image, image size)."""
    files = sorted(files, key=lambda f: f.path)
    dirs = {""}
    for f in files:
        parts = f.path.split("/")
        for i in range(1, len(parts)):
            dirs.add("/".join(parts[:i]))
    dir_list = sorted(dirs)  # root first, then by path
    parent_of = {d: (d.rsplit("/", 1)[0] if "/" in d else "") for d in dir_list if d}

    def name_of(p: str) -> bytes:
        return p.rsplit("/", 1)[-1].encode("utf-8") if p else b""

    # offsets of the entries in their tables
    doff, cur = {}, 0
    for d in dir_list:
        doff[d] = cur
        cur += 0x18 + _align(len(name_of(d)), 4)
    dir_table_size = cur
    foff, cur = {}, 0
    for f in files:
        foff[f.path] = cur
        cur += 0x20 + _align(len(name_of(f.path)), 4)
    file_table_size = cur
    data = 0
    for f in files:
        data = _align(data, FILE_ALIGN)
        f.offset = data
        data += f.size
    # children, in path order
    sub_dirs: dict[str, list[str]] = {d: [] for d in dir_list}
    sub_files: dict[str, list[RomFile]] = {d: [] for d in dir_list}
    for d in dir_list[1:]:
        sub_dirs[parent_of[d]].append(d)
    for f in files:
        sub_files[f.path.rsplit("/", 1)[0] if "/" in f.path else ""].append(f)
    nd, nf = bucket_count(len(dir_list)), bucket_count(len(files))
    dir_buckets, file_buckets = [EMPTY] * nd, [EMPTY] * nf
    dir_table, file_table = bytearray(dir_table_size), bytearray(file_table_size)
    for d in dir_list:
        parent = doff[parent_of[d]] if d else 0
        sibs = sub_dirs[parent_of[d]] if d else [d]
        i = sibs.index(d)
        sibling = doff[sibs[i + 1]] if i + 1 < len(sibs) else EMPTY
        child = doff[sub_dirs[d][0]] if sub_dirs[d] else EMPTY
        first_file = foff[sub_files[d][0].path] if sub_files[d] else EMPTY
        name = name_of(d)
        b = path_hash(parent, name) % nd
        struct.pack_into("<IIIIII", dir_table, doff[d], parent, sibling, child, first_file, dir_buckets[b], len(name))
        dir_table[doff[d] + 0x18 : doff[d] + 0x18 + len(name)] = name
        dir_buckets[b] = doff[d]
    for d in dir_list:
        for i, f in enumerate(sub_files[d]):
            sibling = foff[sub_files[d][i + 1].path] if i + 1 < len(sub_files[d]) else EMPTY
            name = name_of(f.path)
            b = path_hash(doff[d], name) % nf
            o = foff[f.path]
            struct.pack_into("<IIQQII", file_table, o, doff[d], sibling, f.offset, f.size, file_buckets[b], len(name))
            file_table[o + 0x20 : o + 0x20 + len(name)] = name
            file_buckets[b] = o
    tables_off = _align(DATA_OFFSET + data, 4)
    dh = struct.pack(f"<{nd}I", *dir_buckets)
    fh = struct.pack(f"<{nf}I", *file_buckets)
    o_dh = tables_off
    o_dt = o_dh + len(dh)
    o_fh = o_dt + len(dir_table)
    o_ft = o_fh + len(fh)
    header = struct.pack(
        "<10Q", HEADER_SIZE, o_dh, len(dh), o_dt, len(dir_table), o_fh, len(fh), o_ft, len(file_table), DATA_OFFSET
    )
    tables = dh + bytes(dir_table) + fh + bytes(file_table)
    return header, tables, tables_off, tables_off + len(tables)


def romfs_files(src: GameSource) -> list[RomFile]:
    """Every RomFS file of the copy (an update's over the base game's) and where its bytes are."""
    out: list[RomFile] = []
    if src.nup:
        for i, (path, e) in enumerate(sorted(src.nup.files("romfs").items())):
            if not e.zstd:
                out.append(RomFile(path, e.size, "package", e.offset, str(src.path)))
            elif e.size <= SIDE_MAX:
                out.append(RomFile(path, e.size, "side", 0, f"files/{i}", e))
            else:
                out.append(RomFile(path, e.size, "zidx", 0, f"files/{i}.zidx", e))
        return out
    seen: set[str] = set()
    for rd in src.romfs_dirs:  # newest first
        for p in sorted(rd.rglob("*")):
            if p.is_file():
                rel = p.relative_to(rd).as_posix()
                if rel not in seen:
                    seen.add(rel)
                    out.append(RomFile(rel, p.stat().st_size, "file", 0, str(p)))
    return out


def tool_hash() -> str:
    h = hashlib.sha256(Path(__file__).read_bytes())
    h.update(Path(zstd_index.__file__).read_bytes())
    return h.hexdigest()


def indexes_current(src: GameSource, out: Path, files: list[RomFile]) -> bool:
    return all(zstd_index.is_current(out / f.src, src.path, f.entry.offset, f.entry.stored, f.entry.size)
               for f in files if f.kind == "zidx")  # fmt: skip


def make_indexes(src: GameSource, out: Path, files: list[RomFile], progress: zstd_index.Progress | None = None
                 ) -> list[str]:  # fmt: skip
    """A block index for each large zstd entry whose index is missing or stale; returns a line per index made.
    progress(bytes read, bytes to read) follows the frame being read (the installer's RomFS step shows it)."""
    done = []
    for f in files:
        if f.kind != "zidx" or zstd_index.is_current(out / f.src, src.path, f.entry.offset, f.entry.stored, f.size):
            continue
        t0 = time.monotonic()
        idx = zstd_index.build(src.path, f.entry.offset, f.entry.stored, out / f.src, f.size, progress)
        done.append(f"{f.path}: index of {len(idx.records)} records ({zstd_index.describe_blocks(idx)}), side file "
                    f"{idx.side_size} bytes, {time.monotonic() - t0:.1f} s")  # fmt: skip
    return done


def step_key(src_path: str, files: list[RomFile]) -> str:
    h = hashlib.sha256(f"{SCHEMA}\n{tool_hash()}\n{src_path}\n".encode())
    for f in sorted(files, key=lambda f: f.path):
        h.update(f"{f.path}\t{f.size}\t{f.kind}\t{f.src_off}\t{f.src}\n".encode())
    return h.hexdigest()


def _replace(path: Path, data: bytes) -> None:
    """data into path through a temporary file: a game started meanwhile reads the old file or the new one."""
    tmp = path.with_name(path.name + ".tmp")
    tmp.write_bytes(data)
    tmp.replace(path)


def write(src: GameSource, out: Path, force: bool = False, progress: zstd_index.Progress | None = None) -> dict:
    files = romfs_files(src)
    key = step_key(str(src.path), files)
    state_file = out / "state.json"
    if not force and state_file.is_file() and (out / "map.tsv").is_file() and indexes_current(src, out, files):
        try:
            if json.loads(state_file.read_text(encoding="utf-8")).get("key") == key:
                return {"skipped": True, "files": len(files), "key": key}
        except (OSError, ValueError):
            pass
    header, tables, tables_off, image_size = build(files)
    (out / "files").mkdir(parents=True, exist_ok=True)
    for f in files:
        if f.kind == "side":
            data = src.nup.read(f.entry)  # decoded and size-checked by phase 1's reader
            if f.entry.hash != bytes(32) and hashlib.sha256(data).digest() != f.entry.hash:
                raise GameSourceError(f"RomFS {f.path} fails its SHA-256 in the package (damaged copy)", "damaged")
            _replace(out / f.src, data)
    try:
        indexes = make_indexes(src, out, files, progress)
    except zstd_index.ZstdIndexError as e:
        raise GameSourceError(f"RomFS: {e} (damaged copy?)", "damaged") from e
    _replace(out / "meta.bin", header + tables)
    lines = [MAP_HEADER, f"image\t{image_size:#x}"]
    lines.append(f"0x0\t{len(header):#x}\tmeta\t0x0\tmeta.bin\t(header)")
    for f in sorted(files, key=lambda f: f.offset):
        lines.append(f"{DATA_OFFSET + f.offset:#x}\t{f.size:#x}\t{f.kind}\t{f.src_off:#x}\t{f.src}\t{f.path}")
    lines.append(f"{tables_off:#x}\t{len(tables):#x}\tmeta\t{len(header):#x}\tmeta.bin\t(tables)")
    _replace(out / "map.tsv", ("\n".join(lines) + "\n").encode("utf-8"))
    state = {"schema": SCHEMA, "key": key, "image_size": image_size, "files": len(files),
             "unread": [f.path for f in files if f.kind == "unread"]}  # fmt: skip
    _replace(state_file, (json.dumps(state, indent=2) + "\n").encode("utf-8"))
    return {"skipped": False, "files": len(files), "key": key, "image_size": image_size, "list": files,
            "indexes": indexes}


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--game-dir", type=Path, default=ROOT / "build" / "game" / "1.1.1",
                    help="the version's folder that tools/prepare/extract.py wrote (its state.json names the copy)")
    ap.add_argument("--force", action="store_true", help="rebuild even when the step's key is unchanged")
    args = ap.parse_args(argv)
    t0 = time.monotonic()
    state = args.game_dir / "state.json"
    try:
        source = json.loads(state.read_text(encoding="utf-8"))["source"]["path"]
        r = write(find_game(source), args.game_dir / "romfs", args.force)
    except (OSError, KeyError, ValueError) as e:
        print(f"romfs: cannot read {state} ({e}): run tools/prepare/extract.py first", file=sys.stderr)
        return 2
    except GameSourceError as e:
        print(f"romfs: {e}", file=sys.stderr)
        return 2
    if r["skipped"]:
        print(f"romfs: up to date ({r['files']} files, key {r['key'][:12]}); --force redoes it")
    else:
        print(f"romfs: image of {r['image_size']} bytes, {r['files']} files, in {time.monotonic() - t0:.1f} s:")
        for f in r["list"]:
            where = {"package": "in place in the package", "file": "in place", "side": f"decoded to {f.src}",
                     "zidx": f"through its block index {f.src}", "unread": "unread"}[f.kind]  # fmt: skip
            print(f"  {f.path}  {f.size} bytes  {where}")
        for line in r["indexes"]:
            print(f"  made {line}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
