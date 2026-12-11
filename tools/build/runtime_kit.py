"""The runtime kit: the runtime as a static library, with the few files the game's link needs.

Why: an installation builds the game on the player's PC (notes of plano-26, stage I1): the game's generated C must be
compiled there, but the runtime does not come from the game and can travel compiled. The kit is everything of the
runtime that link needs and nothing else: the library (every runtime object but the game glue, archived), the glue's
source and the headers it and the generated C include, the libraries and objects linked beside it, and kit.json, the
flags. tools/build/build.py makes it on every build and links its own program from it; tools/build/link_game.py (the
link-only mode) links the game from it alone. Standard library only (link_game.py reads kits on a player's PC).
doc: docs/dev/reference/build.md#the-runtime-kit

Layout of a kit folder (build/lib/<target>-avx2[-nogame]/):
  kit.json               the format, the CPU level, the flags, the file lists below
  libmtf-runtime.a       the runtime's objects (linked whole: -Wl,--whole-archive)
  runtime/core/boot/game_glue.c, runtime/core/boot/game.h, runtime/cpu/{cpu,simd,simd_fp,dispatch}.h
  libvpx.a               the pinned libvpx, when the build made it (Linux may use the system's)
  mtf-recomp-res.o       Windows: the icon and the manifest (UTF-8 code page, DPI awareness)

Usage (from build.py): runtime_kit.make(b, kit_dir, members, kit, files, rsp); from link_game.py: load(kit_dir).
"""

from __future__ import annotations

import json
import os
import shutil
import subprocess
from dataclasses import asdict, dataclass, field
from pathlib import Path

from objects import ROOT, Builder, dependencies

FORMAT = 2   # 2: `cpu` (the level) where format 1 had `variant` (decision 0016)
KIT_FILE = "kit.json"
LIBRARY = "libmtf-runtime.a"
RESOURCES = "mtf-recomp-res.o"   # Windows: the icon and the manifest, linked after the game's objects
# The project files a kit holds: the glue (the one runtime source that includes the game's generated headers) and the
# headers it and the generated C include. tools/build/build.py checks after each compile that the glue's and the
# generated C's dependency files name nothing else of runtime/ (check_sources), and the gate links a stand-in game
# from a copy of the kit alone (tools/build/link_check.py), so a header added there fails the build, not a player.
GLUE = "runtime/core/boot/game_glue.c"
SOURCES = (GLUE, "runtime/core/boot/game.h", "runtime/cpu/cpu.h", "runtime/cpu/simd.h", "runtime/cpu/simd_fp.h",
           "runtime/cpu/dispatch.h")  # fmt: skip


class KitError(Exception):
    """A kit that cannot be made or read; the text says what to do."""


@dataclass
class Kit:
    target: str                      # windows | linux
    cpu: str                         # the x86-64 level its code needs: x86-64-v3 (build.md#the-cpu-level)
    program: str                     # the game program's file name
    includes: list[str]              # -I folders, relative to the kit (or, in a checkout, to the project)
    glue_flags: list[str]            # game_glue.c's flags, without -I and GAME_VERSION (link_game.py adds them)
    gen_flags: list[str]             # the generated C's flags, without -I
    link_flags: list[str]            # before the inputs
    libs: list[str]                  # after the inputs: a file of the kit, or a -l flag
    objects: list[str] = field(default_factory=list)   # files of the kit linked after the game's objects
    library: str = LIBRARY
    glue: str = GLUE
    sources: list[str] = field(default_factory=lambda: list(SOURCES))
    format: int = FORMAT
    root: Path = Path()              # the kit's folder (not written)

    def file(self, name: str) -> Path:
        return self.root / name

    def lib_args(self) -> list[str]:
        """libs as link arguments: a kit file as its path, a flag as it is."""
        return [a if a.startswith("-") else str(self.file(a)) for a in self.libs]

    def to_json(self) -> str:
        d = asdict(self)
        d.pop("root")
        return json.dumps({"format": d.pop("format"), **d}, indent=1) + "\n"


def load(root: Path) -> Kit:
    """The kit in root; KitError says what is wrong and what to do."""
    path = root / KIT_FILE
    try:
        d = json.loads(path.read_text(encoding="utf-8"))
    except FileNotFoundError:
        raise KitError(f"{path} is missing: {root} is not a runtime kit (tools/build/build.py makes one in "
                       "build/lib/<target>-avx2)") from None  # fmt: skip
    except (OSError, ValueError) as e:
        raise KitError(f"{path} cannot be read ({e}): make the kit again with tools/build/build.py") from None
    if d.get("format") != FORMAT:
        raise KitError(f"{path} is format {d.get('format')}, this tool reads format {FORMAT}: use the tools that came "
                       "with the kit")  # fmt: skip
    try:
        kit = Kit(**d)
    except TypeError as e:
        raise KitError(f"{path} is damaged ({e}): make the kit again with tools/build/build.py") from None
    kit.root = root
    missing = [n for n in (kit.library, *kit.sources, *kit.objects, *(a for a in kit.libs if not a.startswith("-")))
               if not kit.file(n).is_file()]  # fmt: skip
    if missing:
        raise KitError(f"the kit in {root} lacks {', '.join(missing)}: copy the whole kit folder again")
    return kit


def quote(p: str) -> str:
    """A path for a response file, read the same by clang and llvm-ar on Windows and by any tool with GNU rules."""
    return '"' + p.replace("\\", "/").replace('"', '\\"') + '"'


_ARCHIVER: dict[tuple[str, bool], list[str]] = {}


def archiver(b: Builder) -> list[str]:
    """The archiver of this target's clang: llvm-ar beside it, else the one clang names (-print-prog-name), else
    llvm-ar or ar on PATH. Only what every one of them takes is used (`qcsD`, a response file)."""
    key = (b.clang, b.via_wsl)
    if key in _ARCHIVER:
        return _ARCHIVER[key]
    exe = ".exe" if os.name == "nt" and not b.via_wsl else ""
    beside = Path(b.clang).parent / f"llvm-ar{exe}"
    if not b.via_wsl and beside.is_file():   # no process to start: the toolchain's own (llvm-mingw, an LLVM release)
        _ARCHIVER[key] = [str(beside)]
        return _ARCHIVER[key]
    r = subprocess.run(b.cmd(["-print-prog-name=llvm-ar"]), capture_output=True, text=True, check=False)
    named = r.stdout.strip() if r.returncode == 0 else ""
    if b.via_wsl:   # WSL's clang names a path in WSL (Ubuntu's: /usr/lib/llvm-<n>/bin/llvm-ar), checked there
        ok = named and subprocess.run(b.tool(["test", "-x", named]), capture_output=True, check=False).returncode == 0
        found = [named] if ok else ["ar"]
    else:
        cand = next((c for c in (named, named + exe) if c and Path(c).is_file()), None)
        cand = cand or shutil.which("llvm-ar") or shutil.which("ar")
        if not cand:
            raise KitError(f"no archiver: neither llvm-ar beside {b.clang} nor llvm-ar or ar on PATH (install LLVM's "
                           "llvm-ar or binutils' ar)")  # fmt: skip
        found = [cand]
    _ARCHIVER[key] = found
    return found


def archive(b: Builder, members: list[Path], lib: Path, rsp: Path) -> bool:
    """lib from members, made again when it is missing, the list changed or a member is newer: written beside it and
    renamed over it, so an interrupted build never leaves half a library. True when it was made."""
    text = "\n".join(quote(b.path(m)) for m in members) + "\n"
    if (lib.is_file() and rsp.is_file() and rsp.read_text(encoding="utf-8") == text
            and lib.stat().st_mtime >= max(m.stat().st_mtime for m in members)):
        return False
    rsp.parent.mkdir(parents=True, exist_ok=True)
    rsp.write_text(text, encoding="utf-8")
    tmp = lib.with_name(lib.name + ".tmp")
    tmp.unlink(missing_ok=True)
    # q: append without looking for a member of the same name (two objects may share a file name), c: no notice that
    # the archive is new, s: its symbol index, D: no dates or owners (the same objects make the same library)
    r = subprocess.run(b.tool([*archiver(b), "qcsD", b.path(tmp), f"@{b.path(rsp)}"]), capture_output=True,
                       text=True, encoding="utf-8", errors="replace", check=False)  # fmt: skip
    if r.returncode:
        tmp.unlink(missing_ok=True)
        raise KitError(f"the archiver failed making {lib.name}: {r.stderr.strip()[-1500:]}")
    os.replace(tmp, lib)
    return True


def _same(src: Path, to: Path) -> bool:
    return to.is_file() and to.stat().st_size == src.stat().st_size and to.read_bytes() == src.read_bytes()


def _copied(src: Path, to: Path) -> bool:
    """A built file (a library, an object) copied with its date: the same size and date is the same file."""
    return to.is_file() and to.stat().st_size == src.stat().st_size and to.stat().st_mtime == src.stat().st_mtime


def make(b: Builder, root: Path, members: list[Path], kit: Kit, files: dict[str, Path], rsp: Path) -> bool:
    """The kit in root: the library from members, the project's SOURCES, files ({name in the kit: file}) and
    kit.json, each written only when it changed (an unchanged build leaves every date alone). True when the library
    was made again."""
    root.mkdir(parents=True, exist_ok=True)
    for rel in kit.sources:
        src, to = ROOT / rel, root / rel
        if not _same(src, to):
            to.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(src, to)
    for name, src in files.items():
        if not _copied(src, root / name):
            shutil.copy2(src, root / name)
    text = kit.to_json()
    if not (root / KIT_FILE).is_file() or (root / KIT_FILE).read_text(encoding="utf-8") != text:
        (root / KIT_FILE).write_text(text, encoding="utf-8")
    return archive(b, members, root / kit.library, rsp)


def check_sources(dep_files: list[Path], via_wsl: bool = False) -> list[str]:
    """The files under runtime/ that the given dependency files name and a kit does not hold (SOURCES): a header
    the glue or the generated C started to include, which the link-only mode would lack."""
    lack = set()
    for d in dep_files:
        if not d.is_file():
            continue
        text = d.read_text(encoding="utf-8", errors="replace").replace("\\\n", " ").replace("\\ ", "\0")
        for dep in dependencies(text, via_wsl):
            try:
                rel = Path(dep).resolve().relative_to(ROOT).as_posix()
            except ValueError:
                continue   # the game's generated headers, the glue header the link writes
            if rel.startswith("runtime/") and rel not in SOURCES:
                lack.add(rel)
    return sorted(lack)
