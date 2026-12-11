"""The NRO's part of a game build: find the captured NRO, capture it when it is missing, lift it into its slot.

Why: the real game is an NRO that `main` builds at run time and hands to nn::ro (docs/dev/reference/nro-capture.md).
Setup therefore runs in this order: build without the NRO, boot once until ldr:ro captures it (the process ends
there), lift it with recomp/gen.py into its reserved slot, build again with it. tools/build/build.py calls these
steps for a checkout (build/game/<version>, build/generated/<version>), the installer's capture and lift steps
(tools/setup/steps/) for an installation's folders; each says what it did on stdout.
doc: docs/dev/reference/nro-module.md#setup-order

Usage: captured_in(game_dir), capture_into(exe, game_dir, timeout), lift(nro, gen); a checkout's: captured(version),
capture(exe, version, timeout), regenerate(version)
"""

from __future__ import annotations

import json
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SLOT = "nro0"   # the layout's NRO slot (recomp/layout.py); the game hands nn::ro one NRO


def shown(p: Path) -> str:
    try:
        return p.relative_to(ROOT).as_posix()
    except ValueError:
        return str(p)


def captured_in(game: Path) -> Path | None:
    """The NRO the capture wrote into a game folder (its nro/capture.json names it), or None. A damaged
    capture.json raises ValueError with what to do."""
    meta = game / "nro" / "capture.json"
    if not meta.is_file():
        return None
    try:
        name = json.loads(meta.read_text(encoding="utf-8"))["file"]
    except (ValueError, KeyError) as e:
        raise ValueError(f"{shown(meta)} is damaged ({e}): delete it and capture again") from e
    nro = meta.parent / name
    return nro if nro.is_file() else None


def capture_command(exe: Path, game: Path, timeout: int, args: tuple[str, ...] = ()) -> list[str]:
    """The capture boot's command line: the runtime's own watchdog ends it after timeout seconds at most."""
    return [str(exe), "--timeout", str(timeout), "--window-focus", "0", "--game-dir", str(game), *args]


def capture_into(exe: Path, game: Path, timeout: int, args: tuple[str, ...] = (), env: dict | None = None,
                 cwd: Path = ROOT) -> tuple[bool, str]:  # fmt: skip
    """Boots the NRO-less program once on a game folder: ldr:ro writes the NRO and capture.json, and the process ends
    with exit 0 (docs/dev/reference/nro-capture.md#the-capture). The run is bounded by the runtime's own watchdog and
    by subprocess's timeout. (captured, what happened: the last lines of the run's output when it failed)."""
    cmd = capture_command(exe, game, timeout, args)
    try:
        r = subprocess.run(cmd, cwd=cwd, capture_output=True, text=True, encoding="utf-8", errors="replace",
                           timeout=timeout + 60, check=False, env=env)  # fmt: skip
    except subprocess.TimeoutExpired:   # subprocess.run kills the process before raising
        return False, f"the capture run did not end within {timeout + 60} s (killed)"
    try:
        nro = captured_in(game)
    except ValueError as e:
        return False, str(e)
    if r.returncode or not nro:
        tail = "\n".join(r.stderr.strip().splitlines()[-4:])
        return False, (f"the capture run ended with exit {r.returncode} and no NRO (docs/dev/reference/build.md lists "
                       f"the exit codes):\n{tail}")  # fmt: skip
    return True, f"captured {shown(nro)}"


def lift(nro: Path, gen: Path, python: str = sys.executable) -> bool:
    """Lifts an NRO into the NRO slot of a generated folder (recomp/gen.py --module); its output goes to ours."""
    r = subprocess.run([python, str(ROOT / "recomp" / "gen.py"), "--module", str(nro), "--name", SLOT, "--out",
                        str(gen)], cwd=ROOT, check=False)  # fmt: skip
    return r.returncode == 0


# --- a checkout's build (tools/build/build.py, tools/gate.py): build/game/<version>, build/generated/<version> -------
def captured(version: str) -> Path | None:
    """The NRO the capture wrote for this game build (build/game/<version>/nro/capture.json names it), or None."""
    try:
        return captured_in(ROOT / "build" / "game" / version)
    except ValueError as e:
        raise SystemExit(f"build: {e}") from e


def capture(exe: Path, version: str, timeout: int) -> bool:
    print(f"build: no captured NRO for {version}: booting {shown(exe)} once to capture it", flush=True)
    ok, what = capture_into(exe, ROOT / "build" / "game" / version, timeout)
    print(f"build: {what}", flush=True)
    return ok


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
    return lift(nro, gen)
