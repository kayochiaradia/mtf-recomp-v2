"""The project's own button-icon font for the console's built-in font type 5 (the Nintendo extension font) and its
glyph map, built from the declarative source tools/fonts/buttons.toml.

Why: the game writes button and system icons in its text as private-use code points that the console's extension
font draws (measured: U+E0A4 E0A5 E0AB E0AE E0B5 E0B6 E0E4 E0E5 E0EF E0F0 on the routes to the main menu); without a
glyph the game draws '?' in their place. Every icon here is our own drawing (docs/decisions/0011-own-font-set.md):
geometric shapes and letters of Noto Sans Regular (SIL OFL), at the code points the console uses, with the meaning each
has there. The same file holds one set of glyphs per controller family (Nintendo, Xbox, PlayStation, Steam, generic,
keyboard); which one the code points show is chosen by the runtime from player 1's controller (pl_buttons.c), by
rewriting the font's character map in place, so the font carries every family and buttons.map says where each is.

How: each glyph of buttons.toml is a base (a disc, a ring, a shoulder plate, a key cap...) and a mark (letters or a
shape of the file's shape library), combined with path booleans (skia-pathops: the mark is cut out of a solid base,
added inside an outlined one), drawn into TrueType outlines. Sizes, positions and stroke weights follow the console's
icons as measured (boxes and proportions only: docs/dev/reference/fonts.md#button-glyphs); the letters are Noto Sans
Regular grown by an offset to the console's letter weight. The character map is written by hand as one format 4
subtable whose private-use segments address a glyph id array, so the runtime can change any code point's glyph by
writing one 16-bit value (docs/dev/reference/fonts.md#button-glyphs). Keyboard clusters (a stick's four keys) are
composite glyphs whose four component glyph ids the runtime points at the keys of the keyboard map.

Used by build_fonts.py (`uv run python tools/fonts/build_fonts.py`).
"""

from __future__ import annotations

import hashlib
import math
import struct
import tomllib
from io import BytesIO
from pathlib import Path

import pathops
from fontTools.fontBuilder import FontBuilder
from fontTools.pens.cu2quPen import Cu2QuPen
from fontTools.pens.recordingPen import DecomposingRecordingPen
from fontTools.pens.transformPen import TransformPen
from fontTools.pens.ttGlyphPen import TTGlyphPen
from fontTools.ttLib import TTFont
from fontTools.ttLib.tables.DefaultTable import DefaultTable

HERE = Path(__file__).resolve().parent
SOURCE = HERE / 'buttons.toml'
FILE = 'buttons.ttf'
MAP = 'buttons.map'
LETTERS = 'NotoSans-Regular.ttf'   # the pinned font the icons' letters are drawn from (tools/build/deps.py FONT_PINS)
K = 0.5522847498   # a quarter circle as one cubic: control points at this fraction of the radius


class SourceError(ValueError):
    pass


# the transform of a glyph's own primitives: font units as written
ABSOLUTE = (1.0, lambda x, y: (x, y))


# ---- primitives: each draws one closed region (or a few) into a pathops path

def _circle(p: pathops.Path, cx: float, cy: float, r: float) -> None:
    pen = p.getPen()
    k = K * r
    pen.moveTo((cx, cy + r))
    pen.curveTo((cx + k, cy + r), (cx + r, cy + k), (cx + r, cy))
    pen.curveTo((cx + r, cy - k), (cx + k, cy - r), (cx, cy - r))
    pen.curveTo((cx - k, cy - r), (cx - r, cy - k), (cx - r, cy))
    pen.curveTo((cx - r, cy + k), (cx - k, cy + r), (cx, cy + r))
    pen.closePath()


def _ellipse(p: pathops.Path, cx: float, cy: float, rx: float, ry: float) -> None:
    pen = p.getPen()
    kx, ky = K * rx, K * ry
    pen.moveTo((cx, cy + ry))
    pen.curveTo((cx + kx, cy + ry), (cx + rx, cy + ky), (cx + rx, cy))
    pen.curveTo((cx + rx, cy - ky), (cx + kx, cy - ry), (cx, cy - ry))
    pen.curveTo((cx - kx, cy - ry), (cx - rx, cy - ky), (cx - rx, cy))
    pen.curveTo((cx - rx, cy + ky), (cx - kx, cy + ry), (cx, cy + ry))
    pen.closePath()


def _rect(p: pathops.Path, x0: float, y0: float, x1: float, y1: float, r=0) -> None:
    """A rectangle; r is one corner radius or four: [top left, top right, bottom right, bottom left]."""
    pen = p.getPen()
    tl, tr, br, bl = (min(max(0.0, c), (x1 - x0) / 2, (y1 - y0) / 2) for c in (r if isinstance(r, list) else [r] * 4))
    pen.moveTo((x0, y0 + bl))
    pen.lineTo((x0, y1 - tl))
    if tl:
        pen.curveTo((x0, y1 - tl + K * tl), (x0 + tl - K * tl, y1), (x0 + tl, y1))
    pen.lineTo((x1 - tr, y1))
    if tr:
        pen.curveTo((x1 - tr + K * tr, y1), (x1, y1 - tr + K * tr), (x1, y1 - tr))
    pen.lineTo((x1, y0 + br))
    if br:
        pen.curveTo((x1, y0 + br - K * br), (x1 - br + K * br, y0), (x1 - br, y0))
    pen.lineTo((x0 + bl, y0))
    if bl:
        pen.curveTo((x0 + bl - K * bl, y0), (x0, y0 + bl - K * bl), (x0, y0 + bl))
    pen.closePath()


def _offset(path: pathops.Path, d: float) -> pathops.Path:
    """The filled path grown (d > 0, round corners) or shrunk (d < 0) by |d| on every side: the union with, or the
    difference from, the band its outline traces when stroked 2|d| wide."""
    if d == 0:
        return path
    band = pathops.Path(path)
    band.stroke(2 * abs(d), pathops.LineCap.BUTT_CAP, pathops.LineJoin.ROUND_JOIN, 4)
    band.convertConicsToQuads()   # Skia draws round joins as conics, which the path booleans do not take
    return pathops.op(path, band, pathops.PathOp.UNION if d > 0 else pathops.PathOp.DIFFERENCE, fix_winding=True)


def _rounded(path: pathops.Path, r: float) -> pathops.Path:
    """The path with its convex corners rounded to radius r (shrunk by r, grown back)."""
    return _offset(_offset(path, -r), r)


def _outline(path: pathops.Path, w: float) -> pathops.Path:
    """The band of width w inside the path's edge: an outlined form of any filled shape."""
    return pathops.op(path, _offset(path, -w), pathops.PathOp.DIFFERENCE, fix_winding=True)


def _place(path: pathops.Path, tr) -> pathops.Path:
    """A path drawn in a primitive's own units, put where the transform `tr` (scale, a function placing a point: an
    affine map) puts its points: the map read off the images of three points."""
    ox, oy = tr[1](0, 0)
    (ax, ay), (cx, cy) = tr[1](1, 0), tr[1](0, 1)
    return path.transform(ax - ox, ay - oy, cx - ox, cy - oy, ox, oy)


def _poly(p: pathops.Path, pts: list[tuple[float, float]]) -> None:
    pen = p.getPen()
    pen.moveTo(pts[0])
    for q in pts[1:]:
        pen.lineTo(q)
    pen.closePath()


def _arc_points(cx, cy, r, a0, a1, step=4.0):
    n = max(2, int(abs(a1 - a0) / step) + 1)
    return [(cx + r * math.cos(math.radians(a0 + (a1 - a0) * i / (n - 1))),
             cy + r * math.sin(math.radians(a0 + (a1 - a0) * i / (n - 1)))) for i in range(n)]


def _line(p: pathops.Path, x0, y0, x1, y1, w) -> None:
    dx, dy = x1 - x0, y1 - y0
    d = math.hypot(dx, dy) or 1.0
    nx, ny = -dy / d * w / 2, dx / d * w / 2
    _poly(p, [(x0 + nx, y0 + ny), (x1 + nx, y1 + ny), (x1 - nx, y1 - ny), (x0 - nx, y0 - ny)])


def _union(paths: list[pathops.Path]) -> pathops.Path:
    out = pathops.Path()
    for q in paths:
        out = pathops.op(out, q, pathops.PathOp.UNION, fix_winding=True)
    return out


class Letters:
    """Letters and symbols of Noto Sans Regular placed by their cap height (the mark's `h`), centred on a point, grown
    by `bold` (a share of h on each side) to the weight the console's icons have, and the letters after the first
    `tail` times as tall, on the same baseline (the console's ZL, ZR, SL, SR)."""

    def __init__(self, path: Path):
        self.font = TTFont(path)
        self.cmap = self.font.getBestCmap()
        self.glyphs = self.font.getGlyphSet()
        self.cap = self.font['OS/2'].sCapHeight
        self.hmtx = self.font['hmtx']

    def path(self, text: str, cx: float, cy: float, h: float, track: float = 0, bold: float = 0,
             tail: float = 1.0) -> pathops.Path:
        d = bold * h
        s = (h - 2 * d) / self.cap   # the grown letters are h tall
        names = []
        for ch in text:
            if ord(ch) not in self.cmap:
                raise SourceError(f'letter font has no {ch!r}')
            names.append(self.cmap[ord(ch)])
        sizes = [s] + [s * tail] * (len(names) - 1)
        gap = track + 2 * d   # growing adds 2d to each letter's width: kept out of the gaps between them
        width = sum(self.hmtx[n][0] * k for n, k in zip(names, sizes, strict=True)) + gap * (len(names) - 1)
        x = cx - width / 2
        out = pathops.Path()
        for n, k in zip(names, sizes, strict=True):
            rec = DecomposingRecordingPen(self.glyphs)
            self.glyphs[n].draw(rec)
            rec.replay(TransformPen(out.getPen(), (k, 0, 0, k, x, cy - h / 2 + d)))
            x += self.hmtx[n][0] * k + gap
        return _offset(pathops.simplify(out, fix_winding=True), d)


class Builder:
    """Turns buttons.toml's glyph recipes into outlines."""

    def __init__(self, src: dict, letters: Letters):
        self.src = src
        self.f = src['font']
        self.shapes = src.get('shape', {})
        self.letters = letters
        self.cx, self.cy = self.f['advance'] / 2, self.f['center_y']

    # one primitive (a TOML inline table) into a fresh path, in shape-local or absolute units via `tr`; `grow = d`
    # grows it, `round = r` rounds its convex corners, `outline = w` keeps the band of width w inside its edge
    def prim(self, d: dict, tr) -> pathops.Path:
        p = self._prim(d, tr)
        if 'grow' in d:
            p = _offset(p, d['grow'] * tr[0])
        if 'round' in d:
            p = _rounded(p, d['round'] * tr[0])
        if 'outline' in d:
            p = _outline(p, d['outline'] * tr[0])
        return p

    def _prim(self, d: dict, tr) -> pathops.Path:
        p = pathops.Path()
        sx = tr[0]
        if 'circle' in d:
            x, y, r = d['circle']
            _circle(p, *tr[1](x, y), r * sx)
        elif 'ring' in d:
            x, y, r, w = d['ring']
            a, b = pathops.Path(), pathops.Path()
            _circle(a, *tr[1](x, y), r * sx)
            _circle(b, *tr[1](x, y), (r - w) * sx)
            p = pathops.op(a, b, pathops.PathOp.DIFFERENCE, fix_winding=True)
        elif 'ellipse' in d:   # this and the four below: drawn in their own units, then placed (so they rotate)
            x, y, rx, ry = d['ellipse']
            _ellipse(p, x, y, rx, ry)
            p = _place(p, tr)
        elif 'oval' in d:   # an elliptical ring: [cx, cy, rx, ry, width]
            x, y, rx, ry, w = d['oval']
            _ellipse(p, x, y, rx, ry)
            p = _place(_outline(p, w), tr)
        elif 'ngon' in d:   # a regular polygon: [cx, cy, circumradius, sides, degrees of the first vertex]
            x, y, r, n, a0 = d['ngon']
            _poly(p, [tr[1](x + r * math.cos(math.radians(a0 + 360 * i / n)),
                            y + r * math.sin(math.radians(a0 + 360 * i / n))) for i in range(int(n))])
        elif 'cross' in d:   # a plus: [cx, cy, length of each bar, bar width], square ends
            x, y, n, a = d['cross']
            for w, h in ((n, a), (a, n)):
                q = pathops.Path()
                _rect(q, x - w / 2, y - h / 2, x + w / 2, y + h / 2)
                p = pathops.op(p, q, pathops.PathOp.UNION, fix_winding=True)
            p = _place(p, tr)
        elif 'rect' in d:   # corner: one radius or [top left, top right, bottom right, bottom left]
            x0, y0, x1, y1, *rr = d['rect']
            _rect(p, min(x0, x1), min(y0, y1), max(x0, x1), max(y0, y1), rr[0] if rr else 0)
            p = _place(p, tr)
        elif 'frame' in d:
            x0, y0, x1, y1, r, w = d['frame']
            _rect(p, min(x0, x1), min(y0, y1), max(x0, x1), max(y0, y1), r)
            p = _place(_outline(p, w), tr)
        elif 'poly' in d:
            v = d['poly']
            _poly(p, [tr[1](v[i], v[i + 1]) for i in range(0, len(v), 2)])
        elif 'line' in d:
            x0, y0, x1, y1, w = d['line']
            _line(p, *tr[1](x0, y0), *tr[1](x1, y1), w * sx)
        elif 'arc' in d:   # a thick arc, butt ends: [cx, cy, r, w, from degrees, to degrees]
            x, y, r, w, a0, a1 = d['arc']
            outer = [tr[1](*q) for q in _arc_points(x, y, r, a0, a1)]
            inner = [tr[1](*q) for q in _arc_points(x, y, r - w, a1, a0)]
            _poly(p, outer + inner)
        elif 'text' in d:
            x, y = d.get('at', [0, 0])
            px, py = tr[1](x, y)
            p = self.letters.path(d['text'], px, py, d.get('h', 500) * sx, d.get('track', 0) * sx,
                                  d.get('bold', self.f['letter_bold']), d.get('tail', 1.0))
        elif 'shape' in d:   # in a glyph's own list: placed on the icon's centre; in a shape: in that shape's frame
            spec = {'shape': d['shape'], 'scale': d.get('scale', 1.0), 'at': d.get('at', [0, 0]),
                    'rot': d.get('rot', 0)}
            p = self.mark(spec) if tr is ABSOLUTE else self.mark(spec, tr)
        else:
            raise SourceError(f'unknown primitive {d}')
        return p

    def draw_list(self, items: list[dict], tr) -> pathops.Path:
        """Union of the `add` primitives minus the `cut` ones, in order."""
        out = pathops.Path()
        for d in items:
            q = self.prim(d, tr)
            op = pathops.PathOp.DIFFERENCE if d.get('cut') else pathops.PathOp.UNION
            out = pathops.op(out, q, op, fix_winding=True)
        return out

    def mark(self, spec: dict, outer=None, center=None) -> pathops.Path:
        """A recipe's mark: letters (`text`) or a library shape (`shape`, in a box of -500..500 around 0,0), scaled
        by `scale`, rotated by `rot` degrees and centred on the icon (or `center`, or inside the given transform)."""
        scale, rot = spec.get('scale', 1.0), math.radians(spec.get('rot', 0))
        ox, oy = spec.get('at', [0, 0])
        c, s = math.cos(rot), math.sin(rot)
        mx, my = center or (self.cx, self.cy)
        if outer is None:
            def place(x, y):
                xr, yr = x * c - y * s, x * s + y * c
                return mx + (xr + ox) * scale, my + (yr + oy) * scale
            tr = (scale, place)
        else:
            def place(x, y):
                xr, yr = x * c - y * s, x * s + y * c
                return outer[1]((xr * scale + ox), (yr * scale + oy))
            tr = (scale * outer[0], place)
        if 'text' in spec:
            return self.prim({k: spec[k] for k in ('text', 'h', 'track', 'bold', 'tail') if k in spec}, tr)
        name = spec['shape']
        if name not in self.shapes:
            raise SourceError(f'unknown shape {name!r}')
        return self.draw_list(self.shapes[name], tr)

    def base(self, name: str, glyph: str) -> tuple[dict, pathops.Path]:
        """A base's settings and its drawing; `mirror_of` takes another base's, mirrored left to right (its mark
        offset too), so a right-hand shoulder is the left one's mirror image."""
        bases = self.src['base']
        if name not in bases:
            raise SourceError(f'{glyph}: unknown base {name!r}')
        b = bases[name]
        if 'mirror_of' not in b:
            return b, self.draw_list(b.get('prims', []), ABSOLUTE)
        src, body = self.base(b['mirror_of'], glyph)
        merged = {**src, **{k: v for k, v in b.items() if k != 'mirror_of'}}
        merged['text_dx'] = -src.get('text_dx', 0)
        return merged, body.transform(-1, 0, 0, 1, self.f['advance'], 0)

    def glyph(self, name: str, recipe: dict) -> pathops.Path:
        b, body = self.base(recipe.get('base', 'none'), name)
        ident = ABSOLUTE
        if 'text' in recipe or 'shape' in recipe:
            spec = dict(recipe)
            spec.setdefault('scale', b.get('mark_scale', 1.0))
            if 'text' in spec:
                n = len(spec['text'])
                spec.setdefault('h', b.get('text_h', [560, 400, 300, 230, 190])[min(n, 5) - 1])
                spec['scale'] = 1.0
                spec.setdefault('at', [b.get('text_dx', 0), b.get('text_dy', 0)])
                spec.setdefault('bold', b.get('text_bold', self.f['letter_bold']))
                spec.setdefault('tail', b.get('text_tail', 1.0))
            m = self.mark(spec, center=b.get('center'))
            op = pathops.PathOp.DIFFERENCE if b.get('solid') else pathops.PathOp.UNION
            body = pathops.op(body, m, op, fix_winding=True)
        for extra in recipe.get('add', []):   # in order; one with cut = true removes what is drawn so far
            op = pathops.PathOp.DIFFERENCE if extra.get('cut') else pathops.PathOp.UNION
            body = pathops.op(body, self.prim(extra, ident), op, fix_winding=True)
        for extra in recipe.get('cut', []):
            body = pathops.op(body, self.prim(extra, ident), pathops.PathOp.DIFFERENCE, fix_winding=True)
        if 'fit' in recipe:
            body = fit(body, recipe['fit'], name, recipe.get('stretch', False))
        return body


def fit(path: pathops.Path, box: list[float], name: str, stretch: bool = False) -> pathops.Path:
    """The drawing scaled alike on both axes and moved so its ink box is as large as fits in `box` and centred in it
    (a `fit`: the console's measured box for that icon); with stretch, each axis scaled to fill the box."""
    b = path.bounds
    if not b or b[2] <= b[0] or b[3] <= b[1]:
        raise SourceError(f'{name}: nothing drawn to fit')
    x0, y0, x1, y1 = box
    kx, ky = (x1 - x0) / (b[2] - b[0]), (y1 - y0) / (b[3] - b[1])
    if not stretch:
        kx = ky = min(kx, ky)
    dx = (x0 + x1) / 2 - kx * (b[0] + b[2]) / 2
    dy = (y0 + y1) / 2 - ky * (b[1] + b[3]) / 2
    return path.transform(kx, 0, 0, ky, dx, dy)


def to_ttglyph(path: pathops.Path):
    """A pathops path as a TrueType glyph: overlaps removed, outer contours clockwise, quadratic curves."""
    path = pathops.simplify(path, fix_winding=True, clockwise=True)
    pen = TTGlyphPen(None)
    path.draw(Cu2QuPen(pen, max_err=1.0))
    return pen.glyph()


# ---- the character map, written by hand so every private-use code point has its own slot

def cmap_format4(mapping: dict[int, int]) -> bytes:
    """One format 4 subtable for `mapping` (code point -> glyph id, all in the BMP), every segment addressing the
    glyph id array (idRangeOffset != 0), so each code point's glyph is one 16-bit value the runtime can rewrite.
    Segments: runs of consecutive code points; a gap of up to 16 inside a run is kept with glyph 0 (missing)."""
    cps = sorted(mapping)
    segs: list[list[int]] = []
    for cp in cps:
        if segs and cp - segs[-1][1] <= 16:
            segs[-1][1] = cp
        else:
            segs.append([cp, cp])
    segs.append([0xFFFF, 0xFFFF])
    n = len(segs)
    arrays: list[list[int]] = []
    for lo, hi in segs[:-1]:
        arrays.append([mapping.get(c, 0) for c in range(lo, hi + 1)])
    ends = [hi for _, hi in segs]
    starts = [lo for lo, _ in segs]
    deltas = [0] * (n - 1) + [1]
    offsets = []
    before = 0
    for i in range(n - 1):
        # bytes from this idRangeOffset entry to the segment's first glyph id
        offsets.append(2 * (n - i) + 2 * before)
        before += len(arrays[i])
    offsets.append(0)
    search = 2 ** int(math.log2(n))
    body = struct.pack('>HHHH', 2 * n, 2 * search, int(math.log2(search)), 2 * n - 2 * search)
    body += struct.pack(f'>{n}H', *ends) + b'\0\0' + struct.pack(f'>{n}H', *starts)
    body += struct.pack(f'>{n}h', *deltas) + struct.pack(f'>{n}H', *offsets)
    for a in arrays:
        body += struct.pack(f'>{len(a)}H', *a)
    length = 6 + len(body)
    sub = struct.pack('>HHH', 4, length, 0) + body
    # two encoding records (Unicode BMP and Windows Unicode BMP) sharing the subtable
    return struct.pack('>HHHHLHHL', 0, 2, 0, 3, 20, 3, 1, 20) + sub


def load_source(path: Path = SOURCE) -> dict:
    with path.open('rb') as f:
        return tomllib.load(f)


def code_points(src: dict) -> dict[int, dict]:
    """The console's extension code points as the source lists them: code point -> {f, g, s}."""
    out: dict[int, dict] = {}
    for k, v in src['code'].items():
        lo, _, hi = k.partition('-')
        a, b = int(lo, 16), int(hi or lo, 16)
        for cp in range(a, b + 1):
            if cp in out:
                raise SourceError(f'U+{cp:04X} listed twice')
            out[cp] = dict(v)
    return out


def fit_variants(cps: dict[int, dict], recipes: dict) -> dict[str, dict]:
    """The recipes of the glyphs fitted into a code point's `fit` box (the console's icon there has another box than
    the glyph's), one per glyph and box, named <glyph>.fit<n>; each such code point's entry gets `drawn_as`, the name
    the Nintendo set shows (its `g` stays the glyph the families compare with)."""
    variants: dict[tuple, str] = {}
    out: dict[str, dict] = {}
    for cp, v in sorted(cps.items()):
        if 'fit' not in v:
            continue
        g = v.get('g', 'generic')
        if g not in recipes:
            raise SourceError(f'U+{cp:04X}: unknown glyph {g!r}')
        key = (g, tuple(v['fit']), bool(v.get('stretch')))
        if key not in variants:
            variants[key] = f'{g}.fit{len(variants) + 1}'
            out[variants[key]] = {**recipes[g], 'fit': list(v['fit']), 'stretch': bool(v.get('stretch'))}
        v['drawn_as'] = variants[key]
    return out


# The four-button cluster on a pad whose letters decide the buttons (layout `label`): the game's A, B, X, Y sit at
# the bottom, right, left and top, so each marked position moves (right->down, down->right, up->left, left->up).
# doc: docs/dev/reference/fonts.md#button-glyphs
CLUSTER_BY_LABEL = {'DIR_R.o': 'dots.d', 'DIR_D.o': 'dots.r', 'DIR_U.o': 'dots.l', 'DIR_L.o': 'dots.u',
                    'DIR_RD.o': 'dots.rd', 'DIR_LR.o': 'dots.ud', 'DIR_UR.o': 'dots.ld', 'DIR_LD.o': 'dots.ur',
                    'DIR_UD.o': 'dots.lr', 'DIR_UL.o': 'dots.ul'}


def family_glyphs(src: dict, fam: str, layout: str) -> dict[str, str]:
    """function[.o] -> glyph name for a family in a layout ('label' or 'position'), its parents' entries first."""
    fams = src['family']
    if fam not in fams:
        raise SourceError(f'unknown family {fam!r}')
    f = fams[fam]
    out = family_glyphs(src, f['inherit'], layout) if 'inherit' in f else {}
    out.update(f.get('glyphs', {}))
    face = f.get('face')
    if face:   # glyphs by physical position; the layout says which position each of the game's A B X Y is
        by_pos = layout == 'position' or not f.get('letters')
        where = {'A': 'east', 'B': 'south', 'X': 'north', 'Y': 'west'} if by_pos else \
            {'A': 'south', 'B': 'east', 'X': 'west', 'Y': 'north'}
        for fn, pos in where.items():
            for suffix in ('', '.o'):
                key = pos + suffix
                if key in face:
                    out[fn + suffix] = face[key]
        if not by_pos:   # the cluster's mark follows the button: the game's A (right on the console) is at the bottom
            out.update(CLUSTER_BY_LABEL)
    return out


def build(letters_path: Path, out: Path, src: dict | None = None) -> dict:
    """Writes out/buttons.ttf and out/buttons.map; returns their facts."""
    src = src or load_source()
    f = src['font']
    b = Builder(src, Letters(letters_path))
    recipes = src['glyph']
    order = ['.notdef', 'space', 'ideographic-space', 'cr', 'null']
    glyphs = {'.notdef': to_ttglyph(b.glyph('.notdef', recipes['generic']))}
    for g in ('space', 'ideographic-space', 'cr', 'null'):
        glyphs[g] = TTGlyphPen(None).glyph()
    adv = {'.notdef': f['advance'], 'space': f['space_advance'], 'ideographic-space': f['advance'], 'cr': 0,
           'null': 0}
    for name in recipes:
        order.append(name)
        glyphs[name] = to_ttglyph(b.glyph(name, recipes[name]))
        adv[name] = recipes[name].get('advance', f['advance'])
    # the keyboard: a key cap per key name, a small one for clusters, and the clusters as composites
    kb = src['keyboard']
    keycap, keymini = {}, {}
    for key, label in kb['labels'].items():
        spec = dict(label) if isinstance(label, dict) else {'text': label}
        cap = f'key.{key}'
        recipes_cap = {'base': 'cap', **spec}
        order.append(cap)
        glyphs[cap] = to_ttglyph(b.glyph(cap, recipes_cap))
        adv[cap] = f['advance']
        keycap[key] = cap
        mini = f'keymini.{key}'
        mspec = {'base': 'minicap', **(spec.get('mini', {'text': spec.get('text', key)[:1]}))}
        order.append(mini)
        glyphs[mini] = to_ttglyph(b.glyph(mini, mspec))
        adv[mini] = f['advance']
        keymini[key] = mini
    clusters = {}
    positions = kb['cluster_offsets']   # up, left, down, right: where each small key sits
    default_mini = keymini[kb['cluster_default']]
    for cname in kb['clusters']:
        pen = TTGlyphPen(glyphs)
        for dx, dy in positions:
            pen.addComponent(default_mini, (1, 0, 0, 1, dx, dy))
        gname = f'cluster.{cname}'
        order.append(gname)
        glyphs[gname] = pen.glyph()
        adv[gname] = f['advance']
        clusters[cname] = gname
    cps = code_points(src)
    for name, recipe in fit_variants(cps, recipes).items():
        order.append(name)
        glyphs[name] = to_ttglyph(b.glyph(name, recipe))
        adv[name] = recipe.get('advance', f['advance'])
    gid = {g: i for i, g in enumerate(order)}
    nintendo: dict[int, int] = {0x0000: gid['null'], 0x000D: gid['cr'], 0x0020: gid['space'],
                                0x3000: gid['ideographic-space'], 0x25A0: gid[f['filled_box']],
                                0x25A1: gid[f['empty_box']]}
    for cp, v in cps.items():
        g = v.get('drawn_as', v.get('g', 'generic'))
        if g not in gid:
            raise SourceError(f'U+{cp:04X}: unknown glyph {g!r}')
        nintendo[cp] = gid[g]
    fb = FontBuilder(f['upm'], isTTF=True)
    fb.setupGlyphOrder(order)
    fb.setupCharacterMap({cp: order[g] for cp, g in nintendo.items()})
    fb.setupGlyf(glyphs)
    glyf = fb.font['glyf']
    fb.setupHorizontalMetrics({g: (adv[g], getattr(glyf[g], 'xMin', 0)) for g in order})
    fb.setupHorizontalHeader(ascent=f['ascent'], descent=f['descent'], lineGap=f['line_gap'])
    fb.setupNameTable({
        'copyright': f['copyright'], 'familyName': f['family'], 'styleName': 'Regular',
        'uniqueFontIdentifier': 'mtf-recomp-v2;MTFRButtons-Regular', 'fullName': f['family'],
        'psName': 'MTFRButtons-Regular', 'version': 'Version 1.000', 'description': f['description'],
        'licenseDescription': f['licence'], 'licenseInfoURL': 'https://openfontlicense.org',
    }, mac=False)
    fb.setupOS2(usWeightClass=400, fsType=0, achVendID='NONE', sTypoAscender=f['ascent'],
                sTypoDescender=f['descent'], sTypoLineGap=f['line_gap'], usWinAscent=f['win_ascent'],
                usWinDescent=f['win_descent'], sxHeight=f['x_height'], sCapHeight=f['cap_height'], fsSelection=0x40)
    fb.setupPost(keepGlyphNames=True)
    raw = BytesIO()
    fb.font.save(raw)
    font = TTFont(BytesIO(raw.getvalue()))
    table = DefaultTable('cmap')
    table.data = cmap_format4(nintendo)
    font['cmap'] = table
    final = BytesIO()
    font.save(final, reorderTables=True)
    data = final.getvalue()
    out.mkdir(parents=True, exist_ok=True)
    (out / FILE).write_bytes(data)
    lines = [
        '# The glyph map of buttons.ttf: which glyph each extension code point shows for each controller family.',
        '# Written by tools/fonts/build_fonts.py from tools/fonts/buttons.toml; read by runtime/sdk/services/'
        'pl_buttons.c. doc: docs/dev/reference/fonts.md#button-glyphs',
        'mtfr-buttons 1',
        f'font {len(data)} {hashlib.sha256(data).hexdigest()}',
    ]
    fams = src['family']
    for fam in fams:
        if fam == 'nintendo' or fams[fam].get('abstract') or fam == 'keyboard':
            continue
        for layout in ('label', 'position'):
            table_ = family_glyphs(src, fam, layout)
            pairs = []
            for cp in sorted(cps):
                v = cps[cp]
                fn = v.get('f')
                if not fn:
                    continue
                key = fn + ('.o' if v.get('s') == 'o' else '')
                g = table_.get(key) or table_.get(fn)
                if g and g != v.get('g'):
                    if g not in gid:
                        raise SourceError(f'family {fam}: unknown glyph {g!r}')
                    pairs.append(f'{cp:04X}={gid[g]}')
            lines.append(f'family {fam} {layout} ' + ' '.join(pairs))
    for key in kb['labels']:
        lines.append(f'keycap {key} {gid[keycap[key]]} {gid[keymini[key]]}')
    kmap = kb['functions']
    for cp in sorted(cps):
        fn = cps[cp].get('f')
        if not fn or fn not in kmap:
            continue
        what = kmap[fn]
        if what in kb['clusters']:
            t = kb['clusters'][what]
            lines.append(f'keycluster {cp:04X} {gid[clusters[what]]} ' + ' '.join(t))
        else:
            lines.append(f'keyfn {cp:04X} {what}')
    text = '\n'.join(lines) + '\n'
    (out / MAP).write_text(text, encoding='utf-8', newline='\n')
    drawn = sum(1 for v in cps.values() if v.get('g', 'generic') != 'generic')
    return {'type': 5, 'file': FILE, 'family': f['family'], 'glyphs': len(order), 'code_points': len(nintendo),
            'drawn': drawn, 'generic': len(cps) - drawn, 'bytes': len(data)}
