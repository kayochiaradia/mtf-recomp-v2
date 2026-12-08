"""Draws the project's icon and logo: a tennis ball with a fever trail, glowing on a transparent background.

Why: the program shows it as its icon (the executable's resource, its window) and in the settings menu's header. The
artwork is the owner's own, drawn here from shapes and gradients; it uses no Nintendo art, character or logo. Ported
from the first project's tools/make_icon.py (MIT, the owner's: THIRD_PARTY_NOTICES.md), unchanged in its drawing; only
the outputs differ.

What it writes into --out (build/brand by default; nothing of it is versioned):
  - mtf-recomp.ico: 16 to 256 px, one PNG entry per size (the small sizes from their own master with a thicker seam
    and a shorter trail, so the ball still reads at 16 px);
  - mtf-recomp.rc: the resource script that puts the .ico in the Windows executable as icon 1 and the application
    manifest as resource 24/1 (tools/build/build.py compiles it with the toolchain's windres);
  - mtf-recomp.manifest: a copy of tools/brand/mtf-recomp.manifest, the versioned one (per-monitor DPI awareness, UTF-8
    code page: docs/dev/reference/window.md#the-manifest);
  - logo-<size>.png for the same sizes and 512;
  - logo_rgba.h: the logo at 128, 96 and 48 px as straight RGBA bytes for the menu's header (runtime/ui/ui_image.c).
Small sizes are drawn from their own master with a thicker seam and a shorter trail.

Usage: uv run python tools/brand/make_icon.py [--out build/brand]   (needs Pillow and NumPy)
doc: docs/dev/reference/ui.md#logo-and-icon
"""

from __future__ import annotations

import argparse
import io
import math
import struct
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFilter

ROOT = Path(__file__).resolve().parents[2]
MANIFEST = Path(__file__).resolve().parent / "mtf-recomp.manifest"   # versioned: copied beside the .rc
SIZES = [16, 20, 24, 32, 40, 48, 64, 96, 128, 256]
LOGOS = (128, 96, 48)   # the menu's logo (logo_rgba.h): 46 virtual units, 92 px on a 4K window
MASTER = 1024
SUPER = 2   # polygons are drawn at twice the master size and scaled down, for smooth edges

# Trail colours from the ball outwards: hot yellow, orange, red, magenta at the tip.
TRAIL = [(0.00, (255, 240, 130)), (0.20, (255, 184, 48)), (0.55, (255, 104, 30)), (1.00, (236, 52, 60))]
BALL_IN, BALL_OUT = np.array([246, 255, 150]), np.array([150, 196, 20])
GLOW = (255, 120, 40)


def ramp(stops, t):
    """Piecewise-linear colour ramp over t in 0..1 (array), returning float RGB."""
    t = np.clip(t, 0.0, 1.0)
    out = np.zeros(t.shape + (3,), np.float32)
    for (t0, c0), (t1, c1) in zip(stops, stops[1:], strict=False):
        k = np.clip((t - t0) / (t1 - t0), 0.0, 1.0)[..., None]
        seg = (t >= t0) & (t <= t1)
        out[seg] = (np.array(c0) * (1 - k) + np.array(c1) * k)[seg]
    return out


def trail_polygon(cx, cy, r, length, tongues):
    """A tapered flame from the ball's centre toward the upper left, its edges cut into tongues."""
    ang = math.radians(215)   # direction of the trail (screen coordinates: y grows down)
    ux, uy = math.cos(ang), math.sin(ang)
    px, py = -uy, ux          # across the trail
    left, right = [], []
    steps = 160
    for i in range(steps + 1):
        s = i / steps
        bend = 0.12 * length * math.sin(s * math.pi * 0.9)   # a slight curve: the ball came in on a spin
        width = r * 0.98 * (1 - s) ** 0.65
        # flame tongues: a sawtooth that grows along each edge and snaps back, so the flicks point backwards
        tooth_l = (s * tongues) % 1.0
        tooth_r = (s * tongues + 0.5) % 1.0
        out_l = 1 + 0.55 * tooth_l ** 2 * min(1.0, s * 3)
        out_r = 1 + 0.40 * tooth_r ** 2 * min(1.0, s * 3)
        x = cx + ux * length * s + px * bend
        y = cy + uy * length * s + py * bend
        left.append((x + px * width * out_l, y + py * width * out_l))
        right.append((x - px * width * out_r, y - py * width * out_r))
    return left + right[::-1], (ux, uy)


def draw(size_hint: int) -> Image.Image:
    """The icon at MASTER size; size_hint picks the simplified variant for small sizes."""
    small = size_hint <= 32
    S = MASTER * SUPER
    cx, cy, r = 0.66 * S, 0.64 * S, (0.24 if not small else 0.29) * S
    length = (0.74 if not small else 0.52) * S

    # trail: shape mask and a colour that runs along it
    poly, (ux, uy) = trail_polygon(cx, cy, r, length, tongues=2 if small else 4)
    mask = Image.new("L", (S, S), 0)
    ImageDraw.Draw(mask).polygon(poly, fill=255)
    mask = mask.resize((MASTER, MASTER), Image.LANCZOS)
    m = np.asarray(mask, np.float32) / 255.0
    yy, xx = np.mgrid[0:MASTER, 0:MASTER].astype(np.float32)
    k = MASTER / S
    along = ((xx - cx * k) * ux + (yy - cy * k) * uy) / (length * k)
    trail_rgb = ramp(TRAIL, along)
    trail_a = m * np.clip(1.10 - np.clip(along, 0, 1) ** 1.8, 0, 1)

    # ball: radial gradient lit from the upper left, darker toward the lower right
    dx, dy = xx - cx * k, yy - cy * k
    rk = r * k
    dist = np.sqrt(dx * dx + dy * dy) / rk
    lx, ly = dx + 0.35 * rk, dy + 0.35 * rk
    light = np.clip(np.sqrt(lx * lx + ly * ly) / (1.6 * rk), 0, 1)[..., None]
    ball_rgb = BALL_IN * (1 - light) + BALL_OUT * light
    ball_a = np.clip((1.0 - dist) * rk * 0.9, 0, 1)   # about one pixel of soft edge

    # the two seams: arcs of circles centred outside the ball, clipped to it
    seam = Image.new("L", (S, S), 0)
    sd = ImageDraw.Draw(seam)
    w = int(r * (0.11 if not small else 0.17))
    for sx, sy, sr in ((cx - 1.30 * r, cy - 0.50 * r, 1.05 * r), (cx + 1.30 * r, cy + 0.50 * r, 1.05 * r)):
        sd.ellipse((sx - sr, sy - sr, sx + sr, sy + sr), outline=255, width=w)
    seam = seam.resize((MASTER, MASTER), Image.LANCZOS)
    sm = (np.asarray(seam, np.float32) / 255.0) * ball_a
    ball_rgb = ball_rgb * (1 - sm[..., None]) + np.array([255, 255, 248]) * sm[..., None]

    # specular highlight
    hx, hy = dx + 0.42 * rk, dy + 0.45 * rk
    spec = np.clip(1 - np.sqrt(hx * hx + hy * hy) / (0.32 * rk), 0, 1) ** 2 * 0.55 * ball_a
    ball_rgb = ball_rgb * (1 - spec[..., None]) + 255 * spec[..., None]

    # composite: glow, then trail, then ball
    alpha = np.maximum(trail_a, ball_a)
    glow_src = Image.fromarray((alpha * 255).astype(np.uint8), "L").filter(ImageFilter.GaussianBlur(MASTER * 0.035))
    glow_a = np.asarray(glow_src, np.float32) / 255.0 * 0.55
    rgb = np.zeros((MASTER, MASTER, 3), np.float32) + np.array(GLOW)
    a = glow_a
    for col, al in ((trail_rgb, trail_a), (ball_rgb, ball_a)):
        out_a = al + a * (1 - al)
        rgb = (col * al[..., None] + rgb * (a * (1 - al))[..., None]) / np.maximum(out_a, 1e-6)[..., None]
        a = out_a
    img = np.dstack([np.clip(rgb, 0, 255), np.clip(a * 255, 0, 255)]).astype(np.uint8)
    return Image.fromarray(img, "RGBA")


def crop_square(img: Image.Image) -> Image.Image:
    """Trim to the drawn area plus a small margin, keeping it square and the ball where it sits."""
    box = img.getchannel("A").point(lambda v: 255 if v > 8 else 0).getbbox()
    side = max(box[2] - box[0], box[3] - box[1])
    side = int(side * 1.04)
    cx, cy = (box[0] + box[2]) // 2, (box[1] + box[3]) // 2
    half = side // 2
    canvas = Image.new("RGBA", (side, side), (0, 0, 0, 0))
    canvas.paste(img.crop((cx - half, cy - half, cx - half + side, cy - half + side)), (0, 0))
    return canvas


def write_ico(images: list[Image.Image], path: Path) -> None:
    """An .ico with one PNG entry per size (Windows Vista and later read PNG entries at every size)."""
    blobs = []
    for im in images:
        buf = io.BytesIO()
        im.save(buf, "PNG", optimize=True)
        blobs.append(buf.getvalue())
    header = struct.pack("<HHH", 0, 1, len(images))
    offset = 6 + 16 * len(images)
    entries = b""
    for im, blob in zip(images, blobs, strict=True):
        w = im.width if im.width < 256 else 0
        entries += struct.pack("<BBBBHHII", w, w, 0, 0, 1, 32, len(blob), offset)
        offset += len(blob)
    path.write_bytes(header + entries + b"".join(blobs))


def c_header(images: list[Image.Image]) -> str:
    """The logo at a few sizes as C arrays of straight RGBA bytes (logo_rgba.h): the menu draws the size nearest
    above what it needs, so the GPU's filter never shrinks it much."""
    lines = ["// The menu's logo, straight RGBA at a few sizes, written by tools/brand/make_icon.py: do not edit.",
             "#pragma once", f"#define UI_LOGO_SIZES {len(images)}",
             f"static const int UI_LOGO_SIZE[{len(images)}] = {{{', '.join(str(im.width) for im in images)}}};"]
    for n, img in enumerate(images):
        data = img.convert("RGBA").tobytes()
        lines.append(f"static const unsigned char UI_LOGO_RGBA{n}[] = {{")
        for i in range(0, len(data), 24):
            lines.append("    " + ", ".join(str(b) for b in data[i : i + 24]) + ",")
        lines.append("};")
    lines.append(f"static const unsigned char *const UI_LOGO_RGBA[{len(images)}] = "
                 f"{{{', '.join(f'UI_LOGO_RGBA{n}' for n in range(len(images)))}}};")
    return "\n".join(lines) + "\n"


def make(out: Path) -> list[Path]:
    """Everything into `out`; the files written."""
    out.mkdir(parents=True, exist_ok=True)
    big, small = crop_square(draw(256)), crop_square(draw(16))
    images = [(small if s <= 32 else big).resize((s, s), Image.LANCZOS) for s in SIZES]
    written = [out / "mtf-recomp.ico", out / "mtf-recomp.rc", out / "logo_rgba.h", out / MANIFEST.name]
    write_ico(images, written[0])
    written[1].write_text("// The executable's icon and manifest (tools/brand/make_icon.py)\n"
                          '1 ICON "mtf-recomp.ico"\n'
                          '1 24 "mtf-recomp.manifest"\n',   # 24: RT_MANIFEST; 1: the process's own
                          encoding="utf-8")  # fmt: skip
    written[3].write_bytes(MANIFEST.read_bytes())
    logos = [big.resize((s, s), Image.LANCZOS) for s in LOGOS]
    written[2].write_text(c_header(logos), encoding="utf-8")
    for s, im in [*zip(SIZES, images, strict=True), (512, big.resize((512, 512), Image.LANCZOS))]:
        p = out / f"logo-{s}.png"
        im.save(p, optimize=True)
        written.append(p)
    return written


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--out", type=Path, default=ROOT / "build" / "brand")
    a = ap.parse_args()
    files = make(a.out)
    print(f"make_icon: wrote {len(files)} files into {a.out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
