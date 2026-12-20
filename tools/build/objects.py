"""Compile C sources into cached objects, in parallel: the one compiler driver of tools/build/build.py (the developer's
build) and tools/build/link_game.py (the link-only mode an installation runs).

Why: both compile with the same clang command shape and keep objects between runs, so an interrupted or repeated run
compiles only what changed. An object is rebuilt when its source, a header it includes (clang's -MMD dependency
file) or its flags changed (a hash of the clang and the flags is kept beside it, `<object>.key`). Standard library
only: the link-only mode runs on a player's PC with the Python the installation brings, without the project's
dependencies.
doc: docs/dev/reference/build.md#how-it-works

Usage (from the two scripts): b = Builder(clang, target, obj_dir, jobs); b.run([(src, obj, flags), ...]);
b.errors lists what failed; b.progress = f makes each finished unit call f(units done, units) (the installer's link
steps show it). A Linux target from Windows runs clang (and the archiver) in WSL (`b.cmd`, `b.path`).
"""

from __future__ import annotations

import hashlib
import os
import subprocess
import threading
from collections.abc import Callable
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
WSL_DISTRO = "Ubuntu-24.04"


def win_to_wsl(p: Path | str) -> str:
    s = str(Path(p).resolve()).replace("\\", "/")
    return f"/mnt/{s[0].lower()}{s[2:]}" if len(s) > 1 and s[1] == ":" else s


def shown(p: Path) -> str:
    """A source as a message names it: relative to the project when it is inside it."""
    try:
        return p.relative_to(ROOT).as_posix()
    except ValueError:
        return str(p)


class Builder:
    def __init__(self, clang: str, target: str, obj: Path, jobs: int, *, identity: str = ""):
        self.clang, self.target, self.obj, self.jobs = clang, target, obj, jobs
        self.identity = identity
        self.via_wsl = target == "linux" and os.name == "nt"   # a Linux build from Windows runs clang in WSL
        self.compiled = 0
        self.cached = 0
        self.errors: list[str] = []
        self.progress: Callable[[int, int], None] | None = None
        self._done = 0
        self._total = 0
        self._lock = threading.Lock()

    def cmd(self, args: list[str]) -> list[str]:
        return self.tool(["clang" if self.via_wsl else self.clang, *args])

    def tool(self, argv: list[str]) -> list[str]:
        """A program of the toolchain with its arguments, run where this target's clang runs."""
        return ["wsl.exe", "-d", WSL_DISTRO, "--exec", *argv] if self.via_wsl else argv

    def path(self, p: Path | str) -> str:
        return win_to_wsl(p) if self.via_wsl else str(p)

    def stale(self, src: Path, o: Path, flags_key: str) -> bool:
        stamp = o.with_suffix(".key")
        if not o.is_file() or not stamp.is_file() or stamp.read_text(encoding="utf-8") != flags_key:
            return True
        t = o.stat().st_mtime
        d = o.with_suffix(".d")
        if not d.is_file():
            return True
        # "target: deps", continued with backslash-newline; a space inside a path is written "\ "; a Windows target
        # has a drive colon of its own, so the separator is ": "
        text = d.read_text(encoding="utf-8", errors="replace").replace("\\\n", " ").replace("\\ ", "\0")
        for dep in dependencies(text, self.via_wsl):
            dp = Path(dep)
            if not dp.is_file() or dp.stat().st_mtime > t:
                return True
        return src.stat().st_mtime > t

    def compile(self, src: Path, o: Path, flags: list[str]) -> None:
        signature = " ".join([self.clang, *flags])
        if self.identity:
            signature += "\0" + self.identity
        key = hashlib.sha256(signature.encode()).hexdigest()
        if not self.stale(src, o, key):
            self.cached += 1
            return
        o.parent.mkdir(parents=True, exist_ok=True)
        # the key goes first: an object left by a compile that did not end is never taken for a current one
        o.with_suffix(".key").unlink(missing_ok=True)
        args = [*flags, "-MMD", "-MF", self.path(o.with_suffix(".d")), "-c", self.path(src), "-o", self.path(o)]
        r = subprocess.run(self.cmd(args), capture_output=True, text=True, encoding="utf-8", errors="replace",
                           check=False, cwd=ROOT)  # fmt: skip
        if r.returncode:
            self.errors.append(f"{shown(src)}:\n{r.stderr[-3000:]}")
            return
        if r.stderr.strip():
            print(r.stderr.rstrip(), flush=True)
        o.with_suffix(".key").write_text(key, encoding="utf-8")
        self.compiled += 1

    def _unit(self, u: tuple[Path, Path, list[str]]) -> None:
        self.compile(*u)
        if self.progress:
            with self._lock:
                self._done += 1
                done = self._done
            self.progress(done, self._total)

    def run(self, units: list[tuple[Path, Path, list[str]]]) -> None:
        # the biggest sources first, so the longest compiles start early
        units = sorted(units, key=lambda u: -u[0].stat().st_size)
        self._done, self._total = 0, len(units)
        with ThreadPoolExecutor(self.jobs) as pool:
            list(pool.map(self._unit, units))


def dependencies(text: str, via_wsl: bool = False) -> list[str]:
    """The files a dependency file's text names after its target (spaces inside a path already made "\\0")."""
    out = []
    for dep in (p.replace("\0", " ") for p in text.split(": ", 1)[-1].split()):
        if via_wsl and dep.startswith("/mnt/"):
            dep = f"{dep[5]}:{dep[6:]}"
        out.append(dep)
    return out
