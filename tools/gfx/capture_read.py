"""Reads a capture file of the graphics front end (runtime/gfx/backend/gfx_capture.c) and prints what each frame did.

doc: docs/dev/reference/gfx-backend.md#capture-files

Why: the capture is what the Vulkan back end of a later phase replays without the game; this reader is the
independent check of its format and the quick way to see what a run asked of the GPU: per frame, the submissions,
their commands by name, the guest memory they read, the objects made, and the shaders seen.

The file: 8 bytes "NVNCAP01", u32 version (1 to 3), u32 0, then records {u32 type, u32 size, size bytes}, little endian.
  1 NAMES    u16 id, u8 name length, u8 signature length, name, signature (nvn_cmd.h letters)
  2 POOL     u64 serial, gpu, size; u32 flags, alive (0: finalized)
  3 TEXVIEW  i32 id, target, format, flags, samples, width, height, depth, levels, stride, view target, view format,
             depth-stencil mode, swizzle[4], base level, levels, first layer, layers, bytes per block,
             tile height | tile depth << 8 | linear << 16, layers, alignment; u64 gpu, size, layer size
  4 SAMPLER  u32 id, 40 bytes of state
  5 SHADER   u64 id; i32 stage, control size, code size; 32-byte sha256 key; control; code; (version 3) the shader's
             own constants (bank 1), the rest of the record
  6 PROGRAM  u64 serial; u32 stage mask, alive; u64 shader ids[8]
  7 SUBMIT   u64 queue serial; u32 command count, 0; the commands (8-byte head {u16 id, u16 words, u32 flags}, then
             words - 1 argument words)
  8 PRESENT  u64 window serial, frame; i32 texture view, crop x, y, w, h, interval; u64 display time (ns)
  9 MEMORY   u64 gpu, size; size bytes of guest memory, before the submission that reads them
 10 TEXELS   u32 texture view, write; i32 region[6]; u64 row stride, image stride; the texels (writes only)
 11 END      u64 frames written
 12 MAP      u64 virtual pool serial, gpu, physical pool serial (0: unmapped), physical offset, size
 13 HOSTWRITE u64 gpu, size: the host wrote this range of a memory pool outside NVN (a decoded movie picture); its
             changed pages follow as MEMORY records
 14 DEVICE   u32 flags; i32 depth mode, window origin mode (version 2: the device as the game set it, at the start of
             the file and at each change)

Run: uv run python tools/gfx/capture_read.py build/captures/<file>.nvncap [--frames N] [--commands N] [--json]
"""

from __future__ import annotations

import argparse
import json
import struct
import sys
from collections import Counter
from dataclasses import dataclass, field
from pathlib import Path

MAGIC = b"NVNCAP01"
(NAMES, POOL, TEXVIEW, SAMPLER, SHADER, PROGRAM, SUBMIT, PRESENT, MEMORY, TEXELS, END, MAP, HOSTWRITE,
 DEVICE) = range(1, 15)
VERSIONS = (1, 2, 3)
STAGES = ("vertex", "fragment", "geometry", "tess-control", "tess-eval", "compute", "task", "mesh")


class CaptureError(ValueError):
    pass


@dataclass
class Frame:
    """What happened between the previous present (or the start) and this frame's present."""

    number: int = 0
    submits: int = 0
    commands: Counter = field(default_factory=Counter)
    memory_records: int = 0
    memory_bytes: int = 0
    texels_bytes: int = 0
    host_writes: int = 0
    new_objects: Counter = field(default_factory=Counter)
    present: dict | None = None


@dataclass
class Capture:
    version: int = 0
    names: dict[int, tuple[str, str]] = field(default_factory=dict)
    frames: list[Frame] = field(default_factory=list)
    pending: Frame = field(default_factory=Frame)   # after the last present (the file's end, or a cut file)
    pools: dict[int, dict] = field(default_factory=dict)
    maps: list[dict] = field(default_factory=list)
    texviews: int = 0
    samplers: int = 0
    shaders: dict[int, dict] = field(default_factory=dict)
    programs: int = 0
    end_frames: int | None = None
    device: dict | None = None
    records: Counter = field(default_factory=Counter)


def _need(body: bytes, n: int, what: str) -> None:
    if len(body) < n:
        raise CaptureError(f"{what} record of {len(body)} bytes, at least {n} expected")


def _commands(cap: Capture, frame: Frame, ops: bytes, count: int) -> None:
    at = n = 0
    while at < len(ops):
        if at + 8 > len(ops):
            raise CaptureError("a submission ends inside a command head")
        proc, words, _flags = struct.unpack_from("<HHI", ops, at)
        if words < 1 or at + words * 8 > len(ops):
            raise CaptureError(f"command {proc} of {words} words runs past its submission")
        frame.commands[cap.names.get(proc, (f"#{proc}", ""))[0]] += 1
        at += words * 8
        n += 1
    if n != count:
        raise CaptureError(f"a submission says {count} commands and holds {n}")


def read(path: Path) -> Capture:
    data = path.read_bytes()
    if data[:8] != MAGIC:
        raise CaptureError(f"{path}: not a capture (magic {data[:8]!r})")
    _need(data, 16, "capture header")
    cap = Capture(version=struct.unpack_from("<I", data, 8)[0])
    if cap.version not in VERSIONS:
        raise CaptureError(f"{path}: version {cap.version}, this reader knows {VERSIONS}")
    at, frame = 16, Frame()
    while at < len(data):
        if at + 8 > len(data):
            raise CaptureError(f"{path}: cut inside a record head at {at:#x}")
        kind, size = struct.unpack_from("<II", data, at)
        body = data[at + 8 : at + 8 + size]
        if len(body) != size:
            raise CaptureError(f"{path}: record {kind} at {at:#x} is cut ({len(body)} of {size} bytes)")
        at += 8 + size
        cap.records[kind] += 1
        if kind == NAMES:
            _need(body, 4, "NAMES")
            pid, nl, sl = struct.unpack_from("<HBB", body)
            _need(body, 4 + nl + sl, "NAMES")
            cap.names[pid] = (body[4 : 4 + nl].decode(), body[4 + nl : 4 + nl + sl].decode())
        elif kind == POOL:
            _need(body, 32, "POOL")
            serial, gpu, psize, flags, alive = struct.unpack_from("<QQQII", body)
            cap.pools[serial] = {"gpu": gpu, "size": psize, "flags": flags, "alive": alive}
            frame.new_objects["pool" if alive else "pool finalized"] += 1
        elif kind == MAP:
            _need(body, 40, "MAP")
            pool, gpu, phys, off, msize = struct.unpack_from("<5Q", body)
            cap.maps.append({"pool": pool, "gpu": gpu, "physical": phys, "offset": off, "size": msize})
            frame.new_objects["mapping" if phys else "unmapping"] += 1
        elif kind == TEXVIEW:
            _need(body, 124, "TEXVIEW")
            cap.texviews += 1
            frame.new_objects["texture view"] += 1
        elif kind == SAMPLER:
            _need(body, 44, "SAMPLER")
            cap.samplers += 1
            frame.new_objects["sampler"] += 1
        elif kind == SHADER:
            _need(body, 52, "SHADER")
            sid, stage, csize, code = struct.unpack_from("<QiII", body)
            _need(body, 52 + csize + code, "SHADER")
            cap.shaders[sid] = {"stage": stage, "control": csize, "code": code, "key": body[20:52].hex(),
                                "c1": len(body) - 52 - csize - code}
            frame.new_objects["shader"] += 1
        elif kind == PROGRAM:
            _need(body, 80, "PROGRAM")
            cap.programs += 1
            frame.new_objects["program"] += 1
        elif kind == SUBMIT:
            _need(body, 16, "SUBMIT")
            _queue, count = struct.unpack_from("<QI", body)
            _commands(cap, frame, body[16:], count)
            frame.submits += 1
        elif kind == MEMORY:
            _need(body, 16, "MEMORY")
            _gpu, msize = struct.unpack_from("<QQ", body)
            if msize != len(body) - 16:
                raise CaptureError(f"a MEMORY record says {msize} bytes and holds {len(body) - 16}")
            frame.memory_records += 1
            frame.memory_bytes += msize
        elif kind == HOSTWRITE:
            _need(body, 16, "HOSTWRITE")
            frame.host_writes += 1
        elif kind == TEXELS:
            _need(body, 48, "TEXELS")
            _, write, _, _, _, _, height, depth, row, image = struct.unpack_from("<II6iQQ", body)
            if write and (not row or not image or image * max(0, depth - 1) + row * max(1, height) != len(body) - 48):
                raise CaptureError("a TEXELS byte count is wrong")
            frame.texels_bytes += len(body) - 48
        elif kind == PRESENT:
            _need(body, 48, "PRESENT")
            window, number, view, x, y, w, h, interval, when = struct.unpack_from("<QQiiiiiiQ", body)
            frame.number = number
            frame.present = {"window": window, "texture view": view, "crop": [x, y, w, h], "interval": interval,
                             "display ns": when}  # fmt: skip
            cap.frames.append(frame)
            frame = Frame()
        elif kind == DEVICE:
            _need(body, 12, "DEVICE")
            flags, depth, origin = struct.unpack_from("<Iii", body)
            cap.device = {"flags": flags, "depth mode": depth, "window origin": origin}
        elif kind == END:
            _need(body, 8, "END")
            cap.end_frames = struct.unpack_from("<Q", body)[0]
        else:
            raise CaptureError(f"{path}: unknown record type {kind} at {at - 8 - size:#x}")
    cap.pending = frame
    return cap


def summary(cap: Capture) -> dict:
    total = Counter()
    for f in [*cap.frames, cap.pending]:
        total.update(f.commands)
    stages = Counter(STAGES[s["stage"]] if 0 <= s["stage"] < len(STAGES) else str(s["stage"])
                     for s in cap.shaders.values())  # fmt: skip
    return {
        "frames": len(cap.frames),
        "end record": cap.end_frames,
        "submits": sum(f.submits for f in [*cap.frames, cap.pending]),
        "commands": sum(total.values()),
        "memory bytes": sum(f.memory_bytes for f in [*cap.frames, cap.pending]),
        "host writes": sum(f.host_writes for f in [*cap.frames, cap.pending]),
        "pools": len(cap.pools),
        "mappings": len(cap.maps),
        "texture views": cap.texviews,
        "samplers": cap.samplers,
        "shaders": len(cap.shaders),
        "shaders by stage": dict(stages),
        "programs": cap.programs,
        "device": cap.device,
        "top commands": total.most_common(20),
    }


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("file", type=Path)
    ap.add_argument("--frames", type=int, default=20, help="frames listed one by one (0: none)")
    ap.add_argument("--commands", type=int, default=5, help="commands named per listed frame")
    ap.add_argument("--json", action="store_true", help="the summary as JSON")
    a = ap.parse_args(argv)
    try:
        cap = read(a.file)
    except (CaptureError, OSError) as e:
        print(f"capture_read: {e}", file=sys.stderr)
        return 1
    s = summary(cap)
    if a.json:
        print(json.dumps(s, indent=1))
        return 0
    print(f"{a.file}: {s['frames']} frames (END record: {s['end record']}), {s['submits']} submissions, "
          f"{s['commands']} commands, {s['memory bytes'] / 1048576:.1f} MiB of guest memory")
    print(f"objects: {s['pools']} pools, {s['mappings']} sparse mappings, {s['texture views']} texture views, "
          f"{s['samplers']} samplers, {s['shaders']} shaders {s['shaders by stage']}, {s['programs']} programs")
    for f in cap.frames[: a.frames]:
        top = ", ".join(f"{n} {c}" for n, c in f.commands.most_common(a.commands))
        p = f.present or {}
        print(f"frame {f.number:5}: {f.submits:3} submits, {sum(f.commands.values()):6} commands, "
              f"{f.memory_bytes / 1024:9.1f} KiB memory, present view {p.get('texture view')} "
              f"interval {p.get('interval')}  {top}")
    if cap.pending.submits or cap.pending.new_objects:
        print(f"after the last present: {cap.pending.submits} submits, {sum(cap.pending.commands.values())} commands")
    print("top commands: " + ", ".join(f"{n} {c}" for n, c in s["top commands"]))
    return 0


if __name__ == "__main__":
    sys.exit(main())
