"""Link the game's program from a runtime kit: compile the game's generated C and the game glue against the kit's few
headers, then link them with the kit's runtime library. Run alone, this is the link-only mode an installation runs on
the player's PC (no runtime source or object needed); tools/build/build.py links a checkout's program with the same
functions.

Why: the runtime travels compiled (tools/build/runtime_kit.py); only what is made from the player's copy, the
generated C, is compiled where the game is installed. Standard library only. Objects are kept in the work folder, so
an interrupted run compiles only what is missing when run again.
doc: docs/dev/reference/build.md#the-link-only-mode

Usage: python tools/build/link_game.py --kit KIT --generated GEN --out PROGRAM [--work DIR] [--version V]
                                       [--clang CLANG] [--jobs N]
  KIT        a runtime kit folder (build/lib/<target>-avx2[-nogame]/, or a copy of one)
  GEN        the generated C of one game version (build/generated/<version>/: layout.json, layout.h, patches.h and
             one folder per lifted module); --version defaults to its folder's name
  PROGRAM    the program to write (mtf-recomp.exe)
  --work     where the objects go (default: link-work beside PROGRAM)
  --clang    the clang to use (default: $MTF_CLANG, else clang on PATH)
Exit 0 when the program is linked (or already up to date), 1 when a compile or the link failed, 2 for bad input.
"""

from __future__ import annotations

import argparse
import json
import os
import shutil
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import runtime_kit  # noqa: E402  (this folder, put on the path just above)
from objects import Builder, shown  # noqa: E402
from runtime_kit import Kit, KitError, quote  # noqa: E402

GLUE_HEADER = "game_lifted.h"


def lifted_modules(gen: Path, nro: bool = True) -> list[str]:
    """The layout's modules that have generated C (main, sdk, and the NRO slot once its NRO is lifted); nro=False
    leaves the NRO slots out (the program that boots once to capture the NRO: tools/setup/steps/link.py)."""
    layout = json.loads((gen / "layout.json").read_text(encoding="utf-8"))
    mods = layout["modules"] if isinstance(layout, dict) else layout
    return [m["name"] for m in mods if (gen / m["name"] / "manifest.json").is_file()
            and (nro or m.get("kind") != "nro")]  # fmt: skip


def nro_hashes(gen: Path) -> dict[str, str]:
    """{slot: SHA-256 of the file it was lifted from} for the NRO slots that have generated C."""
    out = {}
    for mark in gen.glob("nro*/manifest.json"):
        m = json.loads(mark.read_text(encoding="utf-8"))
        if m.get("kind") == "nro" and m.get("file_sha256"):
            out[m["module"]] = m["file_sha256"]
    return out


def match_step_sites(gen: Path, lifted: list[str]) -> int:
    """How many places of the generated code tell the runtime of a step of the match (recomp/versions.py
    MATCH_STEP_SITES; 0 for a game version without them): whether the hits' vibration can work, known before a match."""
    marks = [json.loads((gen / n / "manifest.json").read_text(encoding="utf-8")) for n in lifted]
    return sum(int(m.get("stats", {}).get("match_step_sites", 0)) for m in marks)


def write_glue_header(gen: Path, out: Path, nro: bool = True) -> None:
    """game_lifted.h: the modules with a function table, and for a lifted NRO the SHA-256 of the file it was lifted
    from, which ldr:ro compares with the NRO the game hands it (runtime/core/boot/game_glue.c); and the number of the
    match's step sites. Written only when it changed, so the glue is not compiled again for nothing."""
    lifted = lifted_modules(gen, nro)
    nros = " ".join(f'X({n}, {n.upper()}, "{h}")' for n, h in sorted(nro_hashes(gen).items()) if n in lifted)
    text = ("// Written by tools/build/link_game.py from layout.json: the modules with a lifted function table,\n"
            "// and the SHA-256 of each lifted NRO.\n#pragma once\n"
            f"#define MOD_LIFTED(X) {' '.join(f'X({n}, {n.upper()})' for n in lifted)}\n"
            f"#define NRO_LIFTED(X) {nros}\n"
            f"#define GAME_MATCH_STEP_SITES {match_step_sites(gen, lifted)}\n")
    out.mkdir(parents=True, exist_ok=True)
    p = out / GLUE_HEADER
    if not p.is_file() or p.read_text(encoding="utf-8") != text:
        p.write_text(text, encoding="utf-8")


def include_flags(b: Builder, kit: Kit, base: Path, glue_dir: Path, gen: Path) -> list[str]:
    """The -I flags of the glue and the generated C: the kit's folders under base (the kit itself, or a checkout,
    whose runtime/ has the same paths), then the glue header's folder, then the generated C's."""
    return [*(f"-I{b.path(base / i)}" for i in kit.includes), f"-I{b.path(glue_dir)}", f"-I{b.path(gen)}"]


Unit = tuple[Path, Path, list[str]]   # (source, object, flags)


def game_units(b: Builder, kit: Kit, base: Path, gen: Path, version: str, obj: Path, nro: bool = True) -> list[Unit]:
    """(source, object, flags) of the glue and of every chunk of the lifted modules. base: where the kit's sources
    are (the kit, or the checkout); obj: the object folder (glue: runtime/core/boot/game_glue.o, chunks:
    gen/<module>/<chunk>.o, the paths a checkout's build has always used); nro=False: without the NRO slots."""
    glue_dir = obj / "glue"
    write_glue_header(gen, glue_dir, nro)
    inc = include_flags(b, kit, base, glue_dir, gen)
    units = [(base / kit.glue, obj / Path(kit.glue).with_suffix(".o"),
              [*kit.glue_flags, f'-DGAME_VERSION="{version}"', *inc])]  # fmt: skip
    for mod in lifted_modules(gen, nro):
        for src in sorted((gen / mod).glob(f"{mod}_*.c")):
            units.append((src, obj / "gen" / mod / (src.stem + ".o"), [*kit.gen_flags, *inc]))
    return units


def link(b: Builder, kit: Kit, objects: list[Path], exe: Path, rsp: Path) -> str | None:
    """Links exe from the kit's library (whole: every runtime object, as a build from objects had them), objects (the
    glue, then the game's chunks) and the kit's own objects and libraries. Skipped when exe is newer than every input.
    None on success, else the linker's words."""
    lib = kit.file(kit.library)
    after = [kit.file(o) for o in kit.objects]
    files = [lib, *objects, *after, *(Path(a) for a in kit.lib_args() if not a.startswith("-"))]
    if exe.is_file() and exe.stat().st_mtime >= max(f.stat().st_mtime for f in files):
        return None
    exe.parent.mkdir(parents=True, exist_ok=True)
    rsp.parent.mkdir(parents=True, exist_ok=True)
    words = ["-Wl,--whole-archive", quote(b.path(lib)), "-Wl,--no-whole-archive",
             *(quote(b.path(o)) for o in [*objects, *after])]  # fmt: skip
    rsp.write_text("\n".join(words) + "\n", encoding="utf-8")
    libs = [a if a.startswith("-") else b.path(a) for a in kit.lib_args()]
    cmd = b.cmd([*kit.link_flags, f"@{b.path(rsp)}", "-o", b.path(exe), *libs])
    r = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", errors="replace", check=False)
    return f"link failed:\n{r.stderr[-4000:]}" if r.returncode else None


def find_clang(given: str | None) -> str | None:
    if given:
        return given if Path(given).is_file() else None
    env = os.environ.get("MTF_CLANG")
    if env:
        return env if Path(env).is_file() else None
    return shutil.which("clang")


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--kit", type=Path, required=True)
    ap.add_argument("--generated", type=Path, required=True)
    ap.add_argument("--out", type=Path, required=True)
    ap.add_argument("--work", type=Path)
    ap.add_argument("--version")
    ap.add_argument("--clang")
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 4)
    args = ap.parse_args(argv)
    try:
        kit = runtime_kit.load(args.kit.resolve())
    except KitError as e:
        print(f"link: {e}", file=sys.stderr)
        return 2
    gen = args.generated.resolve()
    if not (gen / "layout.json").is_file():
        print(f"link: {gen} holds no generated C (no layout.json): lift the game first (recomp/gen.py)",
              file=sys.stderr)  # fmt: skip
        return 2
    clang = find_clang(args.clang)
    if not clang:
        print("link: no clang: give --clang, set MTF_CLANG or put clang on PATH", file=sys.stderr)
        return 2
    out = args.out.resolve()
    work = (args.work or out.parent / "link-work").resolve()
    b = Builder(clang, kit.target, work, args.jobs)
    units = game_units(b, kit, kit.root, gen, args.version or gen.name, work)
    b.run(units)
    if b.errors:
        for e in b.errors:
            print(f"link: compile failed: {e}", file=sys.stderr)
        return 1
    err = link(b, kit, [u[1] for u in units], out, work / "link.rsp")
    if err:
        print(f"link: {err}", file=sys.stderr)
        return 1
    print(f"link: {kit.target} {kit.cpu}: {b.compiled} compiled, {b.cached} cached, linked {shown(out)}",
          flush=True)  # fmt: skip
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
