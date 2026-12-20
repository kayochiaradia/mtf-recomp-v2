"""How fast each decoding model makes the translation: the project's own table (sm86/table/) against a developer's
specification, on the same shaders with the same worker count, runs alternated so neither profits from a warmer cache.

Why: the owner's condition for using the own table always (decision 0010, follow-up 3): no loss and not slower. Per run:
the wall time (worker start and model load included), and summed over the shaders the time of each step the model
takes part in (the model's load in each worker, decode, translate to GLSL). The translation stops at GLSL: compiling
and validating SPIR-V read no model. `--load N` also times the model load alone, N fresh processes per model
alternated: the TOML table against the specification's JSON (the interpreter's start not counted).

Usage: uv run python tools/sm86table/speed.py [--shaders build/shaders-static] [--jobs 12] [--rounds 2] [--load 5]
       [--spec PATH]
Writes build/sm86-table/speed-<folder>.json. Needs a specification (it is one side of the comparison).
"""

from __future__ import annotations

import argparse
import json
import os
import platform
import statistics
import subprocess
import sys
import time
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from sm86.decode import locate  # noqa: E402
from sm86.front.program import ProgramDecoder  # noqa: E402
from sm86.front.store import ShaderStore  # noqa: E402
from sm86.glsl import Options, Unsupported, translate  # noqa: E402

OUT = ROOT / "build" / "sm86-table"
_DEC: ProgramDecoder | None = None
_STORE: ShaderStore | None = None
_LOAD_MS = 0.0
_REPORTED = False


def _init(choice: str, spec: str, shaders: str) -> None:
    global _DEC, _STORE, _LOAD_MS
    t = time.perf_counter()
    _DEC = ProgramDecoder(locate.load_encoding(choice, spec or None))
    _LOAD_MS = (time.perf_counter() - t) * 1000
    _STORE = ShaderStore(shaders)


def one(key: str) -> tuple[int, float | None, float, float, str]:
    """(worker pid, its model load in ms the first time it reports, decode ms, translate ms, outcome)."""
    global _REPORTED
    assert _DEC is not None and _STORE is not None
    load = None if _REPORTED else _LOAD_MS
    _REPORTED = True
    shader = _STORE.load(key)
    t = time.perf_counter()
    sph, insns, stop = _DEC.program(shader)
    t1 = time.perf_counter()
    if stop is not None:
        return os.getpid(), load, (t1 - t) * 1000, 0.0, "decode"
    try:
        translate(sph, insns, shader.stage, shader.compute_shape, shader.c1, Options(), shader.compute_textures)
        outcome = "ok"
    except Unsupported:
        outcome = "translate"
    return os.getpid(), load, (t1 - t) * 1000, (time.perf_counter() - t1) * 1000, outcome


def run(choice: str, spec: str, shaders: Path, keys: list[str], jobs: int) -> dict:
    t = time.perf_counter()
    with ProcessPoolExecutor(jobs, initializer=_init, initargs=(choice, spec, str(shaders))) as pool:
        rows = list(pool.map(one, keys, chunksize=4))
    wall = time.perf_counter() - t
    loads = [r[1] for r in rows if r[1] is not None]
    return {
        "model": choice,
        "wall_s": round(wall, 2),
        "workers_reporting": len(loads),
        "load_ms_per_worker": {"mean": round(statistics.mean(loads), 1), "max": round(max(loads), 1)},
        "load_s_summed": round(sum(loads) / 1000, 2),
        "decode_s_summed": round(sum(r[2] for r in rows) / 1000, 2),
        "translate_s_summed": round(sum(r[3] for r in rows) / 1000, 2),
        "outcomes": {o: sum(1 for r in rows if r[4] == o) for o in sorted({r[4] for r in rows})},
    }


def load_once(choice: str, spec: str) -> None:
    """In a fresh process: the model's load (imports included) and the decoder over it, in ms."""
    t = time.perf_counter()
    ProgramDecoder(locate.load_encoding(choice, spec or None))
    print(round((time.perf_counter() - t) * 1000, 2))


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--shaders", type=Path, default=ROOT / "build" / "shaders-static")
    ap.add_argument("--spec")
    ap.add_argument("--jobs", type=int, default=12)
    ap.add_argument("--rounds", type=int, default=2, help="runs per model, alternated (own, spec, own, spec...)")
    ap.add_argument("--load", type=int, default=5, help="fresh processes per model timing the load alone (0: none)")
    ap.add_argument("--load-once", nargs=2, metavar=("CHOICE", "SPEC"), help=argparse.SUPPRESS)
    a = ap.parse_args(argv)
    if a.load_once:
        load_once(*a.load_once)
        return 0
    try:
        spec = str(locate.require(a.spec))
    except locate.SpecMissing as e:
        print(f"{e}\nThis comparison needs a specification as its other side.")
        return 2
    keys = ShaderStore(a.shaders).keys()
    if not keys:
        print(f"no shaders in {a.shaders}")
        return 1
    loads: dict[str, list[float]] = {"own": [], "spec": []}
    for _ in range(a.load):
        for choice in ("own", "spec"):
            out = subprocess.run([sys.executable, __file__, "--load-once", choice, spec if choice == "spec" else ""],
                                 capture_output=True, text=True, check=True, cwd=ROOT)  # fmt: skip
            loads[choice].append(float(out.stdout.strip().splitlines()[-1]))
    runs = []
    for i in range(a.rounds):
        for choice in ("own", "spec") if i % 2 == 0 else ("spec", "own"):
            r = run(choice, spec, a.shaders, keys, a.jobs)
            runs.append(r)
            print(json.dumps(r), flush=True)
    summary = {
        "date": time.strftime("%Y-%m-%d %H:%M"),
        "processor": platform.processor(),
        "cpus": os.cpu_count(),
        "jobs": a.jobs,
        "shaders": len(keys),
        "load_alone_ms": {c: {"median": round(statistics.median(v), 1), "min": min(v), "max": max(v), "runs": v}
                          for c, v in loads.items() if v},  # fmt: skip
        "runs": runs,
        "median": {
            c: {k: round(statistics.median(r[k] for r in runs if r["model"] == c), 2)
                for k in ("wall_s", "load_s_summed", "decode_s_summed", "translate_s_summed")}
            for c in ("own", "spec")
        },  # fmt: skip
    }
    OUT.mkdir(parents=True, exist_ok=True)
    path = OUT / f"speed-{a.shaders.name}.json"
    path.write_text(json.dumps(summary, indent=1), encoding="utf-8")
    print(json.dumps({k: summary[k] for k in ("load_alone_ms", "median")}, indent=1))
    print(f"-> {path}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
