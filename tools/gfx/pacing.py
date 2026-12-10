"""Frame pacing of runs in a time window: how evenly the pictures went to the screen, and how long a finished picture
waited before it went.

doc: docs/dev/reference/vk-present.md#frame-pacing

Why: the present-mode and precise-wait settings (and late-frame and low-latency, removed after it) were each judged
by the same route measured with the setting one way and the other (docs/tested/settings.md). This reads, for each
run folder (one tools/gfx/hw_measure.py run: `build/hw/<label>-<route>/run<k>`), the back end's frame table
`<log>-vk-frames.tsv` and the guest's `<log>-frames.tsv` (runtime/app/frames.c), keeps the frames whose guest
present falls in the window, and prints per run and as the median over the runs of a label:
  host present interval  time between two presents of the present thread (shown_ms): mean, p50, p99, max, how many
                         over 17 and over 33 ms, and the commonest intervals at 1 ms (the cadence on the host side)
  display slot steps     the console's 60 Hz slots between two pictures: one period, two (the picture before was held
                         twice: a late frame), other (a new phase)
  wait before present    done_to_shown_ms: from the frame's GPU work done to the end of its present (its wait for the
                         slot, then the blit and the present call): what a lower latency shortens
  game present to slot   from the game's present call to the slot it was given, less the run's smallest such
                         difference (the two tables' clocks differ by a constant)
and the log's end-of-run counts of late frames ("a little late", "a period late or more"). Runs of the removed
late-frame = now (tree 401400c) show a little-late frame off the grid: its two steps count as "other", not as a picture
held two periods.

Run: uv run python tools/gfx/pacing.py build/hw/fifo-1-serve/run1 build/hw/fifo-2-serve/run1 ... [--from 99]
     [--to 133] [--label fifo]      (several --label groups: --group fifo=dir,dir --group mailbox=dir,dir)
"""

from __future__ import annotations

import argparse
import csv
import re
import statistics
import sys
from collections import Counter
from pathlib import Path

PERIOD_MS = 1000.0 / 60.0


def _pct(values: list[float], p: float) -> float:
    s = sorted(values)
    return s[min(len(s) - 1, int(len(s) * p))] if s else 0.0


def _table(path: Path) -> list[dict[str, str]]:
    with path.open(encoding="utf-8", newline="") as f:
        return list(csv.DictReader(f, delimiter="\t"))


def run_stats(folder: Path, t0: float, t1: float) -> dict[str, float | str]:
    """The pacing figures of one run folder between t0 and t1 seconds (the guest's present times)."""
    vk_path = next(folder.glob("*-vk-frames.tsv"))
    guest_path = next(p for p in folder.glob("*-frames.tsv") if "-vk-" not in p.name)
    vk = {int(r["frame"]): r for r in _table(vk_path)}
    guest = {int(r["frame"]): r for r in _table(guest_path)}
    ids = sorted(
        k
        for k, r in guest.items()
        if t0 * 1e3 <= float(r["present_ms"]) <= t1 * 1e3 and k in vk and k - 1 in vk and k - 1 in guest
    )
    if len(ids) < 10:
        raise SystemExit(f"{folder}: only {len(ids)} frames between {t0} and {t1} s")
    shown = [float(vk[k]["shown_ms"]) - float(vk[k - 1]["shown_ms"]) for k in ids]
    slots = [(int(vk[k]["display_ns"]) - int(vk[k - 1]["display_ns"])) / 1e6 for k in ids]
    wait = [float(vk[k]["done_to_shown_ms"]) for k in ids]
    base = min(float(r["display_ms"]) - float(r["present_ms"]) for r in guest.values())
    to_slot = [float(guest[k]["display_ms"]) - float(guest[k]["present_ms"]) - base for k in ids]
    one = sum(1 for x in slots if abs(x - PERIOD_MS) < 0.5)
    two = sum(1 for x in slots if abs(x - 2 * PERIOD_MS) < 0.5)
    cadence = Counter(round(x) for x in shown).most_common(4)
    out: dict[str, float | str] = {
        "frames": len(ids),
        "mean": statistics.fmean(shown),
        "p50": _pct(shown, 0.5),
        "p99": _pct(shown, 0.99),
        "max": max(shown),
        "over17": sum(1 for x in shown if x > 17),
        "over33": sum(1 for x in shown if x > 33.4),
        "cadence": ", ".join(f"{ms}: {n}" for ms, n in cadence),
        "slot_one": one,
        "slot_two": two,
        "slot_other": len(slots) - one - two,
        "wait_p50": _pct(wait, 0.5),
        "wait_p99": _pct(wait, 0.99),
        "to_slot_p50": _pct(to_slot, 0.5),
    }
    logs = [p for p in folder.glob("*.log") if p.stem.startswith("boot-")]
    text = logs[0].read_text(encoding="utf-8", errors="replace") if logs else ""
    m = re.search(r"(\d+) presents, (\d+) a little late \([^)]*\), (\d+) a period late", text)
    out["log_late"] = f"{m.group(2)} / {m.group(3)}" if m else "-"
    m = re.search(r"vk present: swapchain [^\n]*", text)
    out["swapchain"] = m.group(0)[len("vk present: swapchain ") :] if m else "-"
    return out


NUM = ("frames", "mean", "p50", "p99", "max", "over17", "over33", "slot_one", "slot_two", "slot_other", "wait_p50",
       "wait_p99", "to_slot_p50")  # fmt: skip


def print_group(label: str, runs: list[tuple[Path, dict]]) -> None:
    print(f"\n### {label}: {len(runs)} runs\n")
    print("| run | frames | present interval mean / p50 / p99 / max (ms) | over 17 / 33 | host cadence (ms: n) "
          "| slots 1 / 2 / other | wait before present p50 / p99 (ms) | game present to slot p50 | log late |")
    print("|---|---|---|---|---|---|---|---|---|")
    for folder, s in runs:
        print(f"| {folder.parent.name}/{folder.name} | {s['frames']} | {s['mean']:.2f} / {s['p50']:.2f} / "
              f"{s['p99']:.2f} / {s['max']:.1f} | {s['over17']} / {s['over33']} | {s['cadence']} | "
              f"{s['slot_one']} / {s['slot_two']} / {s['slot_other']} | {s['wait_p50']:.2f} / {s['wait_p99']:.2f} | "
              f"{s['to_slot_p50']:.2f} | {s['log_late']} |")
    med = {k: statistics.median(float(s[k]) for _, s in runs) for k in NUM}
    print(f"| **median** | {med['frames']:.0f} | {med['mean']:.2f} / {med['p50']:.2f} / {med['p99']:.2f} / "
          f"{med['max']:.1f} | {med['over17']:.0f} / {med['over33']:.0f} | | {med['slot_one']:.0f} / "
          f"{med['slot_two']:.0f} / {med['slot_other']:.0f} | {med['wait_p50']:.2f} / {med['wait_p99']:.2f} | "
          f"{med['to_slot_p50']:.2f} | |")
    modes = sorted({str(s["swapchain"]) for _, s in runs})
    print(f"\nswapchain: {'; '.join(modes)}")


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("folders", nargs="*", type=Path, help="run folders of one label")
    ap.add_argument("--group", action="append", default=[], help="label=folder,folder,... (several groups)")
    ap.add_argument("--label", default="runs")
    ap.add_argument("--from", dest="t0", type=float, default=99.0, help="window start, seconds (the serve: 100 s)")
    ap.add_argument("--to", dest="t1", type=float, default=133.0, help="window end, seconds")
    args = ap.parse_args(argv)
    groups = [(args.label, args.folders)] if args.folders else []
    for g in args.group:
        label, _, dirs = g.partition("=")
        groups.append((label, [Path(d) for d in dirs.split(",") if d]))
    if not groups:
        ap.error("no run folder given")
    print(f"window {args.t0:g} to {args.t1:g} s of each run")
    for label, folders in groups:
        print_group(label, [(f, run_stats(f, args.t0, args.t1)) for f in folders])
    return 0


if __name__ == "__main__":
    sys.exit(main())
