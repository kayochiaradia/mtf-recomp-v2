"""Checks that the game program's NVN probe and the Unicorn survey write the same NVN tables, byte for byte.

Why: a player's preparation makes build/game/<version>/nvn/procs.tsv and devinfo.tsv with the game program itself
(`mtf-recomp --nvn-probe`, which runs the lifted driver), because a player has no Unicorn; the developer's survey
(tools/survey/nvn_driver.py) reads the same driver in an emulator. Two independent readings agreeing byte for byte is
the evidence that the probe is right (docs/dev/reference/nvn-objects.md#the-probe). The gate runs this when the game
copy, a game build and Unicorn are all here; otherwise it says what is missing and passes.

How: the survey writes into one temporary folder (--out), the probe into another (--nvn-probe=DIR, its log in a third,
no window, a 120 s limit); the two pairs of files are compared, and the first differing line is printed.

Run: uv run python tools/survey/nvn_probe_check.py [--game build/game/1.1.1] [--exe build/bin/avx2/mtf-recomp.exe]
Exit: 0 identical or skipped (the reason printed), 1 different or a run failed.
"""

from __future__ import annotations

import argparse
import importlib.util
import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools" / "cpu"))
import toolchain  # noqa: E402

TABLES = ("procs.tsv", "devinfo.tsv")
# The probe's code: a game build older than any of these does not hold the probe being checked
PROBE_SOURCES = ("runtime/gfx/nvn/nvn_probe.c", "runtime/gfx/nvn/nvn_probe_run.c", "runtime/gfx/nvn/nvn_probe_table.c",
                 "runtime/gfx/nvn/nvn_probe.h", "runtime/gfx/nvn/nvn_probe_int.h", "runtime/core/boot/boot.c",
                 "runtime/platform/win32/plat_win32_watch.c", "runtime/platform/linux/plat_linux_watch.c")


def default_exe() -> Path:
    name = "mtf-recomp" + (".exe" if os.name == "nt" else "")
    return ROOT / "build" / "bin" / (toolchain.BUILD if os.name == "nt" else f"linux-{toolchain.BUILD}") / name


def skip_reason(game: Path, exe: Path) -> str | None:
    """Why the check cannot run here (None: it can)."""
    if not (game / "exefs" / "sdk").is_file():
        return f"no game copy at {game} (tools/prepare/extract.py)"
    if importlib.util.find_spec("unicorn") is None:
        return "Unicorn is missing (uv sync --group dev)"
    if not exe.is_file():
        return f"no game build at {exe} (tools/build/build.py)"
    newest = max((ROOT / p).stat().st_mtime for p in PROBE_SOURCES if (ROOT / p).is_file())
    if exe.stat().st_mtime < newest:
        return f"{exe.name} is older than the probe's sources: build it again (tools/build/build.py) to compare"
    return None


def first_difference(a: bytes, b: bytes) -> str:
    la, lb = a.decode("utf-8", "replace").splitlines(), b.decode("utf-8", "replace").splitlines()
    for i, (x, y) in enumerate(zip(la, lb, strict=False)):
        if x != y:
            return f"line {i + 1}: survey {x!r}, probe {y!r}"
    return f"the survey has {len(la)} lines, the probe {len(lb)}"


def check(game: Path, exe: Path, work: Path) -> list[str]:
    """The differences between the two tables (empty: identical); a run that fails is one difference."""
    survey, probe, logs = work / "survey", work / "probe", work / "logs"
    r = subprocess.run([sys.executable, str(ROOT / "tools" / "survey" / "nvn_driver.py"), "--game", str(game),
                        "--out", str(survey)], cwd=ROOT, capture_output=True, text=True, check=False)  # fmt: skip
    if r.returncode:
        return [f"the survey failed (exit {r.returncode}): {(r.stdout + r.stderr).strip()[-400:]}"]
    r = subprocess.run([str(exe), f"--nvn-probe={probe}", "--game-dir", str(game), "--log-dir", str(logs),
                        "--window-focus", "0", "--timeout", "120"], cwd=ROOT, capture_output=True, text=True,
                       check=False, timeout=180)  # fmt: skip
    if r.returncode:
        return [f"the probe failed (exit {r.returncode}): {(r.stdout + r.stderr).strip()[-400:]} (its log: {logs})"]
    out = []
    for name in TABLES:
        a, b = (survey / name).read_bytes(), (probe / name).read_bytes()
        if a != b:
            out.append(f"{name} differs: {first_difference(a, b)}")
    return out


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--game", default=str(ROOT / "build" / "game" / "1.1.1"), help="the prepared game folder")
    ap.add_argument("--exe", default=str(default_exe()), help="the game program (a game build)")
    args = ap.parse_args(argv)
    game, exe = Path(args.game), Path(args.exe)
    why = skip_reason(game, exe)
    if why:
        print(f"nvn probe check: skipped: {why}")
        return 0
    with tempfile.TemporaryDirectory(prefix="nvn-probe-") as tmp:
        diffs = check(game, exe, Path(tmp))
        for d in diffs:
            print(f"error: nvn probe check: {d}")
        if not diffs:
            lines = [len((Path(tmp) / "probe" / n).read_bytes().splitlines()) for n in TABLES]
            print(f"nvn probe check: the probe's tables are the survey's, byte for byte (procs.tsv {lines[0]} lines, "
                  f"devinfo.tsv {lines[1]} lines)")
    return 1 if diffs else 0


if __name__ == "__main__":
    raise SystemExit(main())
