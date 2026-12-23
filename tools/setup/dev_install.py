"""Assembles an installation folder from a checkout's build outputs, as a release would leave it before its first
preparation: the marker, the runtime kit, the fonts, the pipeline list and the files beside the program (SDL3.dll,
libusb's, renhdrum.dll on Windows). No program (the preparation links it), nothing of the game.

Why: the step runner prepares installations; a developer needs one to run it on without the release packager,
tools/release/make_release.py (which this is not: it copies no Python, no clang and no shaderc, so the runner it is
used with runs from the checkout and finds those tools there or through MTF_CLANG and the SDK's variables).
doc: docs/dev/reference/setup-steps.md#trying-it-from-a-checkout

Usage: uv run python tools/setup/dev_install.py FOLDER [--target windows|linux] [--force]
  FOLDER   a new or empty folder (a space and any Unicode character in its path are fine)
  --force  fill a folder that is not empty (what is there and is not copied stays)
Then: uv run python tools/setup/run.py --install FOLDER --game COPY
Exit 0 when the folder is ready, 2 when a build output is missing (the message says which and how to make it).
"""

from __future__ import annotations

import argparse
import shutil
import sys
from pathlib import Path

sys.path[0] = str(Path(__file__).resolve().parents[2])

from tools.setup.layout import MARKER, this_target  # noqa: E402
from tools.setup.toolbox import CODE_ROOT  # noqa: E402

MARKER_TEXT = ("This folder is an installation of mtf-recomp: the program finds its folders by this file "
               "(docs/dev/reference/install-folders.md). Do not delete it.\n")  # fmt: skip
BESIDE = ("SDL3.dll", "libusb-1.0.dll", "libusb-1.0.LICENSE.txt", "renhdrum.dll")   # Windows only, when built


def sources(target: str) -> tuple[list[tuple[Path, str]], list[str]]:
    """([(build output, name in the installation)], [what is missing, with how to make it])."""
    b = CODE_ROOT / "build"
    kit = b / "lib" / f"{target}-avx2"
    bin_dir = b / "bin" / ("avx2" if target == "windows" else "linux-avx2")
    out = [(kit, "kit"), (b / "fonts", "fonts"),
           (CODE_ROOT / "assets" / "pipeline-states" / "pipeline-states.txt", "pipeline-states.txt")]  # fmt: skip
    if target == "windows":
        out += [(bin_dir / n, n) for n in BESIDE if (bin_dir / n).is_file() or n == "SDL3.dll"]
    missing = [f"{p} (tools/build/build.py makes it)" for p, _ in out if not p.exists()]
    if not (kit / "kit.json").is_file() and kit.exists():
        missing.append(f"{kit / 'kit.json'} (tools/build/build.py makes the kit)")
    return out, missing


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("folder", type=Path)
    ap.add_argument("--target", choices=("windows", "linux"), default=this_target())
    ap.add_argument("--force", action="store_true")
    a = ap.parse_args(argv)
    dest = a.folder.absolute()
    if dest.exists() and any(dest.iterdir()) and not a.force:
        print(f"dev_install: {dest} is not empty (--force fills it anyway)", file=sys.stderr)
        return 2
    if CODE_ROOT in (dest, *dest.parents):
        print(f"dev_install: {dest} is inside the checkout: an installation must not be (its marker would make the "
              "checkout's programs installations)", file=sys.stderr)  # fmt: skip
        return 2
    items, missing = sources(a.target)
    if missing:
        print("dev_install: missing build outputs:\n  " + "\n  ".join(missing), file=sys.stderr)
        return 2
    dest.mkdir(parents=True, exist_ok=True)
    for src, name in items:
        to = dest / name
        if src.is_dir():
            shutil.copytree(src, to, dirs_exist_ok=True)
        else:
            shutil.copy2(src, to)
    (dest / MARKER).write_text(MARKER_TEXT, encoding="utf-8")
    print(f"dev_install: {dest} holds {', '.join(n for _, n in items)} and {MARKER}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
