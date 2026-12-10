"""Measure what a run of the game uses of the hardware on a fixed route: host RAM, GPU memory, CPU time per thread.

Why: a change to how the runtime uses memory or the CPU is judged by the same route measured before and after
(docs/dev/reference/memory-budget.md#how-to-measure). This runs a route several times, each run from the same
save state, and prints the medians of the runtime's own account at the end of the run (`<log>-mem.tsv`,
`<log>-cpu.tsv`) beside what the system reports from outside the process while it runs: the process's private
working set and commit charge, and (Windows) the GPU memory the system counts for the process, dedicated and shared
(the `GPU Process Memory` performance counters, the figures the Task Manager shows).

Routes (pad scripts under docs/dev/game/routes/, each from a fixed save state so runs are comparable):
  menu       a save that finished the tutorial: title movie, title screen, then 60 s standing on the main menu
  practice   an empty save: title movie, title screen, then 60 s standing on the practice court (the tutorial)
  tournament a save that finished the tutorial: main menu, Torneio with the defaults, then 60 s in the first match
             on the stadium grass court, waiting to serve
  adventure  a save that finished the tutorial: main menu, Aventura, a new game, then the story's opening movie
             (2560x1440 VP9) through its captions to its end
  serve      the tournament route with a serve at 100 s and the rally after it: the steady match of the frame-pacing
             measurements (tools/gfx/pacing.py reads its tables; docs/dev/reference/vk-present.md#frame-pacing)
A run opens the game's window (never full screen), without sound (`--audio null`: the console's timing is kept),
and ends by itself (`--seconds`). While another mtf-recomp is running the tool waits: two runs at once would
measure each other.

Run: uv run python tools/gfx/hw_measure.py --route menu --label before [--runs 3] [--save build/save-vk]
     [--exe build/bin/avx2/mtf-recomp.exe] [--opt "--vk-pools mirror"] [--shots 5400,5700] [--seconds N]
Output: build/hw/<label>-<route>/run<k>/ (log, tables, screenshots, save copy) and summary.json; a Markdown table of
the medians on stdout. Nothing of the game leaves build/.
"""

from __future__ import annotations

import argparse
import csv
import json
import os
import shutil
import statistics
import subprocess
import sys
import threading
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
ROUTES = {
    # name: (pad script, needs a save, seconds, frames to save as screenshots)
    "menu": ("docs/dev/game/routes/main-menu.txt", True, 100, "5400,5700"),
    "practice": ("docs/dev/game/routes/practice-vk.txt", False, 100, "5400,5700"),
    "tournament": ("docs/dev/game/routes/tournament-vk.txt", True, 150, "8000,8600"),
    "adventure": ("docs/dev/game/routes/adventure-story-vk.txt", True, 380, "4800,12600,18000"),
    "serve": ("docs/dev/game/routes/tournament-serve-vk.txt", True, 135, "5700,6300,7200"),
}
EARLY_S = 10  # a run that ends before this with an error is the known start-up fault (boot.md#known-problems): again
EXE_NAME = "mtf-recomp.exe" if os.name == "nt" else "mtf-recomp"


def others_running() -> int:
    """How many mtf-recomp processes run now (another agent's or the owner's game)."""
    if os.name != "nt":
        out = subprocess.run(["pgrep", "-c", "-x", "mtf-recomp"], capture_output=True, text=True).stdout.strip()
        return int(out or 0)
    out = subprocess.run(
        ["tasklist", "/FI", f"IMAGENAME eq {EXE_NAME}", "/FO", "CSV", "/NH"], capture_output=True, text=True
    ).stdout
    return sum(1 for line in out.splitlines() if EXE_NAME in line)


def system_load() -> dict:
    """The computer's other load when a run starts (Windows): total CPU use over a second and free RAM."""
    if os.name != "nt":
        return {}
    ps = (
        "$c=(Get-Counter '\\Processor(_Total)\\% Processor Time' -SampleInterval 1).CounterSamples[0].CookedValue;"
        "$m=(Get-CimInstance Win32_OperatingSystem).FreePhysicalMemory;"
        "Write-Output ([string]::Format([Globalization.CultureInfo]::InvariantCulture,'{0:F1} {1}',$c,$m))"
    )
    try:
        out = subprocess.run(
            ["powershell", "-NoProfile", "-Command", ps], capture_output=True, text=True, timeout=30
        ).stdout.split()
        return {"cpu_percent_before": float(out[0]), "ram_free_mib_before": int(out[1]) // 1024}
    except (ValueError, IndexError, subprocess.TimeoutExpired):
        return {}


def sample_outside(pid: int) -> dict | None:
    """What the system counts for the process now (Windows): working sets, commit, GPU dedicated and shared memory."""
    if os.name != "nt":
        return None
    ps = (
        f"$p=Get-Process -Id {pid} -ErrorAction Stop;"
        f"$g=(Get-Counter '\\GPU Process Memory(pid_{pid}_*)\\Dedicated Usage',"
        f"'\\GPU Process Memory(pid_{pid}_*)\\Shared Usage'"
        " -ErrorAction SilentlyContinue).CounterSamples;"
        "$d=($g|Where-Object Path -like '*dedicated usage'|Measure-Object CookedValue -Sum).Sum;"
        "$s=($g|Where-Object Path -like '*shared usage'|Measure-Object CookedValue -Sum).Sum;"
        '$w=(Get-CimInstance Win32_PerfRawData_PerfProc_Process -Filter "IDProcess=$($p.Id)").WorkingSetPrivate;'
        'Write-Output "$($p.WorkingSet64) $($p.PrivateMemorySize64) $w $([int64]$d) $([int64]$s)"'
    )
    try:
        out = subprocess.run(
            ["powershell", "-NoProfile", "-Command", ps], capture_output=True, text=True, timeout=30
        ).stdout.split()
        ws, commit, wsp, ded, shr = (int(x) for x in out[:5])
    except (ValueError, subprocess.TimeoutExpired):
        return None
    return {"working_set": ws, "commit": commit, "private_working_set": wsp, "gpu_dedicated": ded, "gpu_shared": shr}


def read_account(log: Path) -> dict:
    """The end-of-run account of a log: {table: {row: (committed, resident)}}, the CPU table, and lines of the log."""
    out: dict = {"mem": {}, "cpu": [], "log": {}}
    mem = log.with_name(log.stem + "-mem.tsv")
    if mem.exists():
        with mem.open(encoding="utf-8") as f:
            parent = ""
            for row in csv.DictReader(f, delimiter="\t"):
                if row["when"] != "end":
                    continue
                name = row["row"].strip()
                if row["row"].startswith(" "):  # a part: the same part name exists under several parents
                    name = f"{parent}: {name}"
                else:
                    parent = name
                out["mem"].setdefault(row["table"], {})[name] = (int(row["committed"]), int(row["resident"]))
    cpu = log.with_name(log.stem + "-cpu.tsv")
    if cpu.exists():
        with cpu.open(encoding="utf-8") as f:
            out["cpu"] = list(csv.DictReader(f, delimiter="\t"))
    keep = (
        "frames: ",
        "vk present: frame times",
        "vk: shaders ",
        "cpu account: wait",
        "cpu account: CPU time",
        "vk tex: ",
        "vk pool: mirrors at the end",
        "vk: ",
        "kernel: process exit",
    )
    for line in log.read_text(encoding="utf-8", errors="replace").splitlines():
        text = line.split("] ", 1)[-1].split(" ", 1)[-1]
        for k in keep:
            if text.startswith(k):
                out["log"].setdefault(k, []).append(text)
    return out


def one_run(args, route: str, folder: Path) -> dict:
    script, needs_save, seconds, shots = ROUTES[route]
    seconds = args.seconds or seconds
    if folder.exists():
        shutil.rmtree(folder)
    (folder / "shots").mkdir(parents=True)
    save = folder / "save"
    if needs_save:
        shutil.copytree(ROOT / args.save, save)
    else:
        save.mkdir()
    cmd = [
        str(ROOT / args.exe),
        "--gpu",
        "vulkan",
        "--audio",
        "null",
        "--window-focus",   # behind what the owner works in (docs/dev/reference/window.md#the-focus)
        "0",
        "--pad-script",
        str(ROOT / script),
        "--save-dir",
        str(save),
        "--seconds",
        str(seconds),
        "--timeout",
        str(seconds + 90),
        "--log-dir",
        str(folder),
        "--shot-dir",
        str(folder / "shots"),
        "--shots",
        args.shots or shots,
        *args.opt.split(),
    ]
    for attempt in range(1, 4):
        res = _attempt(folder, cmd, seconds)
        if res["exit"] == 0 or res["wall_s"] >= EARLY_S or attempt == 3:
            break
        print(f"  the game ended after {res['wall_s']} s (exit {res['exit']}): the start-up fault, again", flush=True)
        for f in folder.glob("boot-*"):
            f.unlink()
        shutil.rmtree(save, ignore_errors=True)
        if needs_save:
            shutil.copytree(ROOT / args.save, save)
        else:
            save.mkdir()
    res["attempts"], res["opt"] = attempt, args.opt
    (folder / "result.json").write_text(json.dumps(res, indent=1), encoding="utf-8")
    return res


def _attempt(folder: Path, cmd: list[str], seconds: int) -> dict:
    """One start of the game, once no other is running."""
    while True:  # a shared PC: the check again after the load sample, which takes 2-3 s another run may start in
        if others_running():
            print("another mtf-recomp is running: waiting", flush=True)
            while others_running():
                time.sleep(2)
        load = system_load()
        if not others_running():
            break
    t0 = time.time()
    proc = subprocess.Popen(cmd, cwd=ROOT, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    samples: list[dict] = []

    def sampler() -> None:
        while proc.poll() is None:
            s = sample_outside(proc.pid)
            if s and proc.poll() is None:
                s["t"] = round(time.time() - t0, 1)
                samples.append(s)
            time.sleep(4)

    th = threading.Thread(target=sampler, daemon=True)
    th.start()
    try:
        code = proc.wait(timeout=seconds + 150)
    except subprocess.TimeoutExpired:
        proc.kill()  # never leave a process behind
        code = proc.wait()
    th.join(timeout=40)
    logs = sorted(folder.glob("boot-*.log"))
    return {
        "exit": code,
        "wall_s": round(time.time() - t0, 1),
        "load": load,
        "samples": samples,
        "account": read_account(logs[-1]) if logs else {},
        "log": logs[-1].name if logs else None,
    }


def med(values: list[float]) -> float:
    return statistics.median(values) if values else 0.0


def summarize(runs: list[dict]) -> dict:
    """Medians over the runs: the outside samples' last and peak values, the account's rows, CPU by thread name."""
    out: dict = {"outside": {}, "mem": {}, "cpu": {}}
    for key in ("working_set", "private_working_set", "commit", "gpu_dedicated", "gpu_shared"):
        last = [r["samples"][-1][key] for r in runs if r["samples"]]
        peak = [max(s[key] for s in r["samples"]) for r in runs if r["samples"]]
        out["outside"][key] = {"last": med(last), "peak": med(peak)}
    tables: dict = {}
    for r in runs:
        for table, rows in r["account"].get("mem", {}).items():
            for row, (c, res) in rows.items():
                tables.setdefault(table, {}).setdefault(row, []).append((c, res))
    for table, rows in tables.items():
        out["mem"][table] = {row: (med([v[0] for v in vals]), med([v[1] for v in vals])) for row, vals in rows.items()}
    cpu: dict = {}
    for r in runs:
        per: dict = {}
        for t in r["account"].get("cpu", []):
            label = t["label"].split(":")[0] if t["label"] else t["thread"]
            name = label if t["thread"].startswith("guest-") else t["thread"]
            per[name] = per.get(name, 0.0) + (
                float(t["cpu_s"]) if "cpu_s" in t else float(t["user_s"]) + float(t["kernel_s"])
            )
        for name, s in per.items():
            cpu.setdefault(name, []).append(s)
    out["cpu"] = {name: med(v) for name, v in cpu.items() if len(v) * 2 > len(runs)}
    return out


def print_tables(label: str, route: str, runs: list[dict], s: dict) -> None:
    mib = 1048576.0
    print(f"\n### {label}, route {route}: medians of {len(runs)} runs (exit codes {[r['exit'] for r in runs]})\n")
    print("| Seen from outside the process | last sample, MiB | peak, MiB |\n|---|---|---|")
    for key, v in s["outside"].items():
        print(f"| {key.replace('_', ' ')} | {v['last'] / mib:.0f} | {v['peak'] / mib:.0f} |")
    for table, rows in s["mem"].items():
        print(f"\n| {table}: row of the account at the end | committed, MiB | in RAM, MiB |\n|---|---|---|")
        for row, (c, res) in rows.items():
            print(f"| {row} | {c / mib:.1f} | {res / mib:.1f} |")
    print("\n| Thread | CPU s (median) |\n|---|---|")
    for name, v in sorted(s["cpu"].items(), key=lambda kv: -kv[1]):
        if v >= 0.3:
            print(f"| {name} | {v:.2f} |")
    print(f"| every thread | {sum(s['cpu'].values()):.2f} |")
    for r in runs:
        for k in ("frames: ", "vk present: frame times"):
            for line in r["account"].get("log", {}).get(k, []):
                print(f"- {line}")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--route", required=True, choices=sorted(ROUTES))
    ap.add_argument("--label", required=True, help="names the output folder: build/hw/<label>-<route>")
    ap.add_argument("--runs", type=int, default=3)
    ap.add_argument("--save", default="build/save-vk", help="the save state copied for routes that need one")
    ap.add_argument("--exe", default=f"build/bin/avx2/{EXE_NAME}")
    ap.add_argument("--opt", default="", help="more options for the game, in one string")
    ap.add_argument("--shots", default="", help="frames to save as screenshots (default: the route's)")
    ap.add_argument("--seconds", type=int, default=0, help="the run's length (default: the route's)")
    ap.add_argument(
        "--again", action="store_true", help="run nothing: print the tables of the runs already in the folder"
    )
    args = ap.parse_args()
    base = ROOT / "build" / "hw" / f"{args.label}-{args.route}"
    runs = []
    if args.again:
        for folder in sorted(base.glob("run*")):
            res = json.loads((folder / "result.json").read_text(encoding="utf-8"))
            if res.get("log"):
                res["account"] = read_account(folder / res["log"])
            runs.append(res)
    for k in range(1, 0 if args.again else args.runs + 1):
        print(f"run {k} of {args.runs}: {args.route}", flush=True)
        runs.append(one_run(args, args.route, base / f"run{k}"))
        print(
            f"  exit {runs[-1]['exit']} after {runs[-1]['wall_s']} s, {len(runs[-1]['samples'])} outside samples",
            flush=True,
        )
    s = summarize(runs)
    (base / "summary.json").write_text(
        json.dumps({"label": args.label, "route": args.route, "opt": args.opt, "summary": s}, indent=1),
        encoding="utf-8",
    )
    print_tables(args.label, args.route, runs, s)
    return 0 if all(r["exit"] == 0 for r in runs) else 1


if __name__ == "__main__":
    sys.exit(main())
