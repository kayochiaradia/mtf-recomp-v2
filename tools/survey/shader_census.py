"""Counts the game's shaders without running it: every NVN2 shader in the archive `42` (inside the files' NARC members,
unpacked as the game unpacks them) and in the captured NRO, named by the key the runtime gives a shader it sees.

Why: phase 5b translates the game's shaders (SM86) to SPIR-V; a run reaches only the ones its screens use (686 on the
way to the main menu, tools/gfx/shader_stats.py), and translating ahead of time needs them all. nxnative reports
35,045 for 1.1.1 (its `shader_map.tsv`: 26,096 from models, 5,331 from `ssg_system`, 3,316 from effects, 138 from
`shader/`, 124 from layouts, 40 in the NRO's data). This re-measures it on our own reading of the files
(tools/survey/cra.py); measure only: nothing here translates.

How a shader is found (checked on the game's files, 2026-12-07): the banks (FSHA models and `ssg_system`, VFXB
effects, layouts, `shader/`) embed BNSH files (magic `BNSH`, at an 8-aligned offset), walked as their own tables say
(sm86/front/bnsh.py: variations, programs, stage descriptors; docs/dev/reference/sm86-shaders.md#finding-them-the-bnsh-
walk). The control section is 0xd8 bytes (magic 0x98761234, code size at +0x44, as the runtime reads it:
docs/dev/reference/nvn-objects.md#programs). A shader's key is the runtime's (sm86/front/container.py `shader_key`),
so a run's dumped shaders (`--shader-dump`, `<key>.ctl`) are found by name. The walk gives 35,045, nxnative's count in
every folder; the search for look-alike stage records this tool used before (until 2026-12-07) also matched 98 places
in `ssg_system` that are no descriptor and gave 35,143.

The control section alone does not name a shader: the 686 shaders a run dumped have 585 distinct control sections.
A control section with no stage record (outside a BNSH: the NRO's) is counted apart, by its own bytes.

Counted: the stage records found, the distinct shaders, per top folder the distinct ones it holds (a shader in two
folders counts in both, once in the total), and with `--dump` how many of a run's dumped shaders the census holds.
Files are read whole only when their first block is not a WebM movie or an FSTM/FSAR sound file (those are counted as
skipped). A member that does not unpack is an error naming the file (none on 1.1.1).

Usage: uv run python tools/survey/shader_census.py [--game-dir build/game/1.1.1] [--dump build/shaders] [--jobs N]
       [--json]
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import sys
import time
from collections import Counter, defaultdict
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(ROOT), str(ROOT / 'tools' / 'survey')]
import cra  # noqa: E402

from sm86.front import bnsh  # noqa: E402
from sm86.front.container import CONTROL_BYTES, shader_key  # noqa: E402

SKIP = {b'\x1a\x45\xdf\xa3': 'WebM', b'FSTM': 'FSTM', b'FSAR': 'FSAR'}
_ARC: cra.Archive | None = None


def stages(blob: bytes) -> tuple[list[str], list[str]]:
    """(keys of the stages the BNSH files in blob name, control-only keys of the control sections no record names);
    the search is sm86/front/bnsh.py's, shared with tools/shaders/extract.py."""
    recs, lone = bnsh.records(blob)
    keys = [shader_key(blob[c:c + CONTROL_BYTES], blob[d:d + size]) for c, d, size in recs]
    return keys, [hashlib.sha256(blob[c:c + CONTROL_BYTES]).hexdigest() for c in lone]


def folder(path: str) -> str:
    """The census's grouping: models, ssg_system, effects, shader, layout, or the top folder."""
    top = path.split('/', 1)[0]
    return {'model': 'models', 'effect': 'effects'}.get(top, top)


def _init(game_dir: str) -> None:
    global _ARC
    _ARC = cra.Archive(Path(game_dir))


def file_blobs(arc: cra.Archive, entry: cra.Entry) -> tuple[list[bytes], str, str]:
    """(the buffers a file of `42` holds, unpacked as the game unpacks them; skipped format or ''; error or ''): the
    file itself, or its NARC members. Shared with tools/shaders/extract.py."""
    head = arc.head(entry, 16)
    if head[:4] in SKIP:
        return [], SKIP[head[:4]], ''
    try:
        data = arc.read(entry)
        return ([cra.unpack(m) for m in cra.narc_members(data, entry.path)] if data[:4] == b'NARC' else [data]), '', ''
    except cra.CraError as e:
        return [], '', str(e)


def scan(entry: cra.Entry) -> tuple[str, list[str], list[str], str, str]:
    """(path, stage keys, control-only keys, skipped format or '', error or '') for one file of `42`."""
    assert _ARC is not None
    blobs, skip, err = file_blobs(_ARC, entry)
    if skip or err:
        return entry.path, [], [], skip, err
    keys, lone = [], []
    for b in blobs:
        try:
            k, n = stages(b)
        except bnsh.BnshError as e:
            return entry.path, keys, lone, '', str(e)
        keys += k
        lone += n
    return entry.path, keys, lone, '', ''


def census(game_dir: Path, jobs: int) -> dict:
    files = cra.Archive(game_dir).table.entries()
    records, skipped, errors = 0, Counter(), []
    distinct: set[str] = set()
    lone: set[str] = set()
    by_folder: dict[str, set[str]] = defaultdict(set)
    with ProcessPoolExecutor(jobs, initializer=_init, initargs=(str(game_dir),)) as pool:
        for path, keys, unpaired, skip, err in pool.map(scan, files, chunksize=8):
            if skip:
                skipped[skip] += 1
            if err:
                errors.append(f'{path}: {err}')
            records += len(keys)
            distinct.update(keys)
            lone.update(unpaired)
            by_folder[folder(path)].update(keys)
    nro_keys: set[str] = set()
    nro_lone: set[str] = set()
    for n in sorted((game_dir / 'nro').glob('*.nro')):
        k, u = stages(n.read_bytes())
        nro_keys.update(k)
        nro_lone.update(u)
    return {'files': len(files), 'stage records': records, 'distinct': len(distinct | nro_keys),
            'distinct in 42': len(distinct), 'in the NRO': len(nro_keys), 'NRO only': len(nro_keys - distinct),
            'control sections without a record': len(lone), 'in the NRO without a record': len(nro_lone),
            'by folder': {k: len(v) for k, v in sorted(by_folder.items(), key=lambda kv: -len(kv[1])) if v},
            'skipped': dict(skipped), 'errors': errors, '_keys': distinct | nro_keys}


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split('\n\n')[0])
    ap.add_argument('--game-dir', type=Path, default=ROOT / 'build/game/1.1.1')
    ap.add_argument('--dump', type=Path, help='a folder of dumped shaders (<key>.ctl) to look up in the census')
    ap.add_argument('--jobs', type=int, default=os.cpu_count() or 4)
    ap.add_argument('--json', action='store_true')
    args = ap.parse_args(argv)
    t0 = time.time()
    try:
        r = census(args.game_dir, args.jobs)
    except (cra.CraError, OSError) as e:
        print(f'shader_census: {e}', file=sys.stderr)
        return 1
    keys = r.pop('_keys')
    if args.dump:
        names = sorted(p.stem for p in args.dump.glob('*.ctl'))
        r['dumped'] = len(names)
        r['dumped and in the census'] = sum(n in keys for n in names)
    r['seconds'] = round(time.time() - t0, 1)
    if args.json:
        print(json.dumps(r, indent=1))
    else:
        print(f"{r['files']} files of 42: {r['stage records']:,} stage records, {r['distinct']:,} distinct shaders "
              f"({r['distinct in 42']:,} in 42, {r['in the NRO']} in the NRO, {r['NRO only']} only there); "
              f"{r['seconds']} s")
        print(f"control sections no stage record names: {r['control sections without a record']} in 42, "
              f"{r['in the NRO without a record']} in the NRO")
        print('by folder (distinct): ' + ', '.join(f'{k} {v:,}' for k, v in r['by folder'].items()))
        print(f"skipped by format: {r['skipped']}")
        if args.dump:
            print(f"dumped by a run: {r['dumped']}, of them in the census: {r['dumped and in the census']}")
        for e in r['errors']:
            print(f'error: {e}')
    return 1 if r['errors'] else 0


if __name__ == '__main__':
    sys.exit(main())
