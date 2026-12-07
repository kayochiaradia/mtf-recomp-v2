"""Lists one shader's decoded instructions: pc, mnemonic, class and every field with its enum name.

Why: the translator reads fields by name; when it refuses or mistranslates an instruction, this shows exactly which
fields the decoder found, without NVIDIA's disassembler. The output is the game's code: print it, never save it outside
build/.

Usage: uv run python tools/shaders/sass_list.py KEY [--shaders build/shaders] [--spec PATH] [--grep OP] [--fields]
       KEY may be a prefix of the shader's key.
"""

from __future__ import annotations

import argparse
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))

from sm86.decode import locate  # noqa: E402
from sm86.front.program import ProgramDecoder  # noqa: E402
from sm86.front.store import ShaderStore  # noqa: E402


def field_text(iv) -> str:
    v = iv.value
    text = f"{iv.item.name}={v:#x}" if v is not None and v > 9 else f"{iv.item.name}={v}"
    return text + (f"({iv.symbols[0]})" if iv.symbols else "")


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("key")
    ap.add_argument("--shaders", type=Path, default=ROOT / "build/shaders")
    ap.add_argument("--spec")
    ap.add_argument("--grep", help="only instructions with this mnemonic")
    ap.add_argument("--fields", action="store_true", help="every field, constants included")
    args = ap.parse_args(argv)
    try:
        spec = locate.load_encoding(None, args.spec)  # the own table unless a specification is asked for
    except (locate.SpecMissing, ValueError) as e:
        print(f"sass_list: {e}", file=sys.stderr)
        return 2
    store = ShaderStore(args.shaders)
    keys = [k for k in store.keys() if k.startswith(args.key)]
    if len(keys) != 1:
        print(f"sass_list: {len(keys)} shaders in {args.shaders} start with {args.key}", file=sys.stderr)
        return 2
    shader = store.load(keys[0])
    sph, insns, stop = ProgramDecoder(spec).program(shader)
    print(f"{shader.key} {shader.stage} {len(insns)} instructions" + (f", SPH words {sph.words[:5]}" if sph else ""))
    for i in insns:
        if args.grep and i.op != args.grep:
            continue
        fields = [field_text(iv) for iv in i.d.values if args.fields or iv.item.kind != "constant"]
        print(f"{i.pc:6x} {i.op:<8} {i.cls:<36} {' '.join(fields)}")
    if stop is not None:
        print(f"stopped: {stop.status} word {stop.word:#034x}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
