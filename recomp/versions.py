"""The game versions this port supports, keyed by the build id of the ExeFS modules.

Why: each update of Mario Tennis Fever is a different executable (other addresses), so everything tied to one build is
chosen here, from the dump itself, in one place. Adapted from mkw-recomp recomp/versions.py (MIT, commit
6de36c19aea8e8818a0b20ae403e7e72a40a162a, see THIRD_PARTY_NOTICES.md). Differences: the full build id (20 bytes) is
compared, not its first 8, and both `main` and `sdk` must agree: a copy whose `sdk` is another build than its `main`
is a mixed or damaged dump and is refused with both ids named.

Usage: from versions import detect; v = detect(source)
         source: an ExeFS folder, or any object with `.read_module(name, head=None) -> bytes | None`
                 (tools/prepare/gamesource.py gives one for a .nup).
       uv run python recomp/versions.py EXEFS_DIR   prints the version of a dump.
"""

from __future__ import annotations

import sys
from dataclasses import dataclass
from pathlib import Path
from typing import Protocol

sys.path.insert(0, str(Path(__file__).resolve().parent))
from nso import NsoError, build_id_of  # noqa: E402  (this folder first)


class VersionError(ValueError):
    """The ExeFS is not a supported build; the message names the build id found."""


@dataclass(frozen=True)
class Version:
    name: str  # as the game shows it: 1.1.1
    number: int  # update version of the title: 327680 (0x50000)
    title_id: str
    main_build_id: str  # NSO build id of `main`, hex
    sdk_build_id: str  # NSO build id of `sdk`, hex
    romfs_archive_size: int  # decoded bytes of RomFS file `42` (measured on the real 1.1.1 package, 06/12/2026)


VERSIONS = (
    Version(
        "1.1.1",
        327680,
        "0400D4201C6EA000",
        "104bce6874603701935eb76cb7d8b59e3ef14511",
        "32a9ac1480a6f0e9e2e8a813ae9cd73181897bb0",
        8_172_385_024,
    ),
)


@dataclass(frozen=True)
class MarkedLoop:
    """A loop of one module whose passes the frame-link diagnostic observes (docs/dev/reference/frame-pipeline.md
    #frame-link). Offsets are module offsets, read from the 1.1.1 NRO's own code (numbers, no instruction words), so
    the table is checked into git like the build ids above; the generator finds the loop head and the draw edge from
    them (recomp/gen.py frame_link_sites) and the manifest reports how many loops it marked."""

    module_build_id: str  # build id of the module the offsets belong to (1.1.1's NRO: docs/dev/game/engine.md)
    counted_pass: int  # the instruction that counts a pass of the game's main loop (the step the pad is read in)
    draw_update: int  # the interval update after the draw decision: a picture exists on the way to it, or not


MARKED_LOOPS = (MarkedLoop("250a510a934129cb38e930c9a29082b697fd76c4", 0x11F974C, 0x11F98B4),)


def marked_loops(module_build_id: str) -> tuple[MarkedLoop, ...]:
    """The loops to mark in the module with this build id (empty for any other build)."""
    return tuple(m for m in MARKED_LOOPS if m.module_build_id == module_build_id)


class ExefsSource(Protocol):
    def read_module(self, name: str, head: int | None = None) -> bytes | None:
        """The module's bytes (only its first head when given), None when the ExeFS has no such file."""


class FolderExefs:
    """An ExeFS folder as an ExefsSource."""

    def __init__(self, path: Path):
        self.path = Path(path)

    def read_module(self, name: str, head: int | None = None) -> bytes | None:
        p = self.path / name
        if not p.is_file():
            return None
        with open(p, "rb") as f:
            return f.read() if head is None else f.read(head)


def module_build_ids(source: ExefsSource | Path) -> dict[str, str]:
    """{module: build id} for `main` and `sdk` of the source; a missing `main` is an error, a missing `sdk` is not
    listed (detect() reports it)."""
    if isinstance(source, (str, Path)):
        source = FolderExefs(Path(source))
    out: dict[str, str] = {}
    for name in ("main", "sdk"):
        data = source.read_module(name, 0x60)
        if data is None:
            if name == "main":
                raise VersionError("the ExeFS has no `main`: this is not a game dump (or the wrong folder)")
            continue
        try:
            out[name] = build_id_of(data[:0x60], f"exefs/{name}")
        except NsoError as e:
            raise VersionError(str(e)) from None
    return out


def detect(source: ExefsSource | Path) -> Version:
    """The supported version of an ExeFS, or VersionError naming the build ids found."""
    ids = module_build_ids(source)
    main_id, sdk_id = ids["main"], ids.get("sdk")
    names = ", ".join(v.name for v in VERSIONS)
    for v in VERSIONS:
        if v.main_build_id == main_id:
            if sdk_id is None:
                raise VersionError(f"exefs/sdk is missing: a {v.name} copy has it (main build id {main_id})")
            if v.sdk_build_id != sdk_id:
                raise VersionError(
                    f"exefs/main is {v.name} (build id {main_id}) but exefs/sdk has build id {sdk_id}, "
                    f"{v.name}'s is {v.sdk_build_id}: mixed or damaged files"
                )
            return v
    raise VersionError(
        f"exefs/main has build id {main_id}, which is not a supported version of Mario Tennis Fever "
        f"(supported: {names}); only these builds are supported"
    )


if __name__ == "__main__":
    if len(sys.argv) != 2:
        print(__doc__.split("\n\n")[-1], file=sys.stderr)
        raise SystemExit(2)
    try:
        v = detect(Path(sys.argv[1]))
    except VersionError as e:
        print(f"versions: {e}", file=sys.stderr)
        raise SystemExit(1) from None
    print(f"Mario Tennis Fever {v.name} (update {v.number}, title {v.title_id})")
