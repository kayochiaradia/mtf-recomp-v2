"""Refuse files that look like game content, console files or generated output.

Why: this project must never hold anything of the game (code, assets, keys, dumps, shaders, screenshots). Rules
live in AGENTS.md; this is the mechanical check behind them, run by the `pre-commit` hook on staged files and by
`tools/gate.py` on every file of the index. Adapted from mkw-recomp's `tools/git/pre-commit` (MIT, see
THIRD_PARTY_NOTICES.md): its blocked-extension list, rewritten in Python so it also looks at file contents and size
(the extension alone is trivially renamed away) and can be unit-tested.

A file is refused when it is:
  - under `build/` (generated from the player's copy);
  - a console or container file by extension (.nso .nro .nca .nsp .xci .nup .nsz .xcz .keys .bfsha .bntx .bnsh .spv
    .zs) or by ExeFS name (`main`, `sdk`, `subsdk0`..., `rtld`);
  - a console or container file by magic (NSO0, NRO0 at 0x10, PFS0, HFS0, XCI `HEAD` at 0x100, NCA3/NCA2 at 0x200,
    BNSH, SPIR-V);
  - output of the generator: its first bytes carry the generated-file marker (recomp/layout.py GENERATED_MARKER,
    which every file recomp/gen.py and tools/cpu write from the game's code starts with), wherever it was copied to;
  - larger than 2 MiB (no legitimate source file is; a dump or a capture is);
  - a PNG outside `docs/images/` (game screenshots are the usual accident).

Run: uv run python tools/git/check_content.py          # staged files (what the hook does)
     uv run python tools/git/check_content.py --all    # every file in the index (tracked + staged)
Exit status 0 when clean, 1 when something is refused (each reason is printed), 2 on a git error.
"""

from __future__ import annotations

import argparse
import subprocess
import sys
from collections.abc import Iterable, Iterator
from pathlib import PurePosixPath

MAX_BYTES = 2 * 1024 * 1024  # 2 MiB
HEAD_BYTES = 0x210  # enough for the deepest magic checked (NCA at 0x200)

BLOCKED_SUFFIXES = frozenset(
    ".nso .nro .nca .nsp .xci .nup .nsz .xcz .keys .bfsha .bntx .bnsh .spv .zs".split()
)
# ExeFS file names; an extensionless file called `main` in this repo is never ours.
BLOCKED_NAMES = frozenset({"main", "sdk", "rtld", "main.npdm"} | {f"subsdk{i}" for i in range(10)})
# (offset, magic, what). SPIR-V is checked in both byte orders.
MAGICS: tuple[tuple[int, bytes, str], ...] = (
    (0x00, b"NSO0", "NSO executable"),
    (0x10, b"NRO0", "NRO executable"),
    (0x00, b"PFS0", "PFS0 container (NSP / .nup)"),
    (0x00, b"HFS0", "HFS0 container (XCI partition)"),
    (0x100, b"HEAD", "XCI cartridge image"),
    (0x200, b"NCA3", "NCA content archive"),
    (0x200, b"NCA2", "NCA content archive"),
    (0x00, b"BNSH", "BNSH shader binary"),
    (0x00, b"\x03\x02\x23\x07", "SPIR-V binary"),
    (0x00, b"\x07\x23\x02\x03", "SPIR-V binary (big endian)"),
)
PNG_HOME = PurePosixPath("docs/images")
# The marker of recomp/layout.py, spelled in two parts so this file does not carry it (tests/test_check_content.py
# checks the two agree).
# doc: docs/dev/reference/layout.md#the-generated-file-marker
GENERATED_MARKER = b"MTF_RECOMP_" + b"GENERATED_FROM_GAME_CODE"


def check_file(path: str, head: bytes, size: int) -> list[str]:
    """Reasons to refuse the file `path` (repo-relative, any slashes); `head` is its first bytes. Empty when fine."""
    p = PurePosixPath(path.replace("\\", "/"))
    low = PurePosixPath(str(p).lower())
    reasons: list[str] = []
    if p.parts and p.parts[0].lower() == "build":
        reasons.append("under build/ (generated from the player's copy)")
    if low.suffix in BLOCKED_SUFFIXES:
        reasons.append(f"console or container extension {low.suffix}")
    if low.name in BLOCKED_NAMES:
        reasons.append(f"ExeFS file name {low.name}")
    for offset, magic, what in MAGICS:
        if head[offset : offset + len(magic)] == magic:
            reasons.append(f"content is a {what}")
    if GENERATED_MARKER in head:
        reasons.append("generated from the game's code (carries the generated-file marker)")
    if size > MAX_BYTES:
        reasons.append(f"{size} bytes, over the {MAX_BYTES} limit")
    if low.suffix == ".png" and PNG_HOME not in p.parents:
        reasons.append("PNG outside docs/images/")
    return reasons


def git(args: list[str], cwd: str, *, text: bool = False) -> bytes | str:
    """Run git; `--literal-pathspecs` so a file name with `*` or `:` is never read as a pathspec."""
    r = subprocess.run(
        ["git", "--literal-pathspecs", *args], cwd=cwd, capture_output=True, text=text, check=False
    )
    if r.returncode != 0:
        err = r.stderr if text else r.stderr.decode("utf-8", "replace")
        raise RuntimeError(f"git {' '.join(args)} failed: {err.strip().splitlines()[0] if err.strip() else ''}")
    return r.stdout


def index_entries(root: str, staged_only: bool) -> list[tuple[str, str]]:
    """(blob hash, path) for the staged files, or for every index entry (tracked + staged)."""
    if staged_only:
        names = git(["diff", "--cached", "--name-only", "-z", "--diff-filter=ACM"], root)
        paths = [n.decode("utf-8", "surrogateescape") for n in names.split(b"\0") if n]
        if not paths:
            return []
    else:
        paths = []
    out: list[tuple[str, str]] = []
    # Chunked: a long pathspec list overflows the Windows command line.
    chunks = [paths[i : i + 100] for i in range(0, len(paths), 100)] if staged_only else [[]]
    for chunk in chunks:
        args = ["ls-files", "-s", "-z", *(["--", *chunk] if chunk else [])]
        for rec in git(args, root).split(b"\0"):
            if not rec:
                continue
            meta, _, name = rec.partition(b"\t")
            mode, blob, _stage = meta.decode().split()
            if mode == "160000":  # submodule pointer, no content here
                continue
            out.append((blob, name.decode("utf-8", "surrogateescape")))
    return out


def blobs(root: str, entries: list[tuple[str, str]]) -> Iterator[tuple[str, bytes, int]]:
    """(path, first HEAD_BYTES, size) read from the index, so what is checked is what would be committed."""
    for i in range(0, len(entries), 200):
        chunk = entries[i : i + 200]
        proc = subprocess.run(
            ["git", "cat-file", "--batch"],
            cwd=root,
            input="".join(f"{blob}\n" for blob, _ in chunk).encode(),
            capture_output=True,
            check=False,
        )
        if proc.returncode != 0:
            raise RuntimeError(f"git cat-file failed: {proc.stderr.decode('utf-8', 'replace').strip()}")
        data, pos = proc.stdout, 0
        for _blob, name in chunk:
            eol = data.index(b"\n", pos)
            header = data[pos:eol].split()
            if len(header) != 3:
                raise RuntimeError(f"git cat-file gave {data[pos:eol]!r} for {name}")
            size = int(header[2])
            start = eol + 1
            yield name, data[start : start + HEAD_BYTES], size
            pos = start + size + 1


def scan(root: str, staged_only: bool) -> dict[str, list[str]]:
    """Map path -> reasons for every refused file."""
    # Outside a work tree `git diff` runs as `--no-index`, which has no `--cached`: its error named an option, not the
    # cause. Both modes now say the same, true thing.
    r = subprocess.run(["git", "rev-parse", "--is-inside-work-tree"], cwd=root, capture_output=True, text=True,
                       check=False)  # fmt: skip
    if r.returncode != 0 or r.stdout.strip() != "true":
        raise RuntimeError(f"{root} is not a git work tree")
    bad: dict[str, list[str]] = {}
    entries = index_entries(root, staged_only)
    for name, head, size in blobs(root, entries):
        reasons = check_file(name, head, size)
        if reasons:
            bad[name] = reasons
    return bad


def main(argv: Iterable[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--all", action="store_true", help="check every file in the index, not only the staged ones")
    ap.add_argument("--root", default=".", help="git work tree to check (default: current folder)")
    args = ap.parse_args(list(argv) if argv is not None else None)
    try:
        bad = scan(args.root, staged_only=not args.all)
    except RuntimeError as e:
        print(f"check_content: {e}", file=sys.stderr)
        return 2
    for name, reasons in sorted(bad.items()):
        print(f"check_content: refused {name}: {'; '.join(reasons)}", file=sys.stderr)
    if bad:
        print("check_content: nothing of the game goes in git (AGENTS.md). Unstage these files.", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
