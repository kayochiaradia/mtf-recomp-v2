"""Frame-time statistics of a run with the Vulkan back end, per scene (a range of frames).

doc: docs/dev/reference/vk-present.md#frame-statistics

Why: the log's end-of-run line mixes the boot, the loads and the scenes; a measurement names a scene. This reads
<log>-vk-frames.tsv (one line per frame shown: frame, display_ns, queued_to_done_ms, done_to_shown_ms, shown_ms,
gpu_ms, then what the back end did since the previous line: pipelines, pipeline_ms, upload_mib, record_ms,
game_wait_ms; runtime/gfx/vk/vk_present.c) and <log>-frames.tsv (the guest's presents, including presenting-thread
CPU time and kernel waits, docs/dev/reference/threads.md#wait-counters), and prints per scene:
frames, fps, frame-time p50/p90/p99/max, frames over 17, 20 and
33 ms, the GPU work per frame, the presenting thread's CPU time, and the longest hitches with what happened in them.

Run: uv run python tools/gfx/frame_stats.py build/logs/<run>.log --scene title:900-1500 --scene court:2700-3300
     [--hitches 10]
"""

from __future__ import annotations

import argparse
import csv
import sys
from pathlib import Path


def _pct(values: list[float], p: float) -> float:
    s = sorted(values)
    return s[min(len(s) - 1, int(len(s) * p))] if s else 0.0


def _read(path: Path) -> list[dict[str, str]]:
    with path.open(encoding="utf-8", newline="") as f:
        # A running game can flush a partial line, even in the middle of a numeric field.
        lines = (line for line in f if line.endswith(("\n", "\r")))
        return list(csv.DictReader(lines, delimiter="\t"))


def _completion(row: dict[str, str]) -> str:
    """The old queued-to-done interval ended when the presenter noticed completion."""
    if row.get("queued_to_ready_ms") and row.get("ready_to_observed_ms"):
        return (f", queued to ready {row['queued_to_ready_ms']} ms, "
                f"ready to presenter {row['ready_to_observed_ms']} ms")
    if row.get("queued_to_done_ms") and row.get("present_to_done_ms"):
        # Guest enqueue precedes image recording. Allow for rounding both timestamps to milliseconds.
        lower = float(row["queued_to_done_ms"]) - float(row["present_to_done_ms"]) - 0.001
        if lower > 0.001:
            return f", ready to presenter at least {lower:.3f} ms"
    return ""


def scene_stats(vk: list[dict[str, str]], guest: dict[int, float], lo: int, hi: int) -> dict[str, object]:
    """Statistics of frames lo..hi (inclusive) of the Vulkan frame table."""
    rows = [r for r in vk if lo <= int(r["frame"]) <= hi]
    shown = [float(r["shown_ms"]) for r in rows]
    gaps = [b - a for a, b in zip(shown, shown[1:], strict=False)]
    gpu = [float(r["gpu_ms"]) for r in rows if float(r["gpu_ms"]) >= 0]
    cpu = [guest[int(r["frame"])] for r in rows if int(r["frame"]) in guest]
    hitches = sorted(((g, rows[i + 1]) for i, g in enumerate(gaps) if g > 17.0), key=lambda h: -h[0])
    span = shown[-1] - shown[0] if len(shown) > 1 else 0.0
    return {
        "frames": len(rows),
        "fps": (len(gaps) * 1000.0 / span) if span else 0.0,
        "p50": _pct(gaps, 0.5),
        "p90": _pct(gaps, 0.9),
        "p99": _pct(gaps, 0.99),
        "max": max(gaps, default=0.0),
        "over17": len(hitches),
        "over20": sum(1 for g in gaps if g > 20.0),
        "over33": sum(1 for g in gaps if g > 33.4),
        "gpu_mean": sum(gpu) / len(gpu) if gpu else -1.0,
        "gpu_p99": _pct(gpu, 0.99),
        "cpu_mean": sum(cpu) / len(cpu) if cpu else -1.0,
        "hitches": hitches,
    }


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("log", type=Path, help="the run's log (build/logs/<run>.log)")
    ap.add_argument("--scene", action="append", default=[], help="name:first-last (frames, inclusive)")
    ap.add_argument("--hitches", type=int, default=10, help="hitches listed per scene")
    a = ap.parse_args(argv)
    base = a.log.with_suffix("")
    vk_path, guest_path = Path(f"{base}-vk-frames.tsv"), Path(f"{base}-frames.tsv")
    if not vk_path.exists():
        print(f"frame_stats: {vk_path} is missing: run with --gpu vulkan", file=sys.stderr)
        return 2
    vk = _read(vk_path)
    if not vk or "gpu_ms" not in vk[0]:
        print(f"frame_stats: {vk_path} has no gpu_ms column: a run of an older build", file=sys.stderr)
        return 2
    guest_rows = {int(r["frame"]): r for r in _read(guest_path)} if guest_path.exists() else {}
    guest = {frame: float(r["thread_cpu_ms"]) for frame, r in guest_rows.items()}
    scenes = a.scene or [f"all:{vk[0]['frame']}-{vk[-1]['frame']}"]
    for sc in scenes:
        name, _, rng = sc.partition(":")
        lo, _, hi = rng.partition("-")
        s = scene_stats(vk, guest, int(lo), int(hi))
        print(f"{name} (frames {lo}-{hi}): {s['frames']} frames, {s['fps']:.1f} fps; frame time p50 {s['p50']:.2f} "
              f"p90 {s['p90']:.2f} p99 {s['p99']:.2f} max {s['max']:.2f} ms; over 17/20/33 ms: {s['over17']}/"
              f"{s['over20']}/{s['over33']}; GPU work mean {s['gpu_mean']:.2f} p99 {s['gpu_p99']:.2f} ms; presenting "
              f"thread CPU {s['cpu_mean']:.2f} ms")
        for gap, r in s["hitches"][: a.hitches]:  # type: ignore[index]
            waits = guest_rows.get(int(r["frame"]), {})
            mutex = ""
            if waits.get("mutex_sleeps"):
                mutex = (f", {waits['mutex_sleeps']} mutex sleeps, hand-over {waits['mutex_handover_ms']} ms total "
                         f"({waits['mutex_handover_max_ms']} ms max), kern_lock waited {waits['kern_lock_wait_ms']} ms "
                         f"across {waits['kern_lock_contended']} acquisitions")
            if waits.get("mutex_spin_ms"):
                mutex += (f", mutex spin {waits['mutex_spin_handovers']} hand-overs without sleep, "
                          f"{waits['mutex_spin_timeouts']} timeouts into sleep, {waits['mutex_spin_ms']} ms polling")
            display = ""
            if r.get("wsi_ms"):
                display = (f", display attempt (ms) acquire {r['acquire_ms']}, slot {r['slot_wait_ms']}, "
                           f"compose {r['compose_ms']}, present lock {r['present_lock_ms']}, "
                           f"WSI {r['wsi_ms']}, fence {r['fence_ms']}")
            print(f"  hitch: frame {r['frame']} {gap:.1f} ms after the previous: GPU {float(r['gpu_ms']):.2f} ms, "
                  f"{r.get('pipelines', '?')} pipelines in {r.get('pipeline_ms', '?')} ms, "
                  f"{r.get('upload_mib', '?')} MiB uploaded, recording {r.get('record_ms', '?')} ms, "
                  f"the game waited {r.get('game_wait_ms', '?')} ms{mutex}{_completion(r)}{display}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
