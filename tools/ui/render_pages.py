"""Draws the settings menu's pages and the controller applet's screens for the docs, and the golden picture of the
menu's self-test, with the runtime's own CPU rasteriser: `mtf-recomp --ui-render=DIR` writes them uncompressed into
build/ui-render; this script then writes compressed copies into docs/images (the pages scaled to 1280 x 720, the golden
picture pixel for pixel).

Why: the docs show the menu as it is drawn, without anything of the game (the backdrop is a plain gradient); the
self-test `ui-golden` compares the scene drawn now with docs/images/ui-golden.png. The performance monitor's pictures
come the same way (perf-*.png: its levels over a court drawn of plain shapes, cut to the window's top right quarter at
full size so its text stays readable, its right half for Dev; perf-over-menu.png like a menu page), and its golden
picture perf-golden.png
for the self-test `perf-golden` (docs/dev/reference/perf-monitor.md#how-to-test-it).

How: build the runtime first (tools/build/build.py, with or without the game). Then:
  uv run python tools/ui/render_pages.py            # the pages: docs/images/menu-*.png, applet-*.png
  uv run python tools/ui/render_pages.py --golden   # also replace docs/images/ui-golden.png and perf-golden.png
                                                    # (a deliberate change of the drawing: look at them first)
doc: docs/dev/reference/ui.md#the-cpu-rasteriser
"""

from __future__ import annotations

import argparse
import shutil
import subprocess
import sys
from pathlib import Path

from PIL import Image

ROOT = Path(__file__).resolve().parents[2]
PAGE_SIZE = (1280, 720)
PERF_MODES = ("fps", "frametime", "graph", "breakdown", "dev")
QUARTER = (960, 0, 1920, 540)   # the top right quarter of a 1920 x 1080 picture: where the monitor's pictures sit
HALF = (960, 0, 1920, 1080)     # the right half: Dev's column is taller than a quarter
GOLDEN = ("ui-golden.png", "perf-golden.png")


def runtime_exe() -> Path | None:
    """The newest runtime build of either variant: the game's executable or the self-test one."""
    names = ("mtf-recomp.exe", "mtf-recomp-selftest.exe", "mtf-recomp", "mtf-recomp-selftest")
    found = [p for v in ("avx2", "noavx2") for n in names if (p := ROOT / "build" / "bin" / v / n).is_file()]
    return max(found, key=lambda p: p.stat().st_mtime) if found else None


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--golden", action="store_true", help="also replace the golden pictures (ui-, perf-golden.png)")
    ap.add_argument("--out", default=str(ROOT / "docs" / "images"), help="where the compressed pictures go")
    args = ap.parse_args(argv)
    exe = runtime_exe()
    if not exe:
        print("render_pages: no runtime built: run tools/build/build.py first", file=sys.stderr)
        return 1
    raw = ROOT / "build" / "ui-render"
    shutil.rmtree(raw, ignore_errors=True)
    # the runtime has no run limit by default: this one ends in seconds, 120 s bounds a draw that never ends
    r = subprocess.run([str(exe), f"--ui-render={raw}", "--timeout", "120"], cwd=ROOT, check=False)
    if r.returncode:
        print(f"render_pages: {exe.name} --ui-render failed (exit {r.returncode}): its log says why", file=sys.stderr)
        return 1
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    n = 0
    for png in [*sorted(raw.glob("menu-*.png")), *sorted(raw.glob("applet-*.png")), raw / "perf-over-menu.png"]:
        with Image.open(png) as im:
            im.convert("RGB").resize(PAGE_SIZE, Image.Resampling.LANCZOS).save(out / png.name, optimize=True)
        n += 1
    for mode in PERF_MODES:
        with Image.open(raw / f"perf-{mode}.png") as im:
            im.convert("RGB").crop(HALF if mode == "dev" else QUARTER).save(out / f"perf-{mode}.png", optimize=True)
        n += 1
    for name in GOLDEN if args.golden else ():
        with Image.open(raw / name) as im:
            im.convert("RGB").save(out / name, optimize=True)
        n += 1
    print(f"render_pages: {n} pictures in {out}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
