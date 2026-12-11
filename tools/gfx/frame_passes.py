"""List the draws, transfers and texture consumers of a Vulkan frame trace in execution order.

Use this to locate the scene-to-output composite and the views drawn after it at different game render sizes.
Run: uv run python tools/gfx/frame_passes.py RUN.log [--frame N]
Output is TSV. Keep it under build/ beside the trace. See docs/dev/reference/vk-backend.md#the-frame-trace.
"""

import argparse
import csv
import re
import sys
from collections import defaultdict
from collections.abc import Iterable
from dataclasses import dataclass, field
from pathlib import Path

COMMAND = re.compile(r"\bvk trace f(\d+): (.*)")
DUMP = re.compile(r"\bvk trace: view (\d+) \([^)]*\), (\d+x\d+) (?:depth )?layer (\d+) format (\d+)(.*)")
STORAGE = re.compile(r"\(storage (0x[\da-f]+\+0x[\da-f]+),")
DRAW = re.compile(
    r"draw (\d+): .*? fs (\S+).*?; targets ([\d ]+) depth (\d+) \((\d+x\d+)\); viewport (.*?) depth .*?; "
    r"blend \S+ mask (\S+); .*?depth test (\d+) write (\d+) func \d+, stencil (\d+)"
)
BIND = re.compile(r"\s+\S+ binding \d+ \(([^)]+)\): .*? -> view (\d+)")
TRANSFER = re.compile(r"(ClearTexture|CopyBufferToTexture|CopyTextureToBuffer|CopyTextureToTexture "
                      r"(?:source|destination)): view (\d+) \((\d+x\d+)\)")
CLEAR = re.compile(r"Clear(?:DepthStencil .*?depth view (\d+)|Color target \d+ \(view (\d+)\)), "
                   r"rect (-?\d+,-?\d+) (\d+)x(\d+)")
PRESENT = re.compile(r"present view (\d+), crop (\S+ \S+)")
DEVICE_RECT = re.compile(r"; device viewport0 (\S+ \S+); scissor0 (\S+ [^;\s]+)")


@dataclass
class View:
    size: str
    layer: int
    fmt: int
    storage: str | None


@dataclass
class Pass:
    op: str
    targets: tuple[int, ...] = ()
    depth: int = 0
    size: str = ""
    area: str = ""
    state: str = ""
    draws: int = 0
    first: str = ""
    last: str = ""
    reads: set[int] = field(default_factory=set)
    writes: set[int] = field(default_factory=set)
    images: set[int] = field(default_factory=set)
    device_viewport: str = ""
    scissor: str = ""
    composite: bool = False

    def draw_group(self):
        return (self.op, self.targets, self.depth, self.size, self.area, self.state,
                self.device_viewport, self.scissor, self.composite)


def operation(line: str) -> Pass | None:
    if m := DRAW.match(line):
        _, shader, colors, z, size, viewport, mask, test, write, stencil = m.groups()
        targets = tuple(map(int, colors.split()))
        p = Pass("draw", targets, int(z), size, viewport, f"{test}/{write}/{stencil} {mask}", 1, shader, shader)
        if rect := DEVICE_RECT.search(line):
            p.device_viewport, p.scissor = rect.groups()
        p.composite = line.endswith("; scene composite")
        p.writes.update(v for i, v in enumerate(targets) if v and int(mask, 0) & (15 << (4 * i)))
        if p.depth and int(test):
            p.reads.add(p.depth)
            if int(write):
                p.writes.add(p.depth)
        return p
    if m := TRANSFER.match(line):
        name, view, size = m.groups()
        p = Pass(name, size=size)
        access = p.reads if name in ("CopyTextureToBuffer", "CopyTextureToTexture source") else p.writes
        access.add(int(view))
        return p
    if m := CLEAR.match(line):
        depth, color, origin, width, height = m.groups()
        p = Pass("ClearDepthStencil" if depth else "ClearColor", area=f"{origin} {width}x{height}")
        disabled = depth and re.search(r"depth mask 0\) stencil \d+ mask 0(?:x0)?:", line)
        if int(width) and int(height) and not disabled:
            p.writes.add(int(depth or color))
        return p
    if m := PRESENT.match(line):
        return Pass("present", area=m[2], reads={int(m[1])})
    if line.startswith("dispatch "):
        size, shader = line.removeprefix("dispatch ").split(": cs ")
        return Pass("dispatch", size=size, first=shader, last=shader)
    if line.startswith(("draw:", "draw of program")):
        return Pass("skipped draw")
    if line.startswith(("draw ", "Copy", "Clear", "present ")):
        raise ValueError(f"unrecognized trace command: {line}")
    return None


# doc: docs/dev/reference/vk-backend.md#the-frame-trace
def parse(lines: Iterable[str], frame: int | None, per_draw: bool = False) -> tuple[int, list[Pass], dict[int, View]]:
    passes: list[Pass] = []
    views: dict[int, View] = {}
    sampled: set[int] = set()
    images: set[int] = set()
    selected = False
    for line in lines:
        m = COMMAND.search(line)
        if not m:
            if selected and (dump := DUMP.search(line)):
                ident, size, layer, fmt, rest = dump.groups()
                storage = STORAGE.search(rest)
                views.setdefault(int(ident), View(size, int(layer), int(fmt), storage[1] if storage else None))
            continue
        n = int(m[1])
        if frame is None:
            frame = n
        if selected and n != frame:
            break
        selected = n == frame
        if not selected:
            continue
        body = m[2]
        if binding := BIND.match(body):
            view = int(binding[2])
            if view:
                (images if "image" in binding[1].lower() else sampled).add(view)
        elif p := operation(body):
            if p.op in ("draw", "dispatch"):
                p.reads.update(sampled)
                p.images.update(images)
            sampled.clear()
            images.clear()
            if passes and p.op == "draw" and not per_draw:
                prev = passes[-1]
                if prev.draw_group() == p.draw_group():
                    prev.draws += 1
                    prev.last = p.last
                    prev.reads.update(p.reads)
                    prev.images.update(p.images)
                    continue
            passes.append(p)
    if not passes or passes[-1].op != "present" or frame is None:
        raise ValueError("no complete traced frame ending in present; check the log and --frame")
    return frame, passes, views


def rows(passes: list[Pass], views: dict[int, View]):
    # Find the next explicitly logged reader. Several writes can precede that read (partial draws and blends).
    # An equal allocation, extent and first layer suggests an alias; old logs do not give the sampled mip range.
    def labels(ids: Iterable[int]) -> str:
        return " ".join(f"{v}:{views[v].size}/fmt{views[v].fmt}" if v in views else str(v) for v in ids)

    next_read: dict[int, int] = {}
    aliases: dict[tuple[str, str, int], set[int]] = defaultdict(set)
    for ident, v in views.items():
        if v.storage:
            aliases[v.storage, v.size, v.layer].add(ident)
    result = []
    for i in range(len(passes) - 1, -1, -1):
        p = passes[i]
        consumers = []
        for w in sorted(p.writes):
            v = views.get(w)
            candidates = {w}
            if v and v.storage:
                candidates = aliases[v.storage, v.size, v.layer]
            matches = [(next_read[r], r != w, r) for r in candidates if r in next_read]
            if matches:
                row, alias, reader = min(matches)
                consumers.append(f"{w}->{row}" + (f"(alias? {reader})" if alias else ""))
        for r in p.reads:
            next_read[r] = i + 1

        result.append((i + 1, p.op, p.draws, p.size, p.area, labels(p.targets), p.depth or "", p.state,
                       p.first, p.last, labels(sorted(p.reads)), labels(sorted(p.writes)), labels(sorted(p.images)),
                       p.device_viewport, p.scissor, "scene composite" if p.composite else "", " ".join(consumers)))
    return reversed(result)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("log", type=Path)
    ap.add_argument("--frame", type=int, help="default: first traced frame")
    ap.add_argument("--per-draw", action="store_true", help="keep individual draws and their texture bindings")
    args = ap.parse_args()
    try:
        with args.log.open(encoding="utf-8-sig") as src:
            frame, passes, views = parse(src, args.frame, args.per_draw)
        writer = csv.writer(sys.stdout, delimiter="\t", lineterminator="\n")
        writer.writerow(("frame", "pass", "command", "draws", "extent", "viewport_or_rect", "color_slots", "depth",
                         "depth_test/write/stencil color_mask", "first_fs_or_cs", "last_fs_or_cs", "reads", "writes",
                         "storage_images", "device_viewport0", "device_scissor0", "role", "next_reader_pass"))
        writer.writerows((frame, *row) for row in rows(passes, views))
    except (OSError, ValueError) as e:
        ap.exit(1, f"frame_passes: {e}\n")
    return 0


if __name__ == "__main__":
    sys.exit(main())
