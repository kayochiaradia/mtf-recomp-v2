"""Write the game's ExeFS to build/game/<version>/exefs and record where the RomFS is read from.

Why: the lifter and the runtime need the ExeFS modules as plain files; the RomFS (one 8 GB archive `42`) is not
copied: it is read where it is. This is step 1 of setup (notes/plano-1, phase 1). Nothing of the game leaves build/.

What it does:
  1. gamesource.check(): finds the copy (.nup or folder), refuses the wrong game/version/encrypted formats.
  2. Copies every ExeFS file to build/game/<version>/exefs, each written to NAME.part and renamed when whole, and
     verified: a .nup's entry hash (SHA-256 of the decoded bytes) is checked while copying, and a folder's file is
     read back and compared byte for byte by hash. Then main and sdk are parsed as NSOs (their segment hashes are
     checked) so a damaged module fails here, not in the lifter.
  3. Writes build/game/<version>/state.json: the state key, the files with size and SHA-256, and the RomFS location
     (kind, path, offset, stored/decoded size, raw or zstd). The RomFS is read in place: from the folder, or from
     the .nup when `42` is stored raw. When it is zstd (the real 1.1.1 package: see docs/ or the report) the record
     says so, and the in-place reader needs a different strategy (a later phase).

Idempotent: the state key is SHA-256 of (source path, size, mtime, version, schema). When it matches and every file
of the recorded list is there with its size, nothing is copied ("up to date"); --force redoes it.

Run: uv run python tools/prepare/extract.py GAME [--out build/game] [--force]
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.path.insert(0, str(ROOT / "recomp"))
from gamesource import Checked, GameSourceError, check  # noqa: E402  (these folders first)
from nso import Nso, NsoError, build_id_of  # noqa: E402
from nup import CHUNK, NupError  # noqa: E402

SCHEMA = 1
NSO_MODULES = ("main", "sdk")  # parsed after the copy (rtld has no MOD0 the same way, npdm is not an NSO)


def state_key(c: Checked) -> str:
    st = c.source.path.stat()
    text = f"{SCHEMA}|{c.source.kind}|{c.source.path.resolve()}|{st.st_size}|{st.st_mtime_ns}|{c.version.name}"
    return hashlib.sha256(text.encode()).hexdigest()


def sha256_file(p: Path) -> str:
    h = hashlib.sha256()
    with open(p, "rb") as f:
        while buf := f.read(CHUNK):
            h.update(buf)
    return h.hexdigest()


def up_to_date(state_file: Path, exefs: Path, key: str) -> bool:
    try:
        state = json.loads(state_file.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return False
    if state.get("key") != key:
        return False
    return all((exefs / n).is_file() and (exefs / n).stat().st_size == f["size"] for n, f in state["files"].items())


def copy_exefs(c: Checked, exefs: Path) -> dict[str, dict]:
    """The ExeFS files into `exefs`, verified; returns {name: {size, sha256}}."""
    src = c.source
    exefs.mkdir(parents=True, exist_ok=True)
    out: dict[str, dict] = {}
    if src.nup:
        nup = src.nup
        entries = nup.files("exefs")
        nup.extract("exefs", exefs, verify=True)  # raises NupError on a size or hash mismatch
        for name in entries:
            out[name] = {"size": entries[name].size, "sha256": sha256_file(exefs / name)}
    else:
        assert src.exefs_dir
        for name in src.exefs_names():
            dst = exefs / name
            tmp = dst.with_name(dst.name + ".part")
            h = hashlib.sha256()
            with open(src.exefs_dir / name, "rb") as f, open(tmp, "wb") as o:
                while buf := f.read(CHUNK):
                    h.update(buf)
                    o.write(buf)
            if sha256_file(tmp) != h.hexdigest():  # read back what was written
                tmp.unlink()
                raise GameSourceError(f"{dst} does not read back the same as {src.exefs_dir / name}", "damaged")
            tmp.replace(dst)
            out[name] = {"size": dst.stat().st_size, "sha256": h.hexdigest()}
    return out


def write_exefs(c: Checked, out: Path, force: bool = False) -> dict | None:
    """The ExeFS of a checked copy into out/exefs and out/state.json; None when they were already up to date (the
    state key matches and every file is there), else the state written. The installer's extract step calls this
    with its own folder (tools/setup/steps/extract.py); run() with build/game/<version>."""
    exefs = out / "exefs"
    state_file = out / "state.json"
    key = state_key(c)
    if not force and up_to_date(state_file, exefs, key):
        return None
    r = c.romfs
    files = copy_exefs(c, exefs)
    for mod in NSO_MODULES:
        try:
            Nso.from_file(exefs / mod, verify=True)
        except NsoError as e:
            raise GameSourceError(f"{mod} was copied but does not load: {e}", "damaged") from None
    state = {
        "schema": SCHEMA,
        "key": key,
        "version": c.version.name,
        "title_id": c.version.title_id,
        "source": {"kind": c.source.kind, "path": str(c.source.path)},
        "files": files,
        "romfs": {
            "kind": r.kind, "path": r.path, "archive": "42", "offset": r.offset, "stored": r.stored,
            "size": r.size, "storage": "zstd" if r.zstd else "raw", "nrr": r.nrr,
        },
    }  # fmt: skip
    tmp = state_file.with_name(state_file.name + ".tmp")   # written whole or not at all: it is the step's key
    tmp.write_text(json.dumps(state, indent=2) + "\n", encoding="utf-8")
    os.replace(tmp, state_file)
    return state


def run(game: Path, out_root: Path, force: bool = False) -> int:
    t0 = time.monotonic()
    c = check(game)
    out = out_root / c.version.name
    exefs = out / "exefs"
    r = c.romfs
    print(f"found: {c.source.kind} {c.source.path}, Mario Tennis Fever {c.version.name}")
    state = write_exefs(c, out, force)
    if state is None:
        print(f"up to date: {exefs} (state key {state_key(c)[:12]}); use --force to redo it")
    else:
        files = state["files"]
        total = sum(f["size"] for f in files.values())
        print(f"exefs: {len(files)} files, {total} bytes copied and verified to {exefs}")
        for name, f in files.items():
            print(f"  {name}  {f['size']} bytes  sha256 {f['sha256'][:16]}")
    for mod in NSO_MODULES:
        head = (exefs / mod).read_bytes()[:0x60]
        print(f"build id {mod}: {build_id_of(head)}")
    how = f"zstd-compressed ({r.stored} of {r.size} bytes stored, {r.stored / r.size:.2%})" if r.zstd else "stored raw"
    print(f"romfs: `42` {r.size} bytes, {how}, in {r.path}" + (f" at offset {r.offset}" if r.kind == "nup" else ""))
    if r.zstd:
        print("  note: not readable in place by offset; the frame's block structure decides the strategy:")
        census = c.source.nup.zstd_blocks(c.source.nup.files("romfs")["42"]) if c.source.nup else None
        if census:
            nb = census["raw_blocks"] + census["rle_blocks"] + census["compressed_blocks"]
            print(f"  one zstd frame, {nb} blocks: {census['raw_blocks']} raw ({census['raw_bytes']} bytes, "
                  f"{census['raw_bytes'] / r.size:.2%} of the archive), {census['compressed_blocks']} compressed "
                  f"({census['compressed_bytes']} bytes stored)")  # fmt: skip
    print(f"done in {time.monotonic() - t0:.1f} s")
    return 0


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("game", type=Path, help="the .nup, or the folder with exefs/ and romfs/")
    ap.add_argument("--out", type=Path, default=ROOT / "build" / "game")
    ap.add_argument("--force", action="store_true", help="copy again even when the state key matches")
    a = ap.parse_args(argv)
    try:
        return run(a.game, a.out, a.force)
    except (GameSourceError, NupError, OSError) as e:
        print(f"extract: {e}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
