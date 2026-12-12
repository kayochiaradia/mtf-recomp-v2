"""Join a run's frame-link TSV into controller change, consuming step, first possible picture and Vulkan flip.

The sampler and lifted HID reader share a sampling number. The draw and flip share a base-picture ID. Keeping those
joins independent of thread publication order distinguishes an unread press, a skipped draw and an unshown picture.
Run: uv run python tools/gfx/frame_link.py <log>-frame-link.tsv
The table goes to stdout and press latency percentiles (milliseconds, successful known links only) to stderr.
doc: docs/dev/reference/frame-pipeline.md#frame-link
"""

from __future__ import annotations

import argparse
import csv
import sys
from bisect import bisect_left, bisect_right
from collections import defaultdict
from pathlib import Path

COLUMNS = ("event ns tid step frame uncertain job part slot_ns generation pad style sample buttons "
           "image gpu_ns window_frame").split()
OUTPUT = "pad style sample kind sample_ns step read_ns frame draw_ns flip_ns status".split()


def join(path: Path) -> list[dict]:
    changes, reads, draws = defaultdict(list), [], []
    flips, pictures = {}, {}
    skipped, unknown_pictures = [], []
    end = None
    with path.open(encoding="utf-8", newline="") as file:
        table = csv.DictReader(file, delimiter="\t")
        if table.fieldnames != COLUMNS:
            raise ValueError("unexpected frame-link TSV header")
        for row in table:
            event = row.pop("event")
            if event not in {"sample", "read", "skip", "draw", "picture", "flip", "repeat", "end"}:
                continue
            r = {k: int(v) for k, v in row.items()}
            if event == "sample":
                changes[r["pad"]].append(r)
            elif event == "read":
                reads.append(r)
            elif event == "draw" and r["step"] and not r["uncertain"]:
                draws.append((r["step"], r["ns"], r["frame"]))
            elif event == "skip" and not r["uncertain"]:
                skipped.append(r["step"])
            elif event == "picture":
                if r["uncertain"]:
                    unknown_pictures.append(r["ns"])
                else:
                    pictures[r["frame"]] = (r["step"], r["ns"])
            elif event in {"flip", "repeat"}:
                f = r["frame"]
                flips[f] = min(flips.get(f, r["ns"]), r["ns"])
            elif event == "end":
                end = r["sample"]
    if end is None or end:
        raise ValueError(f"incomplete frame-link trace ({'missing end row' if end is None else f'{end} rows lost'})")

    numbers = {}
    for pad, samples in changes.items():
        samples.sort(key=lambda r: r["sample"])
        numbers[pad] = [r["sample"] for r in samples]
    draws.sort()
    skipped.sort()
    unknown_pictures.sort()
    first_read = {}
    for r in sorted(reads, key=lambda r: r["ns"]):
        pad = r["pad"]
        i = bisect_right(numbers.get(pad, []), r["sample"]) - 1
        if i < 0:
            continue
        s = changes[pad][i]
        if s["ns"] <= r["ns"] and s["style"] in (0, r["style"]) and s["buttons"] == r["buttons"]:
            first_read.setdefault((pad, i), r)

    rows = []
    for pad, samples in changes.items():
        previous = 0
        for i, s in enumerate(samples):
            buttons = s["buttons"]
            kind = "press" if buttons & ~previous else "release" if previous & ~buttons else "state"
            previous = buttons
            row = dict.fromkeys(OUTPUT, "")
            row.update(pad=pad, style=s["style"], sample=s["sample"], kind=kind, sample_ns=s["ns"], status="unread")
            rows.append(row)
            r = first_read.get((pad, i))
            if r is None:
                continue
            row.update(step=r["step"] or "", read_ns=r["ns"], status="uncertain")
            if r["uncertain"] or not r["step"] or r["frame"]:
                continue
            j = bisect_left(draws, (r["step"], r["ns"], 0))
            if j == len(draws):
                row["status"] = "no-picture"
                continue
            step, ns, frame = draws[j]
            # Crossing a step boundary needs an explicit skip for each pass that supplied no picture.
            if bisect_left(skipped, step) - bisect_left(skipped, r["step"]) != step - r["step"]:
                continue
            present_step, present_ns = pictures.get(frame, (step, ns))
            unknown = bisect_left(unknown_pictures, r["ns"])
            if present_step != step or (unknown < len(unknown_pictures) and unknown_pictures[unknown] <= present_ns):
                continue
            row.update(frame=frame, draw_ns=ns, status="unflipped")
            if frame in pictures and frame in flips and flips[frame] >= present_ns >= ns >= r["ns"]:
                row.update(flip_ns=flips[frame], status="linked")
    return sorted(rows, key=lambda row: row["sample_ns"])


def report(rows, output, summary):
    table = csv.DictWriter(output, fieldnames=OUTPUT, delimiter="\t", lineterminator="\n")
    table.writeheader()
    table.writerows(rows)
    times = sorted((r["flip_ns"] - r["sample_ns"]) / 1e6 for r in rows
                   if r["kind"] == "press" and r["status"] == "linked")
    quantiles = [f"p{p}={times[len(times) * p // 100]:.3f}" if times else f"p{p}=n/a" for p in (10, 50, 90)]
    print(f"press to flip (ms), n={len(times)}", *quantiles, file=summary)


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("trace", type=Path)
    args = parser.parse_args()
    try:
        report(join(args.trace), sys.stdout, sys.stderr)
    except (ValueError, OSError, TypeError) as e:
        parser.exit(1, f"{args.trace}: {e}\n")


if __name__ == "__main__":
    main()
