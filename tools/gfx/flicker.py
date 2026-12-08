"""Find flicker in a run of consecutive screenshots: something on screen for one frame and gone the next.

Why: a picture that flashes (a texture read stale for one frame, a draw dropped for one frame) is hard to describe
from a window and easy to miss in single screenshots. Over consecutive frames (`--shots a-b`) it has a signature: a
tile of frame k differs a lot from the same tile of frames k-1 and k+1 while those two agree with each other. Motion
does not have it (in a moving scene k-1 and k+1 differ from each other about as much as each differs from k), so a
flashing object is found inside a moving picture too. The same test is the regression check of a change that must
not alter the picture: it may not add a flagged frame (docs/dev/reference/memory-budget.md#how-to-measure).

Per tile (default 32x32 pixels) and frame k, with the mean absolute difference over the tile's pixels and channels:
  d_prev = |k - (k-1)|, d_next = |k - (k+1)|, d_around = |(k+1) - (k-1)|
the tile is flagged when min(d_prev, d_next) >= --threshold (default 12 of 255) and d_around <= --calm x that
minimum (default 0.35), unless the tile's picture is found shifted by up to two tiles in both neighbours (a small
object that crossed the tile in one frame: motion). A cut (the whole picture changes once) has a large d_around and
is not flagged. What it cannot see: a flash that lasts two frames or more, and a flash whose picture also exists
nearby in both neighbours (a flat colour beside the same flat colour).

Run: uv run python tools/gfx/flicker.py <folder or PNG files> [--tile 32] [--threshold 12] [--calm 0.35]
     [--sheet out.png] [--json out.json]
Reads `*-fNNNNN.png` (the runtime's screenshots; any 8-bit RGB or RGBA PNG without interlace), ordered by frame
number; only frames whose numbers follow each other are compared. Prints each flagged frame with its tiles' region,
writes a contact sheet (for each flagged frame, up to --per-frame regions: the region in k-1, k, k+1 side by side)
and exits 1 when anything was flagged, 0 otherwise. Screenshots of the game stay under build/.
"""

from __future__ import annotations

import argparse
import json
import re
import struct
import sys
import zlib
from pathlib import Path

import numpy as np


def read_png(path: Path) -> np.ndarray:
    """An 8-bit RGB or RGBA PNG as an array (height, width, 3) of uint8."""
    data = path.read_bytes()
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError(f"{path}: not a PNG")
    at, idat, width, height, channels = 8, [], 0, 0, 0
    while at < len(data):
        (n,), kind = struct.unpack(">I", data[at : at + 4]), data[at + 4 : at + 8]
        body = data[at + 8 : at + 8 + n]
        if kind == b"IHDR":
            width, height, depth, colour, _, _, interlace = struct.unpack(">IIBBBBB", body)
            if depth != 8 or colour not in (2, 6) or interlace:
                raise ValueError(f"{path}: only 8-bit RGB or RGBA PNGs without interlace are read")
            channels = 3 if colour == 2 else 4
        elif kind == b"IDAT":
            idat.append(body)
        at += 12 + n
    raw = np.frombuffer(zlib.decompress(b"".join(idat)), dtype=np.uint8).reshape(height, 1 + width * channels)
    filters, rows = raw[:, 0], raw[:, 1:].astype(np.uint8).copy()
    if filters.any():  # the runtime writes filter 0; other writers' rows are undone one by one
        prev = np.zeros(width * channels, dtype=np.uint8)
        for y in range(height):
            row, f = rows[y], int(filters[y])
            if f == 2:
                row += prev
            elif f in (1, 3, 4):
                out = row.astype(np.int32)
                up = prev.astype(np.int32)
                for x in range(len(out)):
                    a = out[x - channels] if x >= channels else 0
                    c = up[x - channels] if x >= channels else 0
                    if f == 1:
                        p = a
                    elif f == 3:
                        p = (a + up[x]) // 2
                    else:
                        pa, pb, pc = abs(up[x] - c), abs(a - c), abs(a + up[x] - 2 * c)
                        p = a if pa <= pb and pa <= pc else up[x] if pb <= pc else c
                    out[x] = (out[x] + p) & 255
                row[:] = out.astype(np.uint8)
            prev = row
    return rows.reshape(height, width, channels)[:, :, :3]


def write_png(path: Path, image: np.ndarray) -> None:
    height, width, _ = image.shape
    raw = np.concatenate([np.zeros((height, 1), dtype=np.uint8), image.reshape(height, width * 3)], axis=1).tobytes()

    def chunk(kind: bytes, body: bytes) -> bytes:
        return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body))

    path.write_bytes(
        b"\x89PNG\r\n\x1a\n"
        + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
        + chunk(b"IDAT", zlib.compress(raw, 6))
        + chunk(b"IEND", b"")
    )


def tile_means(diff: np.ndarray, tile: int) -> np.ndarray:
    """The mean of an absolute-difference image over each tile (the last row and column of tiles may be cut short)."""
    h, w = diff.shape[0] // tile * tile, diff.shape[1] // tile * tile
    return diff[:h, :w].reshape(h // tile, tile, w // tile, tile, -1).mean(axis=(1, 3, 4))


def flag_tiles(
    prev: np.ndarray, cur: np.ndarray, nxt: np.ndarray, tile: int, threshold: float, calm: float
) -> np.ndarray:
    """The tiles of cur that flash: unlike both neighbours, while the neighbours agree. A boolean array of tiles."""
    p, c, n = (x.astype(np.int16) for x in (prev, cur, nxt))
    d_prev, d_next = tile_means(np.abs(c - p), tile), tile_means(np.abs(c - n), tile)
    d_around = tile_means(np.abs(n - p), tile)
    least = np.minimum(d_prev, d_next)
    flags = (least >= threshold) & (d_around <= calm * least)
    for ty, tx in zip(
        *np.nonzero(flags), strict=False
    ):  # a small object crossing the tile in one frame is motion, not a flash
        if moved(p, c, n, int(ty) * tile, int(tx) * tile, tile, threshold / 2):
            flags[ty, tx] = False
    return flags


def moved(p: np.ndarray, c: np.ndarray, n: np.ndarray, y: int, x: int, tile: int, limit: float) -> bool:
    """Whether the tile of c at (y, x) is found, shifted by up to two tiles, in both neighbours: what a moving object
    leaves (it was beside the tile a frame before and is beside it a frame after), and a flash does not."""
    block = c[y : y + tile, x : x + tile]
    step, reach = max(tile // 4, 1), 2 * tile
    for other in (p, n):
        best = 255.0
        for dy in range(-reach, reach + 1, step):
            for dx in range(-reach, reach + 1, step):
                yy, xx = y + dy, x + dx
                if (dy or dx) and 0 <= yy <= other.shape[0] - tile and 0 <= xx <= other.shape[1] - tile:
                    best = min(best, float(np.abs(other[yy : yy + tile, xx : xx + tile] - block).mean()))
        if best > limit:
            return False
    return True


def regions(flags: np.ndarray) -> list[tuple[int, int, int, int, int]]:
    """Connected groups of flagged tiles (4-neighbours) as (tiles, x0, y0, x1, y1) in tile units, largest first."""
    seen = np.zeros_like(flags, dtype=bool)
    out = []
    for y, x in zip(*np.nonzero(flags), strict=False):
        if seen[y, x]:
            continue
        stack, cells = [(int(y), int(x))], []
        seen[y, x] = True
        while stack:
            cy, cx = stack.pop()
            cells.append((cy, cx))
            for ny, nx in ((cy - 1, cx), (cy + 1, cx), (cy, cx - 1), (cy, cx + 1)):
                if 0 <= ny < flags.shape[0] and 0 <= nx < flags.shape[1] and flags[ny, nx] and not seen[ny, nx]:
                    seen[ny, nx] = True
                    stack.append((ny, nx))
        ys, xs = [c[0] for c in cells], [c[1] for c in cells]
        out.append((len(cells), min(xs), min(ys), max(xs) + 1, max(ys) + 1))
    return sorted(out, reverse=True)


def frame_number(path: Path) -> int | None:
    m = re.search(r"-f(\d+)\.png$", path.name)
    return int(m.group(1)) if m else None


def crop(image: np.ndarray, box: tuple[int, int, int, int], side: int) -> np.ndarray:
    """The box of the image (pixels, with a margin), fitted by whole-pixel steps into side x side."""
    x0, y0, x1, y1 = box
    h, w = image.shape[:2]
    margin = max(x1 - x0, y1 - y0) // 2 + 16
    cx, cy, half = (x0 + x1) // 2, (y0 + y1) // 2, max((x1 - x0) // 2, (y1 - y0) // 2) + margin
    xs = np.clip(np.linspace(cx - half, cx + half, side).astype(int), 0, w - 1)
    ys = np.clip(np.linspace(cy - half, cy + half, side).astype(int), 0, h - 1)
    return image[np.ix_(ys, xs)]


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("inputs", nargs="+", help="a folder of screenshots, or PNG files")
    ap.add_argument("--tile", type=int, default=32)
    ap.add_argument("--threshold", type=float, default=12.0, help="least mean difference from both neighbours (of 255)")
    ap.add_argument("--calm", type=float, default=0.35, help="the neighbours may differ by this share of that at most")
    ap.add_argument("--sheet", help="write a contact sheet of the flagged regions (PNG)")
    ap.add_argument("--per-frame", type=int, default=2, help="regions shown per flagged frame on the sheet")
    ap.add_argument("--max-rows", type=int, default=40, help="rows of the sheet at most")
    ap.add_argument("--json", help="write the findings as JSON")
    args = ap.parse_args()
    files: list[Path] = []
    for item in args.inputs:
        p = Path(item)
        files += sorted(p.glob("*.png")) if p.is_dir() else [p]
    numbered = sorted((n, f) for f in files if (n := frame_number(f)) is not None)
    if len(numbered) < 3:
        print("flicker: fewer than 3 numbered screenshots (*-fNNNNN.png): nothing to compare")
        return 0
    found, rows, compared = [], [], 0
    cache: dict[int, np.ndarray] = {}

    def image(i: int) -> np.ndarray:
        if i not in cache:
            cache[i] = read_png(numbered[i][1])
            for old in [k for k in cache if k < i - 2]:
                del cache[old]
        return cache[i]

    for i in range(1, len(numbered) - 1):
        k = numbered[i][0]
        if numbered[i - 1][0] != k - 1 or numbered[i + 1][0] != k + 1:
            continue
        prev, cur, nxt = image(i - 1), image(i), image(i + 1)
        if prev.shape != cur.shape or nxt.shape != cur.shape:
            continue
        compared += 1
        flags = flag_tiles(prev, cur, nxt, args.tile, args.threshold, args.calm)
        if not flags.any():
            continue
        regs = regions(flags)
        boxes = [(x0 * args.tile, y0 * args.tile, x1 * args.tile, y1 * args.tile) for _, x0, y0, x1, y1 in regs]
        found.append(
            {
                "frame": k,
                "file": numbered[i][1].name,
                "tiles": int(flags.sum()),
                "regions": [{"tiles": r[0], "box": list(b)} for r, b in zip(regs, boxes, strict=False)],
            }
        )
        h, w = cur.shape[:2]
        where = "; ".join(
            f"{r[0]} tiles at x {b[0]}-{b[2]} y {b[1]}-{b[3]} of {w}x{h}"
            for r, b in zip(regs[:4], boxes[:4], strict=False)
        )
        print(f"flicker: frame {k}: {int(flags.sum())} tiles in {len(regs)} regions: {where}")
        if args.sheet and len(rows) < args.max_rows:
            for b in boxes[: args.per_frame]:
                if len(rows) < args.max_rows:
                    rows.append(np.concatenate([crop(x, b, 256) for x in (prev, cur, nxt)], axis=1))
    print(
        f"flicker: {compared} frames compared with both neighbours, {len(found)} flagged "
        f"(tile {args.tile}, threshold {args.threshold}, calm {args.calm})"
    )
    if args.sheet and rows:
        sheet = np.concatenate(rows, axis=0)
        Path(args.sheet).parent.mkdir(parents=True, exist_ok=True)
        write_png(Path(args.sheet), np.ascontiguousarray(sheet))
        print(
            f"flicker: contact sheet {args.sheet}: one row per region, columns frame k-1, k, k+1; "
            "rows in the order printed"
        )
    if args.json:
        Path(args.json).write_text(json.dumps({"compared": compared, "flagged": found}, indent=1), encoding="utf-8")
    return 1 if found else 0


if __name__ == "__main__":
    sys.exit(main())
