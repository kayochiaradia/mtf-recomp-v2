"""Translates a folder of shaders (a run's dump, build/shaders, or the static extraction, build/shaders-static) to
checked SPIR-V in parallel: `<out>/<key>.spv` and `<out>/<key>.json` (the interface, docs/dev/reference/
sm86-interface.md), a results table (one row per shader: the step that failed and why, time per step, sizes, needs,
flow check) and a summary (counts by cause with one key each, time per shader and in total, output size, needs).

Why: phase 5b's checks without a GPU. Every shader goes through sm86/pipeline.py (decode, GLSL, libshaderc, SPIRV-Tools
validation for Vulkan 1.3, needs read from the module) and, with --flow-seeds, the flow check (a structured program
must keep its structuring on more branch outcomes than the translator tries). --cli N also validates N of the outputs
with the spirv-val program, to show the in-process validator is the same.

--check (the gate's step): fails on any failure but the known gaps listed in KNOWN_GAPS (each names why and which
phase takes it), on a flow difference and on a cli disagreement; writes nothing but the table.

After writing translations it writes the folder's shaders.pack (tools/shaders/pack.py: the one file the runtime reads
them from at the start, docs/dev/reference/vk-shaders.md#the-pack), so the translations a player's install makes come
with their pack and no step is run by hand. --pack no leaves it; the default writes it for any folder (a game's own
set is hundreds of translations and the pack is held and preloaded; the static extraction of every shader in the game's
files is tens of thousands, half a GiB, and its pack is read an entry at a time,
docs/dev/reference/vk-shaders.md#the-static-pack) and, after a run over some keys (--only), only when the
folder already has one, so that a translation made again does
not leave it older than its files.

Each translation's files are written under temporary names and renamed when whole, so a run that stops leaves
whole translations only; translate_folder (the installer's shader step: tools/setup/steps/shader_translate.py)
translates only the keys whose two files are not there yet, so such a run resumes.

Usage: uv run python tools/shaders/translate_all.py [--shaders build/shaders] [--out DIR] [--jobs N]
       [--flow-seeds 16] [--cli N] [--only PREFIX...] [--glsl] [--check] [--pack auto|yes|no]
The outputs are the game's: they stay under build/ (an installation's: under its data folder).
"""

from __future__ import annotations

import argparse
import json
import os
import re
import statistics
import sys
import time
from collections import Counter
from collections.abc import Callable
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from sm86.decode import locate  # noqa: E402
from sm86.front.container import ContainerError  # noqa: E402
from sm86.front.store import ShaderStore  # noqa: E402
from sm86.pipeline import STEPS, Pipeline  # noqa: E402
from sm86.spirv.sdk import SdkMissing  # noqa: E402
from sm86.spirv.shaderc import Shaderc  # noqa: E402
from sm86.spirv.validate import Validator  # noqa: E402
from tools.shaders import pack as shader_pack  # noqa: E402
from tools.shaders.memory import peak_bytes  # noqa: E402

# doc: docs/dev/reference/sm86-translator.md#failures
# Failures the gate accepts: a cause (its normalised text, as the table's `cause` column) -> why and who takes it
KNOWN_GAPS: dict[str, str] = {
    "translate: tex_scr_urc_: texture handle in a register (picked at run time)":
        "one compute shader samples a texture picked per workgroup from an array of handles in NVN2's compute c[0] "
        "(nxnative: 'Indexed texture handles in NVN2 compute c0'); where that array sits comes from the control "
        "section's compute c[0] layout, not read yet, and a texture array binding: phase 5c",
}  # fmt: skip
COLUMNS = ("key", "stage", "status", "cause", "detail", "instructions", "flow", "spirv_bytes", "needs",
           *(f"ms_{s}" for s in STEPS))  # fmt: skip
_PIPE: Pipeline | None = None
_JOB: dict = {}


def cause_of(step: str, detail: str) -> str:
    """A failure's group: its step and its text with numbers and addresses as N."""
    return f"{step}: " + re.sub(r"0x[0-9a-fA-F]+|\b\d+\b", "N", detail)[:160]


def _init(choice: str, spec_path: str, job: dict) -> None:
    global _PIPE, _JOB
    _PIPE = Pipeline(locate.load_encoding(choice, spec_path or None))
    _JOB = job


def _write(path: Path, data: bytes) -> None:
    """data into path through a temporary file, renamed when whole."""
    tmp = path.with_name(path.name + ".tmp")
    tmp.write_bytes(data)
    os.replace(tmp, path)


def one(key: str) -> dict:
    """A shader's row; its translation written when out is set (the .json first, the .spv last: a key whose two
    files are there is whole). The row's `peak` is this worker's peak memory so far (not a table column)."""
    row = _one(key)
    row["peak"] = peak_bytes()
    return row


def _one(key: str) -> dict:
    assert _PIPE is not None
    store, out = ShaderStore(_JOB["shaders"]), Path(_JOB["out"]) if _JOB["out"] else None
    row = {c: "" for c in COLUMNS} | {"key": key}
    try:
        shader = store.load(key)
    except ContainerError as e:
        return row | {"status": "container", "cause": cause_of("container", str(e)), "detail": str(e)}
    try:
        r = _PIPE.run(shader)
    except Exception as e:  # noqa: BLE001 - one shader must not stop the run; the row names the crash
        return row | {"stage": shader.stage, "status": "crash", "cause": f"crash: {type(e).__name__}: {e}"[:160],
                      "detail": repr(e)}  # fmt: skip
    row |= {"stage": r.stage, "instructions": r.instructions, **{f"ms_{s}": r.ms.get(s, "") for s in STEPS}}
    if out and r.glsl and (_JOB["glsl"] or not r.ok):
        _write(out / f"{key}.glsl", r.glsl.encode("utf-8"))
    if not r.ok:
        return row | {"status": r.step, "cause": cause_of(r.step, r.detail), "detail": r.detail}
    row |= {"status": "ok", "flow": Pipeline.flow_check(r, _JOB["seeds"]) if _JOB["seeds"] else "",
            "spirv_bytes": len(r.spv), "needs": ",".join(r.interface["needs"])}  # fmt: skip
    if _JOB["cli"] and int(key[:8], 16) % _JOB["cli_every"] == 0:
        row["cli"] = Validator.cli(r.spv) or "valid"
    text = json.dumps(r.interface, indent=1)
    row["json_bytes"] = len(text)  # counted with --check too, where nothing is written
    if out:
        _write(out / f"{key}.json", text.encode("utf-8"))
        _write(out / f"{key}.spv", r.spv)
    return row


# doc: docs/dev/reference/vk-shaders.md#the-pack
def write_pack(out: Path, forced: bool, partial: bool) -> None:
    """The folder's pack, as the options in this file's doc say; says what it did, and why not."""
    have = (out / shader_pack.NAME).is_file()
    if not forced and partial and not have:
        print(f"translate_all: no {shader_pack.NAME} in {out}: a run over some keys; "
              f"tools/shaders/pack.py --dir {out} makes it")
        return
    t0 = time.monotonic()
    n, size, left_out = shader_pack.pack(out)
    took = time.monotonic() - t0
    print(f"translate_all: {n} translations, {size / 2**20:.1f} MiB in {out / shader_pack.NAME} ({took:.1f} s)")
    for line in left_out:
        print(f"translate_all: left out of the pack (the runtime reads its loose files): {line}")


def run_pool(keys: list[str], init: tuple[str, str], job: dict, jobs: int,
             progress: Callable[[int, int], None] | None = None) -> list[dict]:  # fmt: skip
    """The rows of keys, translated by jobs workers; progress(shaders done, shaders)."""
    rows = []
    with ProcessPoolExecutor(jobs, initializer=_init, initargs=(*init, job)) as pool:
        for n, row in enumerate(pool.map(one, keys, chunksize=4), 1):
            rows.append(row)
            if progress:
                progress(n, len(keys))
    return rows


def write_table(rows: list[dict], table: Path) -> None:
    table.parent.mkdir(parents=True, exist_ok=True)
    with table.open("w", encoding="utf-8", newline="\n") as f:
        cols = [*COLUMNS, "cli", "json_bytes"]
        f.write("\t".join(cols) + "\n")
        for r in rows:
            f.write("\t".join(str(r.get(c, "")).replace("\t", " ").replace("\n", " ") for c in cols) + "\n")


def whole(out: Path) -> set[str]:
    """The keys of a folder whose translation is whole (both files there): one listing of the folder."""
    names = set(os.listdir(out)) if out.is_dir() else set()
    return {n[:-4] for n in names if n.endswith(".spv") and n[:-4] + ".json" in names}


def translate_folder(shaders: Path, out: Path, jobs: int, table: Path,
                     progress: Callable[[int, int], None] | None = None) -> dict:  # fmt: skip
    """The installer's translation (tools/setup/steps/shader_translate.py): every shader of a folder with the
    project's own encoding table and no flow check (a check of the translator, not part of its output), skipping
    the keys already whole in out. Writes the table of this run's rows; returns the summary with `keys` (every key),
    `skipped` (already whole), `whole` (whole at the end) and `peak` (the largest worker's peak memory). Raises
    SdkMissing when libshaderc or SPIRV-Tools cannot be loaded."""
    store = ShaderStore(shaders)
    Shaderc(), Validator()
    keys = store.keys()
    out.mkdir(parents=True, exist_ok=True)
    have = whole(out)
    todo = [k for k in keys if k not in have]
    job = {"shaders": str(shaders), "out": str(out), "seeds": 0, "glsl": False, "cli": 0, "cli_every": 1}
    t0 = time.time()
    rows = run_pool(todo, ("own", ""), job, jobs, progress) if todo else []
    s = summarise(rows, time.time() - t0, jobs)
    write_table(rows, table)
    done = whole(out)
    return s | {"keys": len(keys), "skipped": len(have & set(keys)), "whole": len(done & set(keys)),
                "missing": sorted(set(keys) - done), "peak": max((r.get("peak", 0) for r in rows), default=0)}


def summarise(rows: list[dict], seconds: float, jobs: int) -> dict:
    ok = [r for r in rows if r["status"] == "ok"]
    fails = Counter(r["cause"] for r in rows if r["status"] != "ok")
    one_key = {}
    for r in rows:
        if r["status"] != "ok":
            one_key.setdefault(r["cause"], r["key"])
    per = [sum(float(r[f"ms_{s}"] or 0) for s in STEPS) for r in rows if r["ms_decode"] != ""]
    needs = Counter(n.split(">=")[0] for r in ok for n in r["needs"].split(",") if n)
    most: dict[str, int] = {}  # a limit need (name>=N): the largest N
    for r in ok:
        for n in r["needs"].split(","):
            if ">=" in n:
                name, count = n.split(">=")
                most[name] = max(most.get(name, 0), int(count))
    cli = Counter(("valid" if r.get("cli") == "valid" else "DISAGREES") for r in rows if r.get("cli"))
    return {
        "shaders": len(rows), "translated": len(ok), "by_stage": dict(Counter(r["stage"] for r in rows)),
        "failed": [{"cause": c, "count": n, "key": one_key[c]} for c, n in fails.most_common()],
        "flow": dict(Counter(r["flow"].split(":")[0] for r in ok if r["flow"])),
        "ms_per_shader": {"mean": round(statistics.mean(per), 2) if per else 0,
                          "median": round(statistics.median(per), 2) if per else 0,
                          "p95": round(sorted(per)[int(len(per) * 0.95)], 2) if per else 0,
                          "max": round(max(per), 2) if per else 0},
        "ms_by_step": {s: round(sum(float(r[f"ms_{s}"] or 0) for r in rows) / 1000, 1) for s in STEPS},
        "wall_seconds": round(seconds, 1), "workers": jobs,
        "output_bytes": {"spirv": sum(int(r["spirv_bytes"] or 0) for r in ok),
                         "json": sum(int(r.get("json_bytes") or 0) for r in ok)},
        "needs": {(f"{n}>={most[n]} at most" if n in most else n): c for n, c in needs.most_common()},
        "cli": dict(cli),
    }  # fmt: skip


def print_summary(s: dict) -> None:
    print(f"{s['translated']:,} of {s['shaders']:,} translated and valid ({s['by_stage']}); {s['workers']} workers, "
          f"{s['wall_seconds']} s")
    m = s["ms_per_shader"]
    print(f"per shader (one worker): mean {m['mean']} ms, median {m['median']} ms, p95 {m['p95']} ms, max {m['max']} "
          f"ms; summed by step (s): {s['ms_by_step']}")
    print(f"output: {s['output_bytes']['spirv']:,} bytes of SPIR-V, {s['output_bytes']['json']:,} of interface")
    if s["flow"]:
        print(f"flow check: {s['flow']}")
    if s["cli"]:
        print(f"spirv-val program on a sample: {s['cli']}")
    print(f"needs: {s['needs']}")
    for f in s["failed"]:
        print(f"failed {f['count']:>5}  {f['cause']}  (e.g. {f['key']})")


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--shaders", type=Path, default=ROOT / "build/shaders")
    ap.add_argument("--out", type=Path, help="default build/sm86/out/<the shaders folder's name> (+ -spec with --spec)")
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 4)
    ap.add_argument("--flow-seeds", type=int, default=16, help="0: no flow check")
    ap.add_argument("--cli", type=int, default=0, help="also run the spirv-val program on about N outputs")
    ap.add_argument("--only", nargs="*", default=[], help="key prefixes")
    ap.add_argument("--glsl", action="store_true", help="also write <key>.glsl of the translated shaders")
    ap.add_argument("--spec", help="decode with this encoding specification instead of the project's own table "
                    "(decision 0010; MTF_SM86_ENCODING=spec finds one as sm86/decode/locate.py says); its outputs "
                    "are named -spec")
    ap.add_argument("--check", action="store_true", help="the gate's check: no outputs, fail on any new failure")
    ap.add_argument("--pack", choices=("auto", "yes", "no"), default="auto",
                    help="write <out>/shaders.pack after the run (auto: any folder; after --only, if it has one)")
    a = ap.parse_args(argv)
    store = ShaderStore(a.shaders)
    if not store.exists():
        print(f"translate_all: no shaders in {a.shaders} (a run with --shader-dump 1, or tools/shaders/extract.py)")
        return 2
    try:
        model = locate.load_encoding(None, a.spec)  # the own table unless a specification is asked for
        Shaderc(), Validator()  # loaded here once, so a missing SDK stops the run with its message, not 16 workers
    except (locate.SpecMissing, SdkMissing, ValueError) as e:
        print(f"translate_all: {e}", file=sys.stderr)
        return 2
    print(f"translate_all: decoding with the {locate.describe_encoding(model)}")
    init = ("own", "") if locate.is_own(model) else ("spec", str(model.path))
    keys = [k for k in store.keys() if not a.only or k.startswith(tuple(a.only))]
    # a run with a specification writes beside the own table's outputs (which the runtime and the gate read), never
    # over them
    name = a.shaders.resolve().name + locate.output_suffix(model)
    out = None if a.check else (a.out or ROOT / "build/sm86/out" / name)
    if out:
        out.mkdir(parents=True, exist_ok=True)
    job = {"shaders": str(a.shaders), "out": str(out) if out else "", "seeds": a.flow_seeds, "glsl": a.glsl,
           "cli": a.cli, "cli_every": max(1, len(keys) // a.cli) if a.cli else 1}  # fmt: skip
    t0 = time.time()
    rows = run_pool(keys, init, job, a.jobs)
    s = summarise(rows, time.time() - t0, a.jobs)
    # a run over some keys (--only) keeps the whole folder's table and summary: it writes its own beside them
    table = ROOT / "build/sm86" / f"results-{name}{'-only' if a.only else ''}.tsv"
    write_table(rows, table)
    summary = table.with_name(f"summary-{name}{'-only' if a.only else ''}.json")
    summary.write_text(json.dumps(s, indent=1), encoding="utf-8")
    print_summary(s)
    print(f"table: {table.relative_to(ROOT).as_posix()}" + (f"; outputs: {out}" if out else ""))
    if out and a.pack != "no":
        write_pack(out, a.pack == "yes", bool(a.only))
    if not a.check:
        return 0
    bad = [f for f in s["failed"] if f["cause"] not in KNOWN_GAPS]
    bad_flow = {k: v for k, v in s["flow"].items() if k == "DIFF"}
    for f in bad:
        print(f"error: {f['count']} shader(s) fail: {f['cause']} (e.g. {f['key']}): fix it, or list the cause in "
              f"KNOWN_GAPS with why and which phase takes it")
    if bad_flow:
        print("error: a structured program runs other instructions on more branch outcomes (flow DIFF rows of the "
              "table): flow.py must refuse it")
    if s["cli"].get("DISAGREES"):
        print("error: the spirv-val program refused a module the library accepted (rows with cli != valid)")
    return 1 if bad or bad_flow or s["cli"].get("DISAGREES") else 0


if __name__ == "__main__":
    sys.exit(main())
