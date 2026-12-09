"""The NRO's part of a game build: find the captured NRO, capture it when it is missing, lift it into its slot.

Why: the real game is an NRO that `main` builds at run time and hands to nn::ro (docs/dev/reference/nro-capture.md).
Setup therefore runs in this order: build without the NRO, boot once until ldr:ro captures it (the process ends
there), lift it with recomp/gen.py into its reserved slot, build again with it. tools/build/build.py calls these
steps; each says what it did on stdout.
doc: docs/dev/reference/nro-module.md#setup-order

Usage (from build.py): captured(version), capture(exe, version, timeout), regenerate(version)
"""

from __future__ import annotations

import json
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SLOT = "nro0"   # the layout's NRO slot (recomp/layout.py); the game hands nn::ro one NRO


def captured(version: str) -> Path | None:
    """The NRO the capture wrote for this game build (build/game/<version>/nro/capture.json names it), or None."""
    meta = ROOT / "build" / "game" / version / "nro" / "capture.json"
    if not meta.is_file():
        return None
    try:
        name = json.loads(meta.read_text(encoding="utf-8"))["file"]
    except (ValueError, KeyError) as e:
        where = meta.relative_to(ROOT).as_posix()
        raise SystemExit(f"build: {where} is damaged ({e}): delete it and build again") from e
    nro = meta.parent / name
    return nro if nro.is_file() else None


def capture(exe: Path, version: str, timeout: int) -> bool:
    """Boots the NRO-less build once: ldr:ro writes the NRO and capture.json, and the process ends with exit 0
    (docs/dev/reference/nro-capture.md#the-capture). The run is bounded by the runtime's own watchdog and by
    subprocess's timeout; its log goes to build/logs/."""
    print(f"build: no captured NRO for {version}: booting {exe.relative_to(ROOT).as_posix()} once to capture it",
          flush=True)  # fmt: skip
    game = str(ROOT / "build" / "game" / version)
    cmd = [str(exe), "--timeout", str(timeout), "--window-focus", "0", "--game-dir", game]
    try:
        r = subprocess.run(cmd, cwd=ROOT, capture_output=True, text=True, timeout=timeout + 60, check=False)
    except subprocess.TimeoutExpired:   # subprocess.run kills the process before raising
        print(f"build: the capture run did not end within {timeout + 60} s (killed)")
        return False
    nro = captured(version)
    tail = "\n".join(r.stderr.strip().splitlines()[-4:])
    if r.returncode or not nro:
        print(f"build: the capture run ended with exit {r.returncode} and no NRO (docs/dev/reference/build.md lists "
              f"the exit codes):\n{tail}")  # fmt: skip
        return False
    print(f"build: captured {nro.relative_to(ROOT).as_posix()}", flush=True)
    return True


def regenerate(version: str) -> bool:
    """Lifts the captured NRO into its slot when its generated C is older than the NRO or the generator."""
    nro = captured(version)
    if not nro:
        return True
    gen = ROOT / "build" / "generated" / version
    mark = gen / SLOT / "manifest.json"
    inputs = [nro, *(ROOT / "recomp").glob("*.py")]
    if mark.is_file() and mark.stat().st_mtime >= max(p.stat().st_mtime for p in inputs):
        return True
    print(f"build: lifting {nro.name} into {SLOT} (recomp/gen.py --module)", flush=True)
    r = subprocess.run([sys.executable, "recomp/gen.py", "--module", str(nro), "--name", SLOT, "--out", str(gen)],
                       cwd=ROOT, check=False)  # fmt: skip
    return r.returncode == 0


def lifted(version: str) -> dict[str, str]:
    """{slot: SHA-256 of the file it was lifted from} for the NRO slots that have generated C."""
    gen = ROOT / "build" / "generated" / version
    out = {}
    for mark in gen.glob("nro*/manifest.json"):
        m = json.loads(mark.read_text(encoding="utf-8"))
        if m.get("kind") == "nro" and m.get("file_sha256"):
            out[m["module"]] = m["file_sha256"]
    return out
