"""Which opcodes the game's shaders use, read from the raw bits with no encoding table at all: per opcode (bits 0..11
and bit 91, the uniform/bindless bit), its instructions and shaders, and which bits ever change between its words.

Why: the project's own SM86 table (sm86/table/, decision 0010 option 4) must cover what the game uses, and this count
does not depend on either table it is compared with: the developer's specification is never read here. The changing
bits show where a class's fields must lie; a bit that changes and no row explains is a field the table misses.
Instructions are the words between the program header (graphics stages) and the end the control section gives
(+0x38), as the translator reads them (sm86/front/program.py).

Usage: uv run python tools/sm86table/raw_census.py [--shaders build/shaders-static] [--jobs 6]
Writes build/sm86-table/raw-census-<folder>.tsv (opcodes, counts and bit masks only: no instruction words).
"""

from __future__ import annotations

import argparse
import sys
import time
from collections import defaultdict
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from sm86.front.container import SPH_BYTES  # noqa: E402
from sm86.front.store import ShaderStore  # noqa: E402

OUT = ROOT / "build" / "sm86-table"
JOBS = 6  # the brief's limit for this work: at most 6 worker processes

_STORE: ShaderStore | None = None


def opcode_key(word: int) -> int:
    """Bits 0..11 and bit 91 as one 13-bit number (bit 91 as bit 12), the opcode as both tables index it."""
    return (word & 0xFFF) | ((word >> 91) & 1) << 12


def ranges(mask: int) -> str:
    """A 128-bit mask as runs of bit numbers, e.g. '12-15,24-31'."""
    out, b = [], 0
    while b < 128:
        if mask >> b & 1:
            e = b
            while e + 1 < 128 and mask >> (e + 1) & 1:
                e += 1
            out.append(f"{b}" if e == b else f"{b}-{e}")
            b = e + 1
        else:
            b += 1
    return ",".join(out)


def _init(shaders: str) -> None:
    global _STORE
    _STORE = ShaderStore(shaders)


def one(key: str) -> tuple[str, dict[int, list[int]]]:
    """(stage, opcode -> [instructions, first word, varying mask]) for one shader."""
    assert _STORE is not None
    shader = _STORE.load(key)
    end = min(len(shader.code), shader.word(0x38) or len(shader.code))
    code = shader.code[SPH_BYTES:end] if shader.has_sph else shader.code[:end]
    seen: dict[int, list[int]] = {}
    for pc in range(0, len(code) - 15, 16):
        word = int.from_bytes(code[pc : pc + 16], "little")
        k = opcode_key(word)
        e = seen.get(k)
        if e is None:
            seen[k] = [1, word, 0]
        else:
            e[0] += 1
            e[2] |= word ^ e[1]
    return shader.stage, seen


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--shaders", type=Path, default=ROOT / "build" / "shaders-static")
    ap.add_argument("--jobs", type=int, default=JOBS)
    args = ap.parse_args(argv)
    keys = ShaderStore(args.shaders).keys()
    if not keys:
        print(f"no shaders in {args.shaders}: extract or dump them first (tools/shaders/README.md)")
        return 1
    t = time.perf_counter()
    count: dict[int, int] = defaultdict(int)
    shaders: dict[int, int] = defaultdict(int)
    first: dict[int, int] = {}
    vary: dict[int, int] = defaultdict(int)
    stages: dict[int, set[str]] = defaultdict(set)
    with ProcessPoolExecutor(min(args.jobs, JOBS), initializer=_init, initargs=(str(args.shaders),)) as pool:
        for stage, seen in pool.map(one, keys, chunksize=64):
            for k, (n, w, m) in seen.items():
                count[k] += n
                shaders[k] += 1
                stages[k].add(stage)
                if k in first:
                    m |= w ^ first[k]
                else:
                    first[k] = w
                vary[k] |= m
    OUT.mkdir(parents=True, exist_ok=True)
    out = OUT / f"raw-census-{args.shaders.name}.tsv"
    with out.open("w", encoding="utf-8", newline="\n") as f:
        f.write("opcode\tinstructions\tshaders\tstages\tvarying_bits\n")
        for k in sorted(count):
            f.write(f"{k:#05x}\t{count[k]}\t{shaders[k]}\t{','.join(sorted(stages[k]))}\t{ranges(vary[k])}\n")
    total = sum(count.values())
    print(
        f"{len(keys)} shaders, {total:,} instructions, {len(count)} opcodes (13-bit), "
        f"{len({k & 0xFFF for k in count})} 12-bit opcodes; {time.perf_counter() - t:.1f} s -> {out}"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
