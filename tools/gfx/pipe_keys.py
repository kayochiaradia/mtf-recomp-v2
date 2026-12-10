"""The pipeline key list the Vulkan back end keeps beside its pipeline cache: what it holds and how many pipelines each
pair of shaders has.

doc: docs/dev/reference/vk-pipelines.md#the-key-list

Why: the list decides which pipelines a start makes ahead of their draws (runtime/gfx/vk/vk_pipe_keys.c); this reads
the file without the runtime, checks it the way the runtime does (header, record size, each record's hash) and says
what is in it, so a list that makes too many or too few pipelines can be judged. It is the format's second reader.

File: <vk-cache-dir>/vk-pipeline-keys-<vendor>-<device>.bin. A 24-byte header (magic MTFPKEYS, version 1, record size
392, record count, 0), then records of 392 bytes: five shader keys of 32 bytes (vertex, fragment, geometry,
tessellation control, tessellation evaluation; zeros: no such stage), the pipeline's key (VkGfxKey, 224 bytes, its
shader ids zeroed), and the FNV-1a hash of those 384 bytes.

Run: uv run python tools/gfx/pipe_keys.py build/cache/vk-pipeline-keys-10de-2c02.bin [--list] [--json]
Exit 1 when the file is not one this reads (another format, cut, a record whose hash does not match).
"""

from __future__ import annotations

import argparse
import json
import struct
import sys
from collections import Counter
from pathlib import Path

MAGIC = b"MTFPKEYS"
VERSION = 1
HEADER = struct.Struct("<8sIIII")
STATE = struct.Struct("<5Q16I2I8I2I2I48B9BB2Bf")  # VkGfxKey (runtime/gfx/vk/vk_int.h)
RECORD = 160 + STATE.size + 8
STAGES = ("vs", "fs", "gs", "tcs", "tes")
TOPOLOGY = {0: "points", 1: "lines", 3: "triangles", 10: "patches"}


def fnv1a(data: bytes) -> int:
    h = 0xCBF29CE484222325
    for b in data:
        h = ((h ^ b) * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return h or 1


def parse(data: bytes) -> tuple[list[dict[str, object]], list[str]]:
    """The records of a key file and what is wrong with it (empty: a whole, current file)."""
    problems: list[str] = []
    if len(data) < HEADER.size:
        return [], [f"{len(data)} bytes: no header"]
    magic, version, rec_size, count, _ = HEADER.unpack_from(data)
    if magic != MAGIC or version != VERSION or rec_size != RECORD:
        return [], [f"another format: magic {magic!r}, version {version}, records of {rec_size} bytes"]
    body = len(data) - HEADER.size
    if body != count * RECORD:
        problems.append(f"{count} records said, {body} bytes after the header")
    records = []
    for i in range(min(count, body // RECORD)):
        raw = data[HEADER.size + i * RECORD : HEADER.size + (i + 1) * RECORD]
        (stored,) = struct.unpack_from("<Q", raw, 384)
        if stored != fnv1a(raw[:384]):
            problems.append(f"record {i}: its hash does not match its bytes")
            continue
        # fields: shader ids 0-4, vertex attributes 5-20, per-instance streams 21, sample mask 22, colour formats
        # 23-30, depth 31, stencil 32, blend targets 33, channel masks 34, blend 35-82, colour integer 83, topology
        # 84, samples 85, polygon mode 86, patch points 87, depth clamp 88, alpha to coverage 89, depth mode 90,
        # logic op 91, viewport correction pushed 92, padding 93-94, point size 95
        f = STATE.unpack_from(raw, 160)
        slots = {name: raw[32 * s : 32 * s + 32] for s, name in enumerate(STAGES)}
        keys = {name: k.hex() for name, k in slots.items() if any(k)}
        records.append(
            {
                "index": i,
                "shaders": keys,
                "color_formats": list(f[23:31]),
                "depth_format": f[31],
                "stencil_format": f[32],
                "topology": TOPOLOGY.get(f[84], f"class {f[84]}"),
                "samples": f[85],
                "blend_targets": bin(f[33]).count("1"),
                "point_size": f[95],
                "viewport_fix": f[92],
            }
        )
    return records, problems


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("file", type=Path)
    ap.add_argument("--list", action="store_true", help="one line per record")
    ap.add_argument("--json", action="store_true", help="the records and counts as JSON")
    a = ap.parse_args(argv)
    if not a.file.is_file():
        print(f"{a.file}: no such file", file=sys.stderr)
        return 2
    records, problems = parse(a.file.read_bytes())
    pairs = Counter((r["shaders"].get("vs", ""), r["shaders"].get("fs", "")) for r in records)
    stages = Counter(name for r in records for name in r["shaders"])
    if a.json:
        out = {
            "records": records,
            "problems": problems,
            "pairs": [{"vs": vs, "fs": fs, "pipelines": n} for (vs, fs), n in pairs.most_common()],
        }
        print(json.dumps(out, indent=1))
        return 1 if problems else 0
    print(f"{a.file}: {len(records)} pipelines, {len(pairs)} vertex and fragment shader pairs")
    print("stages: " + ", ".join(f"{s} {stages[s]}" for s in STAGES))
    for p in problems:
        print(f"problem: {p}")
    if a.list:
        for r in records:
            sh = " ".join(f"{k} {v[:12]}" for k, v in r["shaders"].items())
            fmts = ",".join(str(x) for x in r["color_formats"] if x)
            print(f"{r['index']:6d} {sh} | {r['topology']}, {r['samples']} samples, targets {fmts or '-'}, "
                  f"depth {r['depth_format']}")
    print("pipelines per pair (most first):")
    for (vs, fs), n in pairs.most_common(20):
        print(f"  {n:5d}  vs {vs[:12]} fs {fs[:12] or '-'}")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
