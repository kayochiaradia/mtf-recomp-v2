"""Which instruction classes the game's shaders use: every program of a shader folder decoded, each class counted
(instructions and shaders), by stage, into `build/sm86/classes-<folder>.tsv`, with a summary.

Why: decision 0010's own encoding table must cover exactly what the game uses, and the decoder's reference page says
what that is (docs/dev/reference/sm86-decoder.md#what-the-game-uses). Also checks that every decoded word re-encodes
on every bit its class covers (the decoder's round trip on the game's own words), and reports any word that does not
decode to a single class.

Usage: uv run python tools/shaders/class_census.py [--shaders build/shaders-static] [--jobs N] [--spec PATH]
The table names classes and counts only (no instruction words): it stays under build/ anyway.
"""

from __future__ import annotations

import argparse
import os
import sys
import time
from collections import Counter, defaultdict
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from sm86.decode import locate  # noqa: E402
from sm86.decode.decoder import selfcheck  # noqa: E402
from sm86.front.program import ProgramDecoder  # noqa: E402
from sm86.front.store import ShaderStore  # noqa: E402

_DEC: ProgramDecoder | None = None
_STORE: ShaderStore | None = None


def _init(choice: str, spec: str, shaders: str) -> None:
    global _DEC, _STORE
    _DEC, _STORE = ProgramDecoder(locate.load_encoding(choice, spec or None)), ShaderStore(shaders)


def one(key: str) -> tuple[str, str, Counter, int, str]:
    """(key, stage, class counts, words that do not re-encode, the status of a word that stopped the decode or '')."""
    assert _DEC is not None and _STORE is not None
    shader = _STORE.load(key)
    _, insns, stop = _DEC.program(shader)
    counts = Counter(i.cls for i in insns)
    bad = sum(1 for i in {i.word: i for i in insns}.values() if not selfcheck(_DEC.spec, i.d)[0])
    return key, shader.stage, counts, bad, stop.status if stop else ""


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--shaders", type=Path, default=ROOT / "build/shaders-static")
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 4)
    ap.add_argument("--spec")
    a = ap.parse_args(argv)
    store = ShaderStore(a.shaders)
    if not store.exists():
        print(f"class_census: no shaders in {a.shaders}")
        return 2
    try:
        spec = locate.load_encoding(None, a.spec)  # the own table unless a specification is asked for
    except (locate.SpecMissing, ValueError) as e:
        print(f"class_census: {e}", file=sys.stderr)
        return 2
    own = locate.is_own(spec)
    print(f"class_census: decoding with the {locate.describe_encoding(spec)}")
    t0 = time.time()
    insns, shaders = Counter(), Counter()
    by_stage: dict[str, set[str]] = defaultdict(set)
    bad_words = stopped = 0
    keys = store.keys()
    init = ("own", "") if own else ("spec", str(spec.path))
    with ProcessPoolExecutor(a.jobs, initializer=_init, initargs=(*init, str(a.shaders))) as pool:
        for _key, stage, counts, bad, stop in pool.map(one, keys, chunksize=16):
            insns.update(counts)
            shaders.update(counts.keys())
            by_stage[stage].update(counts.keys())
            bad_words += bad
            stopped += bool(stop)
    mnemonic = {c.name: c.mnemonic[-1] if c.mnemonic else c.name for c in spec.classes}
    opcode = {c.name: int(c.opcode.value) for c in spec.classes if c.opcode}
    out = ROOT / "build/sm86" / f"classes-{a.shaders.resolve().name}{locate.output_suffix(spec)}.tsv"
    out.parent.mkdir(parents=True, exist_ok=True)
    with out.open("w", encoding="utf-8", newline="\n") as f:
        f.write("class\tmnemonic\topcode\tinstructions\tshaders\tstages\n")
        for c, n in insns.most_common():
            stages = ",".join(sorted(s for s, cs in by_stage.items() if c in cs))
            f.write(f"{c}\t{mnemonic[c]}\t{opcode[c]:#x}\t{n}\t{shaders[c]}\t{stages}\n")
    primaries = sum(1 for c in spec.classes if not c.is_alternate)
    print(f"{len(keys):,} shaders, {sum(insns.values()):,} instructions in {time.time() - t0:.1f} s: "
          f"{len(insns)} classes of the model's {primaries} ({len({mnemonic[c] for c in insns})} mnemonics, "
          f"{len({opcode[c] for c in insns})} opcodes); words that do not re-encode: {bad_words}; programs stopped "
          f"by a word that decodes to no single class: {stopped}")
    for stage, cs in sorted(by_stage.items()):
        print(f"  {stage}: {len(cs)} classes, mnemonics {' '.join(sorted({mnemonic[c] for c in cs}))}")
    print(f"table: {out.relative_to(ROOT).as_posix()}")
    return 1 if bad_words or stopped else 0


if __name__ == "__main__":
    sys.exit(main())
