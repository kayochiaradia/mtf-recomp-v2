"""Find and check the player's copy of the game: a .nup package or a folder, decrypted dumps only.

Why: setup and the extractor start from "the path the player gave", which may be a package, a folder with exefs/ and
romfs/, a base game folder with an update beside it, or the wrong thing (another game, an old version, an encrypted
NSP/XCI). Every case gets a specific message that says what to do. Adapted from mkw-recomp tools/prepare/gamesource.py
and finddumps.py (MIT, commit 6de36c19aea8e8818a0b20ae403e7e72a40a162a, see THIRD_PARTY_NOTICES.md): its folder search
(exefs/ + romfs/ in the folder or up to two levels below) and its NSO build-id check; the update-folder layouts and the
refusals are new.

Accepted:
  * a .nup holding the base game and the update (the console's rule: the update's ExeFS and RomFS win over the base's)
  * a folder with `exefs/main` and `romfs/`, here or up to two levels below, or a folder holding one .nup
  * the same with an update beside the base: `updates/<n>/` or `update/` with its own `exefs/` (and `romfs/` with only
    what it changes); the highest <n> that has an ExeFS is used, its RomFS files over the base's
Refused with an explanation: .nsp, .xci, .nca, .nsz, .xcz (encrypted: this project never takes keys), another game.

Usage: uv run python tools/prepare/gamesource.py PATH     prints what `check` found, or the reason it was refused
"""

from __future__ import annotations

import hashlib
import re
import struct
import sys
from dataclasses import dataclass, field
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "recomp"))
sys.path.insert(0, str(Path(__file__).resolve().parent))
from nup import Entry, Nup, NupError, is_nup  # noqa: E402  (these folders first)
from versions import VERSIONS, Version, VersionError, detect  # noqa: E402

TITLE_ID = VERSIONS[0].title_id
ENCRYPTED_EXT = {".nsp", ".xci", ".nca", ".nsz", ".xcz"}
ARCHIVE = "42"  # the RomFS's one big archive
NRR = ".nrr/nrr.nrr"


class GameSourceError(Exception):
    """The path is not a usable copy; the message says why and what to do. `code` is stable for tools:
    nogame, encrypted, wrongversion, wronggame, incomplete, damaged."""

    def __init__(self, message: str, code: str):
        super().__init__(message)
        self.code = code


@dataclass
class GameSource:
    """A located copy, not yet checked. kind: "nup" or "folder"."""

    kind: str
    path: Path
    nup: Nup | None = None
    exefs_dir: Path | None = None
    romfs_dirs: list[Path] = field(default_factory=list)  # newest first (an update's romfs before the base's)
    note: str = ""

    # doc: docs/dev/reference/setup-steps.md#keys-and-resume
    def files_stamp(self) -> str:
        """What a folder copy's own date does not show: a digest of the name, size and date of each of its files."""
        h = hashlib.sha256()
        for d in [self.exefs_dir, *self.romfs_dirs] if self.exefs_dir else []:
            for p in sorted(p for p in d.rglob("*") if p.is_file()):
                st = p.stat()
                h.update(f"{p.relative_to(self.path).as_posix()}\0{st.st_size}\0{st.st_mtime_ns}\0".encode())
        return h.hexdigest()

    # --- ExeFS ---------------------------------------------------------------------------------------------------
    def exefs_names(self) -> list[str]:
        if self.nup:
            return sorted(self.nup.files("exefs"))
        assert self.exefs_dir
        return sorted(p.name for p in self.exefs_dir.iterdir() if p.is_file())

    def read_module(self, name: str, head: int | None = None) -> bytes | None:
        """An ExeFS file (or its first `head` bytes), None when absent. Satisfies versions.ExefsSource."""
        if self.nup:
            e = self.nup.files("exefs").get(name)
            if e is None:
                return None
            return self.nup.read(e) if head is None else self.nup.read_head(e, head)
        assert self.exefs_dir
        p = self.exefs_dir / name
        if not p.is_file():
            return None
        with open(p, "rb") as f:
            return f.read() if head is None else f.read(head)


@dataclass(frozen=True)
class RomfsInfo:
    """Where the RomFS archive `42` is read from and how it is stored."""

    kind: str  # "nup" or "folder"
    path: str  # the package, or the file in the folder
    size: int  # decoded bytes
    stored: int  # bytes on disk for it
    zstd: bool
    offset: int  # of the stored bytes in the package (0 for a folder)
    nrr: bool  # .nrr/nrr.nrr present


@dataclass
class Checked:
    source: GameSource
    version: Version
    romfs: RomfsInfo
    title_id: str = ""


def _refuse_by_name_or_magic(path: Path) -> None:
    ext = path.suffix.lower()
    try:
        with open(path, "rb") as f:
            head = f.read(0x104)
    except OSError as e:
        raise GameSourceError(f"cannot read {path}: {e.strerror or e}", "nogame") from None
    kind = None
    if ext in ENCRYPTED_EXT:
        kind = ext
    elif head[:4] in (b"PFS0", b"HFS0"):
        kind = ".nsp"
    elif head[0x100:0x104] == b"HEAD":
        kind = ".xci"
    if kind:
        raise GameSourceError(
            f"{path.name} is a {kind[1:].upper()} file: those formats are encrypted and reading them needs console "
            "keys, which this project never asks for or uses. Give it a decrypted dump instead: a .nup package, or "
            "a folder with exefs/ and romfs/ (made with a tool you trust from your own console)",
            "encrypted",
        )
    if head[:4] == b"NXAR":
        raise GameSourceError(f"{path.name} is a .nx package, which is not supported here (only .nup)", "nogame")


def _update_dirs(base: Path) -> list[Path]:
    """Update folders beside a base game, best first: updates/<n> by descending number, then update/."""
    out: list[tuple[int, Path]] = []
    updates = base / "updates"
    if updates.is_dir():
        for d in updates.iterdir():
            if d.is_dir() and re.fullmatch(r"v?\d+", d.name):
                out.append((int(d.name.lstrip("v")), d))
    out.sort(key=lambda t: -t[0])
    found = [d for _, d in out]
    if (base / "update").is_dir():
        found.append(base / "update")
    return found


def find_game(path: Path | str) -> GameSource:
    """Locate the game in `path` (a .nup, or a folder). Raises GameSourceError when it cannot be found or is refused."""
    path = Path(path)
    if not path.exists():
        raise GameSourceError(f"{path} does not exist", "nogame")
    if path.is_file():
        _refuse_by_name_or_magic(path)
        if is_nup(path):
            try:
                return GameSource("nup", path, nup=Nup(path))
            except NupError as e:
                raise GameSourceError(str(e), "damaged") from None
        raise GameSourceError(f"{path.name} is not a .nup package or a decrypted dump folder", "nogame")
    nups = sorted(p for p in path.glob("*.nup") if p.is_file())
    if nups and not (path / "exefs").is_dir():
        if len(nups) > 1:
            names = ", ".join(p.name for p in nups)
            raise GameSourceError(f"{path} holds several .nup files ({names}): give the one you want", "nogame")
        return find_game(nups[0])
    for depth in range(3):
        candidates = [path] if depth == 0 else sorted(p for p in path.glob("/".join(["*"] * depth)) if p.is_dir())
        for d in candidates:
            if (d / "romfs").is_dir() and ((d / "exefs" / "main").is_file() or _update_dirs(d)):
                return _folder_source(d)
    for p in path.rglob("*"):
        if p.suffix.lower() in ENCRYPTED_EXT and p.is_file():
            _refuse_by_name_or_magic(p)
    raise GameSourceError(
        f"no game found in {path}: expected a .nup, or a folder with exefs/main and romfs/ (here or up to two levels "
        "below), optionally with an updates/<n>/ folder beside them",
        "nogame",
    )


def _folder_source(d: Path) -> GameSource:
    exefs = d / "exefs" if (d / "exefs" / "main").is_file() else None
    romfs = [d / "romfs"]
    note = f"base game at {d}"
    for u in _update_dirs(d):  # the console applies the update: its ExeFS replaces the base's whole
        if (u / "exefs" / "main").is_file():
            exefs = u / "exefs"
            note += f", update at {u}"
            if (u / "romfs").is_dir():
                romfs.insert(0, u / "romfs")
            break
    if exefs is None:
        raise GameSourceError(f"{d} has a romfs/ but no exefs/main (neither in it nor in an update folder)", "nogame")
    return GameSource("folder", d, exefs_dir=exefs, romfs_dirs=romfs, note=note)


def _npdm_title_id(npdm: bytes) -> str | None:
    """The program id of a main.npdm (META header, ACI0 offset @0x70, program id @ACI0+0x10), None when unreadable."""
    if len(npdm) < 0x78 or npdm[:4] != b"META":
        return None
    aci = struct.unpack_from("<I", npdm, 0x70)[0]
    if aci + 0x18 > len(npdm) or npdm[aci : aci + 4] != b"ACI0":
        return None
    return f"{struct.unpack_from('<Q', npdm, aci + 0x10)[0]:016X}"


def check(path: Path | str) -> Checked:
    """Find the game and verify it: the title, the version (build ids of main and sdk) and the RomFS archive.
    Raises GameSourceError with a specific message."""
    src = find_game(path)
    title = None
    if src.nup:
        ids = {f"{t.id:016X}" for t in src.nup.titles}
        if ids != {TITLE_ID}:
            raise GameSourceError(
                f"{src.path.name} is title {', '.join(sorted(ids))}, not Mario Tennis Fever ({TITLE_ID}): wrong game",
                "wronggame",
            )
        title = src.nup.title_id
    npdm = src.read_module("main.npdm")
    if npdm is not None and (npdm_id := _npdm_title_id(npdm)) and npdm_id != TITLE_ID:
        raise GameSourceError(
            f"exefs/main.npdm names program {npdm_id}, not Mario Tennis Fever ({TITLE_ID}): wrong game", "wronggame"
        )
    try:
        version = detect(src)
    except VersionError as e:
        hint = ""
        if src.nup and src.nup.version == 0 and len(src.nup.titles) == 1:
            hint = ": the package holds only the base game (version 0); the 1.1.1 update must be in it too"
        raise GameSourceError(f"{e}{hint}", "wrongversion") from None
    if src.nup and src.nup.version != version.number:
        raise GameSourceError(
            f"the package's newest title is version {src.nup.version} but its ExeFS is {version.name} "
            f"(update {version.number}): inconsistent package",
            "wrongversion",
        )
    return Checked(src, version, _check_romfs(src, version), title or "")


def _check_romfs(src: GameSource, version: Version) -> RomfsInfo:
    want = version.romfs_archive_size
    if src.nup:
        files = src.nup.files("romfs")
        e: Entry | None = files.get(ARCHIVE)
        if e is None:
            names = ", ".join(sorted(files)[:5]) or "nothing"
            raise GameSourceError(
                f"the RomFS of {src.path.name} has no `{ARCHIVE}` archive (it has: {names}): incomplete package",
                "incomplete",
            )
        if e.size != want:
            raise GameSourceError(
                f"RomFS `{ARCHIVE}` has {e.size} bytes, {version.name} has {want}: incomplete or another version",
                "incomplete",
            )
        if NRR not in files:
            raise GameSourceError(f"the RomFS of {src.path.name} has no {NRR}: incomplete package", "incomplete")
        return RomfsInfo("nup", str(src.path), e.size, e.stored, e.zstd, e.offset, True)
    for rd in src.romfs_dirs:
        f = rd / ARCHIVE
        if f.is_file():
            size = f.stat().st_size
            if size != want:
                raise GameSourceError(
                    f"{f} has {size} bytes, {version.name} has {want}: incomplete copy or another version",
                    "incomplete",
                )
            if not any((r / NRR).is_file() for r in src.romfs_dirs):
                raise GameSourceError(f"no romfs/{NRR} next to {f}: incomplete copy", "incomplete")
            return RomfsInfo("folder", str(f), size, size, False, 0, True)
    where = ", ".join(str(r) for r in src.romfs_dirs)
    raise GameSourceError(f"no `{ARCHIVE}` archive in the RomFS ({where}): incomplete copy", "incomplete")


def describe(c: Checked) -> list[str]:
    r = c.romfs
    lines = [
        f"Mario Tennis Fever {c.version.name} (title {c.version.title_id}, update {c.version.number})",
        f"  source: {c.source.kind} {c.source.path}" + (f" ({c.source.note})" if c.source.note else ""),
        f"  exefs:  {', '.join(c.source.exefs_names())}",
        f"  romfs:  `{ARCHIVE}` {r.size} bytes, " + (f"zstd, {r.stored} stored" if r.zstd else "stored raw")
        + f", .nrr {'present' if r.nrr else 'MISSING'}, read from {r.path}",
    ]
    return lines


def main(argv: list[str] | None = None) -> int:
    args = sys.argv[1:] if argv is None else argv
    if len(args) != 1:
        print(__doc__.split("\n\n")[-1], file=sys.stderr)
        return 2
    try:
        print("\n".join(describe(check(args[0]))))
    except GameSourceError as e:
        print(f"gamesource: {e}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
