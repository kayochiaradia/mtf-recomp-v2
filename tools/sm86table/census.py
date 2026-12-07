"""Census of the game's shaders as the project's own SM86 table (sm86/table/) decodes them, with no specification:
which classes and operand forms the programs use (instructions, programs, stages), which words no class of the table
takes and why (an opcode the table does not have, a value a field's enum does not name, a bit no field describes),
and, per class, the bits the game sets that the class does not describe.

Why: decision 0010's licence line needs the table's coverage measured without the developer's file; this is that
measurement, and the list of what to look up next in the published sources (docs/dev/reference/sm86-table.md#how-to-
test). Words are read from the program code (after the SPH, up to the size the shader's header gives), every 16 bytes.

Usage: uv run python tools/sm86table/census.py [--shaders build/shaders-static] [--jobs 12]
Writes build/sm86-table/census-<folder>.tsv and .json (class rows, then the words no class takes).
"""

from __future__ import annotations

import argparse
import json
import platform
import sys
import time
from collections import Counter, defaultdict
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from sm86.decode.decoder import decode  # noqa: E402
from sm86.decode.table import OwnTable  # noqa: E402
from sm86.front.container import SPH_BYTES  # noqa: E402
from sm86.front.store import ShaderStore  # noqa: E402

OUT = ROOT / "build" / "sm86-table"
JOBS = 12  # the round-2 brief's limit: at most 12 worker processes

_TABLE: OwnTable | None = None
_STORE: ShaderStore | None = None


def _init(shaders: str) -> None:
    global _TABLE, _STORE
    _TABLE, _STORE = OwnTable(), ShaderStore(shaders)


def bits_text(mask: int) -> str:
    """'40..43,90' for a mask (half-open ranges, as the table files write them)."""
    out, b = [], 0
    while mask >> b:
        if mask >> b & 1:
            e = b
            while mask >> e & 1:
                e += 1
            out.append(str(b) if e == b + 1 else f"{b}..{e}")
            b = e
        else:
            b += 1
    return ",".join(out)


def why(table: OwnTable, word: int) -> str:
    """Why no class of the table takes `word`, in the table's own terms."""
    d = decode(table, word)
    if d.status == "unknown-opcode":
        return f"opcode {d.opcode:#x}: no class"
    if d.status == "ambiguous":
        return f"opcode {d.opcode:#x}: several classes ({', '.join(c.name for c in d.matches)})"
    parts = []
    for cls, bad in sorted(d.rejections.items()):
        parts.append(f"{cls}: " + ", ".join(f"{item}={v:#x}" for item, _, v in bad))
    return f"opcode {d.opcode:#x}: " + "; ".join(parts)


def one(key: str) -> tuple[str, str, Counter, dict, Counter]:
    assert _TABLE is not None and _STORE is not None
    shader = _STORE.load(key)
    end = min(len(shader.code), shader.word(0x38) or len(shader.code))
    code = shader.code[SPH_BYTES:end] if shader.has_sph else shader.code[:end]
    classes: Counter = Counter()
    residue: dict[str, Counter] = defaultdict(Counter)
    undecoded: Counter = Counter()
    for pc in range(0, len(code) - 15, 16):
        w = int.from_bytes(code[pc : pc + 16], "little")
        d = decode(_TABLE, w)
        if d.cls is None or d.status != "ok":
            undecoded[why(_TABLE, w)] += 1
            continue
        classes[d.cls.name] += 1
        r = d.unused_residue
        while r:
            low = r & -r
            residue[d.cls.name][low.bit_length() - 1] += 1
            r ^= low
    return key, shader.stage, classes, residue, undecoded


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--shaders", type=Path, default=ROOT / "build" / "shaders")
    ap.add_argument("--jobs", type=int, default=JOBS)
    args = ap.parse_args(argv)
    keys = ShaderStore(args.shaders).keys()
    if not keys:
        print(f"no shaders in {args.shaders}: extract or dump them first (tools/shaders/README.md)")
        return 1
    t = time.perf_counter()
    insns: Counter = Counter()
    programs: Counter = Counter()
    stages: dict[str, set[str]] = defaultdict(set)
    residue: dict[str, Counter] = defaultdict(Counter)
    undecoded: Counter = Counter()
    undecoded_programs: Counter = Counter()
    full = 0
    with ProcessPoolExecutor(min(args.jobs, JOBS), initializer=_init, initargs=(str(args.shaders),)) as pool:
        for _key, stage, classes, res, und in pool.map(one, keys, chunksize=16):
            for c, n in classes.items():
                insns[c] += n
                programs[c] += 1
                stages[c].add(stage)
            for c, bits in res.items():
                residue[c].update(bits)
            undecoded.update(und)
            for reason in und:
                undecoded_programs[reason] += 1
            full += not und
    secs = time.perf_counter() - t
    OUT.mkdir(parents=True, exist_ok=True)
    stem = f"census-{args.shaders.name}"
    with (OUT / f"{stem}.tsv").open("w", encoding="utf-8", newline="\n") as f:
        f.write("class\tinstructions\tprograms\tstages\tbits set outside the class's fields (bit:instructions)\n")
        for c, n in insns.most_common():
            res = " ".join(f"{b}:{k}" for b, k in sorted(residue[c].items()))
            f.write(f"{c}\t{n}\t{programs[c]}\t{','.join(sorted(stages[c]))}\t{res}\n")
        f.write("\nnot decoded\tinstructions\tprograms\n")
        for reason, n in undecoded.most_common():
            f.write(f"{reason}\t{n}\t{undecoded_programs[reason]}\n")
    summary = {
        "date": time.strftime("%Y-%m-%d %H:%M"),
        "machine": f"{platform.node()} {platform.processor()}",
        "jobs": min(args.jobs, JOBS),
        "seconds": round(secs, 1),
        "shaders": len(keys),
        "shaders_every_word_decoded": full,
        "instructions": sum(insns.values()) + sum(undecoded.values()),
        "instructions_decoded": sum(insns.values()),
        "instructions_not_decoded": sum(undecoded.values()),
        "classes_used": len(insns),
        "classes_in_table": len(OwnTable().classes),
        "classes_with_bits_outside_fields": sorted(c for c in residue if residue[c]),
        # words whose opcode has a class but which no class takes (an unknown modifier, a value outside an enum)
        "instructions_refused_by_their_classes": sum(n for r, n in undecoded.items() if not r.endswith(": no class")),
    }
    (OUT / f"{stem}.json").write_text(json.dumps(summary, indent=1), encoding="utf-8")
    print(json.dumps(summary, indent=1))
    print(f"-> {OUT / stem}.tsv / .json")
    if summary["instructions_refused_by_their_classes"] or summary["classes_with_bits_outside_fields"]:
        print("FAIL: a row of the table does not take every word of its opcode; the reasons are in the .tsv")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
