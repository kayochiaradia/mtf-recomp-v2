"""The shader inventory: reads the shaders a run dumped (`--shader-dump`, `<shader-dir>/<key>.ctl` and `.code`), checks
each, and prints statistics.

Why: phase 5b translates these shaders (SM86 code) to SPIR-V; this tells how many there are, of which stages and
sizes, before any translation, and checks that every file is what the runtime says it is
(docs/dev/reference/nvn-objects.md#programs).

Each shader is two files named by its key: the control section (0xd8 bytes, magic 0x98761234 at 0, code size at
0x44, stage at 0x56 as u16) and the code as the runtime kept it (cut where the game's padding starts). The key is the
SHA-256 of the control section followed by the code; a file whose name is not its key is reported as damaged. A
graphics stage's code starts with a 0x80-byte shader program header (SPH); the instructions are 16 bytes each.

Run: uv run python tools/gfx/shader_stats.py [dir] [--json] [--list]   (dir defaults to build/shaders)
The dumped shaders are the game's: they stay under build/.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import statistics
import struct
import sys
from collections import Counter
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from sm86.front.container import (  # noqa: E402  (the root is put on the path just above)
    CONTROL_BYTES,
    CONTROL_MAGIC,
    INSN_BYTES,
    SPH_BYTES,
    STAGES,
    sph_stage,
)


def read_shader(ctl_path: Path) -> dict:
    """One shader: its key, stage, sizes and problems (an empty list when it checks out)."""
    key = ctl_path.stem
    code_path = ctl_path.with_suffix(".code")
    problems: list[str] = []
    control = ctl_path.read_bytes()
    code = code_path.read_bytes() if code_path.exists() else b""
    if not code_path.exists():
        problems.append("no .code file")
    if len(control) != CONTROL_BYTES:
        problems.append(f"control section of {len(control)} bytes, not {CONTROL_BYTES}")
        return {"key": key, "stage": -1, "stage_name": "?", "code": len(code), "declared": 0, "sph": False,
                "insns": 0, "problems": problems}
    magic, declared = struct.unpack_from("<I", control)[0], struct.unpack_from("<I", control, 0x44)[0]
    stage = struct.unpack_from("<H", control, 0x56)[0]
    if magic != CONTROL_MAGIC:
        problems.append(f"control magic {magic:#x}")
    if hashlib.sha256(control + code).hexdigest() != key:
        problems.append("the name is not the SHA-256 of control section + code")
    if len(code) > declared:
        problems.append(f"code of {len(code)} bytes, more than the {declared} the control section declares")
    sph = sph_stage(code) >= 0
    body = len(code) - (SPH_BYTES if sph else 0)
    if body % INSN_BYTES:
        problems.append(f"code body of {body} bytes is not whole 16-byte instructions")
    return {"key": key, "stage": stage, "stage_name": STAGES[stage] if stage < len(STAGES) else str(stage),
            "code": len(code), "declared": declared, "sph": sph, "insns": max(body, 0) // INSN_BYTES,
            "problems": problems}


def inventory(folder: Path) -> dict:
    """Every shader of a dump folder and the totals."""
    shaders = [read_shader(p) for p in sorted(folder.glob("*.ctl"))]
    orphans = sorted(p.name for p in folder.glob("*.code") if not p.with_suffix(".ctl").exists())
    sizes = [s["insns"] for s in shaders]
    return {
        "folder": str(folder),
        "shaders": len(shaders),
        "by_stage": dict(sorted(Counter(s["stage_name"] for s in shaders).items())),
        "with_sph": sum(1 for s in shaders if s["sph"]),
        "instructions": {
            "total": sum(sizes),
            "min": min(sizes, default=0),
            "median": statistics.median(sizes) if sizes else 0,
            "max": max(sizes, default=0),
        },
        "code_bytes": sum(s["code"] for s in shaders),
        "damaged": [{"key": s["key"], "problems": s["problems"]} for s in shaders if s["problems"]],
        "orphan_code_files": orphans,
        "list": shaders,
    }


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("dir", nargs="?", default="build/shaders")
    ap.add_argument("--json", action="store_true", help="print the inventory as JSON")
    ap.add_argument("--list", action="store_true", help="one line per shader")
    a = ap.parse_args(argv)
    folder = Path(a.dir)
    if not folder.is_dir():
        print(f"shader_stats: {folder} is not a folder (run the game with --shader-dump 1)", file=sys.stderr)
        return 2
    inv = inventory(folder)
    if a.json:
        print(json.dumps(inv if a.list else {k: v for k, v in inv.items() if k != "list"}, indent=1))
        return 1 if inv["damaged"] or inv["orphan_code_files"] else 0
    i = inv["instructions"]
    print(f"{inv['shaders']} shaders in {folder}: " + ", ".join(f"{n} {k}" for k, v in inv["by_stage"].items()
                                                              for n in [v]))
    print(f"instructions (16 bytes each, after the header): total {i['total']}, min {i['min']}, median "
          f"{i['median']}, max {i['max']}; {inv['code_bytes']} code bytes; {inv['with_sph']} with a program header")
    if a.list:
        for s in inv["list"]:
            print(f"  {s['key'][:16]}  {s['stage_name']:<12} {s['insns']:>6} insns  {s['code']:>7} bytes")
    for d in inv["damaged"]:
        print(f"damaged: {d['key']}: {'; '.join(d['problems'])}")
    for o in inv["orphan_code_files"]:
        print(f"damaged: {o}: no control section")
    return 1 if inv["damaged"] or inv["orphan_code_files"] else 0


if __name__ == "__main__":
    sys.exit(main())
