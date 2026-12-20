"""Extracts every shader of the game, without running it, into a folder of shaders by key (build/shaders-static): the
same `<key>.ctl` / `<key>.code` a run's dump writes, plus `<key>.c1` (the shader's own constants, which a dump does not
keep and BRX jump tables live in), and `index.tsv`: key, stage, the folder and first file it came from, and nxnative's
key for the same shader.

Why: phase 5b translates the whole game ahead of time; a run reaches only the shaders its screens use (686 to the main
menu). The shaders are found as the census finds them (tools/survey/shader_census.py: the archive `42` unpacked as the
game unpacks it, and the captured NRO), through the same BNSH walk (sm86/front/bnsh.py), so the two agree on the count.

nxnative's key (column `nx_key`), a fact read in its dm/gfx/tools/shader_split.py and shader_binary.py (facts, no
code): the first 16 hex digits of SHA-256(the control section's first 0x48 bytes with +0x30..+0x33 as zeros + the whole
code area, c1 and padding included). It is kept so a shader nxnative's notes name can be found here; both keys give
35,045 distinct shaders (docs/dev/reference/sm86-shaders.md#the-key).

Usage: uv run python tools/shaders/extract.py [--game-dir build/game/1.1.1] [--out build/shaders-static] [--jobs N]
The output is the game's: it stays under build/ (an installation's: under its data folder, through extract_all,
which the installer's shader step calls with a progress callback).
"""

from __future__ import annotations

import argparse
import hashlib
import os
import sys
import time
from collections.abc import Callable
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(ROOT), str(ROOT / "tools" / "survey")]
import cra  # noqa: E402
import shader_census  # noqa: E402

from sm86.front import bnsh  # noqa: E402
from sm86.front.container import CONTROL_BYTES, ContainerError, from_area  # noqa: E402
from sm86.front.store import ShaderStore  # noqa: E402
from tools.shaders import programs  # noqa: E402
from tools.shaders.memory import peak_bytes  # noqa: E402

NX_KEY_CONTROL = 0x48  # nxnative's NVN2_KEY_CTL
_ARC: cra.Archive | None = None
_STORE: ShaderStore | None = None


def nx_key(control: bytes, area: bytes) -> str:
    c = control[:NX_KEY_CONTROL]
    return hashlib.sha256(c[:0x30] + bytes(4) + c[0x34:] + area).hexdigest()[:16]


def _init(game_dir: str, out: str) -> None:
    global _ARC, _STORE
    _ARC = cra.Archive(Path(game_dir))
    _STORE = ShaderStore(out)


def save_blob(store: ShaderStore, blob: bytes, graphics: dict[bytes, int]
              ) -> tuple[list[tuple[str, str, str]], list[str]]:  # fmt: skip
    """Writes the shaders a buffer holds; ([(key, stage, nx_key)], [problems])."""
    found, problems = [], []
    try:
        variations = bnsh.programs(blob)
        inputs = programs.program_flags(blob) if variations else {}
    except ValueError as e:
        return found, [str(e)]
    for base, stages in variations:
        keys = [bytes(32)] * 5
        for c, d, size in stages:
            control, area = blob[c:c + CONTROL_BYTES], blob[d:d + size]
            try:
                shader = from_area(control, area)
            except ContainerError as e:
                problems.append(str(e))
                continue
            if not (store.folder / f"{shader.key}.ctl").is_file():
                store.save(shader)  # two workers may write one key: the same bytes
            found.append((shader.key, shader.stage, nx_key(control, area)))
            stage = control[0x56]
            if stage < len(keys):
                keys[stage] = bytes.fromhex(shader.key)
        if any(keys[0]):
            key = b"".join(keys)
            graphics[key] = graphics.get(key, 0) | inputs.get(base, 0)
    return found, problems


def extract_file(entry: cra.Entry) -> tuple[str, list[tuple[str, str, str]], dict[bytes, int], list[str], int]:
    """The file's path, shaders, graphics programs, problems and this worker's peak memory so far."""
    assert _ARC is not None and _STORE is not None
    blobs, skip, err = shader_census.file_blobs(_ARC, entry)
    if err:
        return entry.path, [], {}, [err], peak_bytes()
    found, problems = [], []
    graphics: dict[bytes, int] = {}
    for b in blobs:
        f, p = save_blob(_STORE, b, graphics)
        found += f
        problems += p
    return entry.path, found, graphics, problems, peak_bytes()


def extract_all(game_dir: Path, out: Path, jobs: int, progress: Callable[[int, int], None] | None = None
                ) -> tuple[dict[str, tuple[str, str, str]], list[str], int]:  # fmt: skip
    """Every shader of a game folder (romfs/ and nro/, as tools/prepare and the capture leave them) into out, and
    out/index.tsv written last. (the index, the problems, the largest worker's peak memory). progress(files read,
    files). Raises cra.CraError or OSError when the game folder cannot be read."""
    files = cra.Archive(game_dir).table.entries()
    out.mkdir(parents=True, exist_ok=True)
    index: dict[str, tuple[str, str, str]] = {}
    graphics: dict[bytes, int] = {}
    errors: list[str] = []
    peak = 0
    with ProcessPoolExecutor(jobs, initializer=_init, initargs=(str(game_dir), str(out))) as pool:
        for n, (path, found, groups, problems, worker_peak) in enumerate(pool.map(extract_file, files, chunksize=8), 1):
            for key, mask in groups.items():
                graphics[key] = graphics.get(key, 0) | mask
            errors += [f"{path}: {p}" for p in problems]
            peak = max(peak, worker_peak)
            for key, stage, nx in found:
                index.setdefault(key, (stage, path, nx))
            if progress:
                progress(n, len(files))
    store = ShaderStore(out)
    for nro in sorted((game_dir / "nro").glob("*.nro")):
        found, problems = save_blob(store, nro.read_bytes(), graphics)
        errors += [f"{nro.name}: {p}" for p in problems]
        for key, stage, nx in found:
            index.setdefault(key, (stage, f"nro/{nro.name}", nx))
    programs.write(out, graphics)
    print(f"extract: {len(graphics):,} distinct graphics programs from the shader archives")
    tmp = out / "index.tsv.tmp"
    with tmp.open("w", encoding="utf-8", newline="\n") as f:
        f.write("key\tstage\tfolder\tfirst_source\tnx_key\n")
        for key, (stage, path, nx) in sorted(index.items()):
            top = "nro" if path.startswith("nro/") else shader_census.folder(path)
            f.write(f"{key}\t{stage}\t{top}\t{path}\t{nx}\n")
    tmp.replace(out / "index.tsv")
    return index, errors, peak


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--game-dir", type=Path, default=ROOT / "build/game/1.1.1")
    ap.add_argument("--out", type=Path, default=ROOT / "build/shaders-static")
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 4)
    args = ap.parse_args(argv)
    t0 = time.time()
    try:
        index, errors, _ = extract_all(args.game_dir, args.out, args.jobs)
    except (cra.CraError, OSError) as e:
        print(f"extract: {e} (tools/prepare puts the game copy in build/game/<version>)", file=sys.stderr)
        return 1
    nx_distinct = len({v[2] for v in index.values()})
    print(f"extract: {len(index):,} distinct shaders into {args.out} ({nx_distinct:,} distinct nxnative keys) in "
          f"{time.time() - t0:.1f} s")
    for e in errors:
        print(f"error: {e}")
    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main())
