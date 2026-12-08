"""The project's own button-icon font for the console's built-in font type 5 (the Nintendo extension font) and its
glyph map, built from the declarative source tools/fonts/buttons.toml.

Why: the game writes button and system icons in its text as private-use code points that the console's extension
font draws (measured: U+E0A4 E0A5 E0AB E0AE E0B5 E0B6 E0E4 E0E5 E0EF E0F0 on the routes to the main menu); without a
glyph the game draws '?' in their place. Every icon here is our own drawing (docs/decisions/0011-own-font-set.md):
geometric shapes and letters of Noto Sans Bold (SIL OFL), at the code points the console uses, with the meaning each
has there. The same file holds one set of glyphs per controller family (Nintendo, Xbox, PlayStation, Steam, generic,
keyboard); which one the code points show is chosen by the runtime from player 1's controller (pl_buttons.c), by
rewriting the font's character map in place, so the font carries every family and buttons.map says where each is.

How: each glyph of buttons.toml is a base (a disc, a ring, a shoulder plate, a key cap...) and a mark (letters or a
shape of the file's shape library), combined with path booleans (skia-pathops: the mark is cut out of a solid base,
added inside an outlined one), drawn into TrueType outlines. The character map is written by hand as one format 4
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


def _rect(p: pathops.Path, x0: float, y0: float, x1: float, y1: float, r: float = 0) -> None:
    pen = p.getPen()
    r = min(r, (x1 - x0) / 2, (y1 - y0) / 2)
    if r <= 0:
        pen.moveTo((x0, y0))
        pen.lineTo((x0, y1))
        pen.lineTo((x1, y1))
        pen.lineTo((x1, y0))
        pen.closePath()
        return
    k = K * r
    pen.moveTo((x0, y0 + r))
    pen.lineTo((x0, y1 - r))
    pen.curveTo((x0, y1 - r + k), (x0 + r - k, y1), (x0 + r, y1))
    pen.lineTo((x1 - r, y1))
    pen.curveTo((x1 - r + k, y1), (x1, y1 - r + k), (x1, y1 - r))
    pen.lineTo((x1, y0 + r))
    pen.curveTo((x1, y0 + r - k), (x1 - r + k, y0), (x1 - r, y0))
    pen.lineTo((x0 + r, y0))
    pen.curveTo((x0 + r - k, y0), (x0, y0 + r - k), (x0, y0 + r))
    pen.closePath()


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
    """Letters and symbols of Noto Sans Bold placed by their cap height (the mark's `h`), centred on a point."""

    def __init__(self, path: Path):
        self.font = TTFont(path)
        self.cmap = self.font.getBestCmap()
        self.glyphs = self.font.getGlyphSet()
        self.cap = self.font['OS/2'].sCapHeight
        self.hmtx = self.font['hmtx']

    def draw(self, p: pathops.Path, text: str, cx: float, cy: float, h: float, track: float = 0) -> None:
        s = h / self.cap
        names = []
        for ch in text:
            if ord(ch) not in self.cmap:
                raise SourceError(f'letter font has no {ch!r}')
            names.append(self.cmap[ord(ch)])
        width = sum(self.hmtx[n][0] for n in names) * s + track * (len(names) - 1)
        x = cx - width / 2
        for n in names:
            rec = DecomposingRecordingPen(self.glyphs)
            self.glyphs[n].draw(rec)
            rec.replay(TransformPen(p.getPen(), (s, 0, 0, s, x, cy - h / 2)))
            x += self.hmtx[n][0] * s + track


class Builder:
    """Turns buttons.toml's glyph recipes into outlines."""

    def __init__(self, src: dict, letters: Letters):
        self.src = src
        self.f = src['font']
        self.shapes = src.get('shape', {})
        self.letters = letters
        self.cx, self.cy = self.f['advance'] / 2, self.f['center_y']

    # one primitive (a TOML inline table) into a fresh path, in shape-local or absolute units via `tr`
    def prim(self, d: dict, tr) -> pathops.Path:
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
        elif 'rect' in d:
            x0, y0, x1, y1, *rr = d['rect']
            (ax, ay), (bx, by) = tr[1](x0, y0), tr[1](x1, y1)
            _rect(p, min(ax, bx), min(ay, by), max(ax, bx), max(ay, by), (rr[0] if rr else 0) * sx)
        elif 'frame' in d:
            x0, y0, x1, y1, r, w = d['frame']
            a, b = pathops.Path(), pathops.Path()
            (ax, ay), (bx, by) = tr[1](x0, y0), tr[1](x1, y1)
            ax, bx, ay, by = min(ax, bx), max(ax, bx), min(ay, by), max(ay, by)
            _rect(a, ax, ay, bx, by, r * sx)
            ww = w * sx
            _rect(b, ax + ww, ay + ww, bx - ww, by - ww, max(0, (r - w)) * sx)
            p = pathops.op(a, b, pathops.PathOp.DIFFERENCE, fix_winding=True)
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
            self.letters.draw(p, d['text'], px, py, d.get('h', 500) * sx, d.get('track', 0) * sx)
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
            return self.prim({'text': spec['text'], 'h': spec.get('h', 560), 'track': spec.get('track', 0)}, tr)
        name = spec['shape']
        if name not in self.shapes:
            raise SourceError(f'unknown shape {name!r}')
        return self.draw_list(self.shapes[name], tr)

    def glyph(self, name: str, recipe: dict) -> pathops.Path:
        bases = self.src['base']
        base = recipe.get('base', 'none')
        if base not in bases:
            raise SourceError(f'{name}: unknown base {base!r}')
        b = bases[base]
        ident = ABSOLUTE
        body = self.draw_list(b.get('prims', []), ident)
        if 'text' in recipe or 'shape' in recipe:
            spec = dict(recipe)
            spec.setdefault('scale', b.get('mark_scale', 1.0))
            if 'text' in spec:
                n = len(spec['text'])
                spec.setdefault('h', b.get('text_h', [560, 400, 300, 230, 190])[min(n, 5) - 1])
                spec['scale'] = 1.0
                spec.setdefault('at', [0, b.get('text_dy', 0)])
            m = self.mark(spec, center=b.get('center'))
            op = pathops.PathOp.DIFFERENCE if b.get('solid') else pathops.PathOp.UNION
            body = pathops.op(body, m, op, fix_winding=True)
        for extra in recipe.get('add', []):
            body = pathops.op(body, self.prim(extra, ident), pathops.PathOp.UNION, fix_winding=True)
        for extra in recipe.get('cut', []):
            body = pathops.op(body, self.prim(extra, ident), pathops.PathOp.DIFFERENCE, fix_winding=True)
        return body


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
    gid = {g: i for i, g in enumerate(order)}
    cps = code_points(src)
    nintendo: dict[int, int] = {0x0000: gid['null'], 0x000D: gid['cr'], 0x0020: gid['space'],
                                0x3000: gid['ideographic-space'], 0x25A0: gid[f['filled_box']],
                                0x25A1: gid[f['empty_box']]}
    for cp, v in cps.items():
        g = v.get('g', 'generic')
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
