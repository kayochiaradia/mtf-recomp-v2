"""The runtime's execution profile (PGO): the flags of the training build and of a build that uses the profile, and the
merge of a training's raw files into the stored one, tools/build/runtime.proftext.

Why: with a record of which functions and branches of runtime/ ran while the game was played, clang lays the hot paths
out straight and inlines the hot calls. Only our own C is measured: the generated game code, the synthetic guest,
third-party code, the self-tests and the start-up CPU check are never instrumented nor compiled with a profile, and the
merge refuses a file that names anything else. It is stored as text (LLVM's text profile without its comments,
sorted by name): a diff can be read, tools/git/check_content.py takes it, and each build turns it into its own LLVM's
binary form, so another clang version (Linux's) can read it too.
The way of working is SavageWindRecomp's (MIT; Makefile PGO=gen/use, tools/pgo/README.md), the code ours.
doc: docs/dev/reference/build.md#the-profile

Usage: from tools/build/build.py (--pgo-train, --pgo-merge [FILE...], --no-pgo). A developer's tool: a release ships
the compiled runtime, neither this file nor the profile.
"""

from __future__ import annotations

import hashlib
import os
import re
import subprocess
from pathlib import Path

from objects import ROOT, Builder

STORED = ROOT / "tools" / "build" / "runtime.proftext"
WORK = ROOT / "build" / "pgo"
RAW = WORK / "raw"               # what the training program writes, one file per process
MAX_BYTES = 2 * 1024 * 1024      # tools/git/check_content.py's limit for a file of the repository
TRAIN, OFF = "-pgotrain", "-nopgo"   # what the two other builds add to their folders' and programs' names
# Runtime sources compiled without instrumentation or profile: the self-tests, third-party code (stb_truetype), and
# the CPU check, which runs before everything (cpucheck.c has its own flags in build.py)
UNPROFILED = ("tests/", "ui/ui_stb.c", "app/cpucheck.c")

# A static function is "file.c:name" in a profile (";" from LLVM's other instrumentation), any other its name
NAME = re.compile(r"(?:[\w.+-]+[:;])?[A-Za-z_][\w.$]*")
GENERATED = re.compile(r"(?:^|[:;])(?:f|fb)_?[0-9a-f]{9,}")   # recomp/gen.py's functions: f_<guest address>

Record = tuple[str, int, list[int]]   # (function, hash of its control flow, counters)


class PgoError(Exception):
    """A profile that cannot be made or used; the text says what to do."""


def suffix(train: bool, off: bool) -> str:
    return TRAIN if train else OFF if off else ""


def profiled(rel: str) -> bool:
    """Whether a runtime source (its path under runtime/) is instrumented and compiled with the profile."""
    return not rel.startswith(UNPROFILED)


def train_flags(b: Builder) -> list[str]:
    """The compile flags of the training build. Atomic counters: many threads run this code. No value profiling: it
    would record the targets of indirect calls (generated functions among them) in lists that are not thread-safe."""
    return [link_flag(b), "-fprofile-update=atomic", "-mllvm", "-enable-value-profiling=false", "-DMTF_PGO_TRAIN=1"]


def link_flag(b: Builder) -> str:
    """Instruments (compile) or adds compiler-rt's profile runtime (link); the file's name holds the process id, so
    a restart from the settings menu does not write over the first run's. LLVM_PROFILE_FILE wins over it."""
    return f"-fprofile-instr-generate={b.path(RAW)}/runtime-%p.profraw"


def tool(b: Builder) -> list[str] | None:
    """llvm-profdata of this target's clang (it must read and write that clang's format), None without one."""
    name = "llvm-profdata" + (".exe" if os.name == "nt" and not b.via_wsl else "")
    beside = Path(b.clang).parent / name
    if not b.via_wsl and beside.is_file():
        return [str(beside)]
    r = subprocess.run(b.cmd(["-print-prog-name=llvm-profdata"]), capture_output=True, text=True, check=False)
    named = r.stdout.strip() if r.returncode == 0 else ""
    if not named:
        return None
    if b.via_wsl:
        ok = subprocess.run(b.tool(["test", "-x", named]), capture_output=True, check=False).returncode == 0
    else:
        named = next((c for c in (named, f"{named}.exe") if Path(c).is_file()), "")
        ok = bool(named)
    return [named] if ok else None


def run_tool(b: Builder, exe: list[str], args: list[str]) -> str:
    """Runs llvm-profdata; what it said (its warnings), PgoError when it failed."""
    r = subprocess.run(b.tool([*exe, *args]), capture_output=True, text=True, encoding="utf-8", errors="replace",
                       check=False)  # fmt: skip
    if r.returncode:
        raise PgoError(f"llvm-profdata failed: {r.stderr.strip()[-1500:]}")
    return r.stderr.strip()


def use_flags(b: Builder, stored: Path = STORED, work: Path = WORK) -> list[str]:
    """The compile flags of a build with the stored profile, [] when there is none. The binary profile's name holds
    the hash of the text and of the tool, so another profile changes every object's flags hash and rebuilds it.
    A function changed since the training keeps its old counts out and is compiled as without a profile, silently."""
    if not stored.is_file():
        return []
    exe = tool(b)
    if not exe:
        print(f"build: no llvm-profdata beside {b.clang}: the runtime is compiled without its profile (Ubuntu: apt "
              "install llvm)", flush=True)  # fmt: skip
        return []
    text = stored.read_bytes().replace(b"\r\n", b"\n")
    key = hashlib.sha256(text + b"\0" + " ".join([b.clang, *exe]).encode()).hexdigest()[:16]
    out = work / f"runtime-{key}.profdata"
    if not out.is_file():
        work.mkdir(parents=True, exist_ok=True)
        tmp = out.with_suffix(".tmp")
        run_tool(b, exe, ["merge", "-o", b.path(tmp), b.path(stored)])
        os.replace(tmp, out)
    print(f"build: the runtime uses the profile {stored.name} ({key})", flush=True)
    return [f"-fprofile-instr-use={b.path(out)}", "-Wno-profile-instr-out-of-date", "-Wno-profile-instr-unprofiled"]


def parse(text: str) -> tuple[list[str], list[Record]]:
    """An LLVM text profile as its header lines (":...") and its records."""
    lines = [s for s in (x.strip() for x in text.splitlines()) if s and not s.startswith("#")]
    head = [s for s in lines if s.startswith(":")]
    it = iter(s for s in lines if not s.startswith(":"))
    out = []
    try:
        for name in it:
            func_hash, n = int(next(it), 0), int(next(it))
            out.append((name, func_hash, [int(next(it)) for _ in range(n)]))
    except (StopIteration, ValueError):
        raise PgoError("the merged profile is not the text format this tool reads (functions and counters only)") \
            from None
    return head, out


def check_names(records: list[Record]) -> None:
    """PgoError when a record is not one of our own functions': a generated one, or a name that holds a path."""
    bad = [n for n, _h, _c in records if GENERATED.search(n) or not NAME.fullmatch(n)]
    if bad:
        raise PgoError(f"the profile names {len(bad)} functions that are not the runtime's: {', '.join(bad[:5])}")


def to_text(head: list[str], records: list[Record]) -> str:
    """The stored form: the records sorted, one item a line, a blank line between records."""
    body = ("\n".join([name, str(h), str(len(c)), *map(str, c)]) for name, h, c in sorted(records))
    return "\n".join(head + [""] * bool(head)) + "\n\n".join(body) + "\n"


def raw_files(program: Path) -> list[Path]:
    """The raw files of the current training program: those older than it came from another build of it."""
    born = program.stat().st_mtime if program.is_file() else 0
    files = sorted(RAW.glob("*.profraw"))
    fresh = [f for f in files if f.stat().st_mtime >= born]
    if len(fresh) < len(files):
        print(f"pgo: {len(files) - len(fresh)} raw files older than {program.name} left out", flush=True)
    return fresh


def merge(b: Builder, files: list[Path], stored: Path = STORED, work: Path = WORK) -> None:
    """Replaces the stored profile by the merge of files (raw, or profdata). Not added to the old one: SavageWindRecomp
    measured a merge of an old and a new profile slower than the new one alone. Functions that never ran are left
    out (-sparse): they compile as without a profile instead of as cold code, so an option or a controller the
    training did not use is not made slower."""
    lack = [str(f) for f in files if not f.is_file()]
    if lack:
        raise PgoError(f"no such file: {', '.join(lack)}")
    files = [f for f in files if f.stat().st_size]
    if not files:
        raise PgoError(f"nothing to merge: run the --pgo-train program and end it normally; it writes {RAW}")
    exe = tool(b)
    if not exe:
        raise PgoError(f"no llvm-profdata beside {b.clang}: use the clang the training program was built with")
    work.mkdir(parents=True, exist_ok=True)
    out = work / "merged.proftext"
    said = run_tool(b, exe, ["merge", "-sparse", "-text", "-o", b.path(out), *(b.path(f) for f in files)])
    if said:
        print(said, flush=True)
    head, records = parse(out.read_text(encoding="utf-8"))
    if not any(any(c) for _n, _h, c in records):
        raise PgoError("no function ran in these files: nothing is stored")
    check_names(records)
    text = to_text(head, records)
    if len(text) > MAX_BYTES:
        out.write_text(text, encoding="utf-8", newline="\n")
        raise PgoError(f"{out} is {len(text)} bytes, over the {MAX_BYTES} a file of the repository may have")
    stored.write_text(text, encoding="utf-8", newline="\n")
    print(f"pgo: {len(files)} files merged: {len(records)} functions, {sum(len(c) for _n, _h, c in records)} counters, "
          f"{len(text)} bytes in {stored}", flush=True)  # fmt: skip
