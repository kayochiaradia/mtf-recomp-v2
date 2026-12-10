"""Compares the project's font set with the console's built-in fonts: coverage, vertical metrics, the Latin
proportions, the advance classes, and the button icons' boxes and stroke weight; draws side-by-side sheets.

Why: decision 0011 ships our own fonts in place of the console's, and the owner saw differences (2026-12-09). This
measures them, so the set is brought to the console's proportions by numbers and the docs carry a before/after table
(docs/research/own-fonts.md). The console's fonts are a measuring reference only: decoded in memory, never copied into
the repository or the build, and nothing of them is written to disk but the rendered comparison sheets (under build/,
git-ignored). Developer-only: it needs the owner's firmware dump, so neither the build nor the gate runs it.

How: each console file is a BFTTF (every little-endian 32-bit word XOR 0x06186249, then an 8-byte header) or a bare
TrueType file, paired by type with the set's file (text_fonts.TYPES, button_font.FILE). Per text type: the code points
the console has and ours lacks, the vertical metrics per em, the cap and x heights measured on the outlines of 'H' and
'x', the mean advance of each class of CLASSES and its share at full width, and how many code points differ in advance
by more than 2 % of an em. For the icons (type 5): each code point's box on a 1024-unit em and its stroke (twice the
ink area over the outline's length), the median per drawing class of buttons.toml, and the code points the game draws
up to the main menu. THRESHOLDS says what passes; over one, the exit status is 1.

Usage: uv run python tools/fonts/compare_console.py --console DIR [--ours build/fonts] [--sheets build/fonts-compare]
       [--no-sheets] [--list]
Exit: 0 within the thresholds, 1 over one (each is printed), 2 when a file is missing or not a font.
doc: docs/dev/reference/fonts.md#comparing-with-the-console
"""

from __future__ import annotations

import argparse
import statistics
import struct
import sys
from dataclasses import dataclass, field
from io import BytesIO
from pathlib import Path

from fontTools.pens.areaPen import AreaPen
from fontTools.pens.boundsPen import BoundsPen
from fontTools.pens.perimeterPen import PerimeterPen
from fontTools.ttLib import TTFont

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(HERE))
import button_font  # noqa: E402
import text_fonts  # noqa: E402

KEY = 0x06186249          # the BFTTF word key (nxnative docs/reference/services.md, "Shared font address")
FONT_MAGICS = (b'\x00\x01\x00\x00', b'OTTO', b'true')
# the names a dump gives each type: this project's setup of another game, or the firmware's own file names
CONSOLE_NAMES = {
    0: ('0-standard', 'FontStandard'), 1: ('1-chinese-simplified', 'FontChineseSimplified'),
    2: ('2-chinese-simplified-extension', 'FontExtendedChineseSimplified'),
    3: ('3-chinese-traditional', 'FontChineseTraditional'), 4: ('4-korean', 'FontKorean'),
    5: ('5-nintendo-extension', 'FontNintendoExtended'),
}
# the advance classes compared (code points both fonts map); "full" is the share at a full em
CLASSES = (
    ('digits', tuple(range(0x30, 0x3A))), ('space', (0x20,)), ('Latin capitals', tuple(range(0x41, 0x5B))),
    ('Latin small', tuple(range(0x61, 0x7B))), ('Greek', tuple(range(0x391, 0x3CA))),
    ('Cyrillic', tuple(range(0x410, 0x450))), ('kana', tuple(range(0x3041, 0x30FB))),
    ('Hangul syllables', tuple(range(0xAC00, 0xD7A4))), ('Hangul jamo', tuple(range(0x3131, 0x318F))),
    ('ideographs', tuple(range(0x4E00, 0x9FA6))),
    ('full-width forms', tuple(range(0xFF01, 0xFF5F))),
)
# icons the game asks for on the routes to the main menu (docs/research/own-fonts.md#measured-in-the-game)
MAIN_MENU = (0xE0A4, 0xE0A5, 0xE0AB, 0xE0AE, 0xE0B5, 0xE0B6, 0xE0E4, 0xE0E5, 0xE0EF, 0xE0F0)
FULL = 0.98   # an advance at or above this share of the em counts as full width
# What passes (docs/dev/reference/fonts.md#comparing-with-the-console). Em fractions unless said; icons in 1/1024 em.
THRESHOLDS = {
    'height': 0.01,          # cap and x height
    'class advance': 0.01,   # the mean advance of the digits and of the space
    'full share': 0.05,      # a class the console sets full width: ours at most this share short of it
    'line': 0.002,           # hhea, typographic and Windows ascent, descent and gap
    'icon box': 60,          # an icon whose box differs more than this counts in 'icons over'
    'icons over': 0,         # how many may
    'main menu box': 40,     # each of MAIN_MENU
}
# code points the console has that the set does not, with the reason (docs/dev/reference/fonts.md#what-we-ship)
KNOWN_GAPS: dict[int, tuple[tuple[int, int, str], ...]] = {
    3: ((0xF7EF, 0xF816, "Big5 ETEN cells C8A5 to C8CC: no Big5 table gives them a character (the WHATWG index "
                         "has none); the console's font draws its own digit pairs there"),),
}


class CompareError(RuntimeError):
    pass


def decode(data: bytes) -> bytes:
    """A console font file as a TrueType font: a BFTTF decoded (each little-endian word XOR KEY, the 8-byte header
    dropped) or a bare TrueType or OpenType file as it is."""
    if data[:4] in FONT_MAGICS:
        return data
    n = len(data) // 4
    words = struct.unpack(f'<{n}I', data[:n * 4])
    out = struct.pack(f'<{n}I', *(w ^ KEY for w in words))[8:] + data[n * 4:]
    if out[:4] not in FONT_MAGICS:
        raise CompareError('neither a BFTTF nor a TrueType font')
    return out


def console_file(folder: Path, t: int) -> Path:
    for stem in CONSOLE_NAMES[t]:
        for ext in ('.bfttf', '.ttf'):
            if (folder / (stem + ext)).is_file():
                return folder / (stem + ext)
    raise CompareError(f'{folder}: no type {t} font ({" or ".join(s + ".bfttf" for s in CONSOLE_NAMES[t])})')


def our_file(folder: Path, t: int) -> Path:
    name = button_font.FILE if t == 5 else text_fonts.TYPES[t].file
    if not (folder / name).is_file():
        raise CompareError(f'{folder / name} not found: build the set first (tools/fonts/build_fonts.py)')
    return folder / name


@dataclass
class Report:
    """What one run found: printed lines and the thresholds passed over."""
    lines: list[str] = field(default_factory=list)
    over: list[str] = field(default_factory=list)

    def say(self, text: str = '') -> None:
        self.lines.append(text)

    def check(self, ok: bool, what: str) -> None:
        if not ok:
            self.over.append(what)


def ranges(cps) -> list[tuple[int, int]]:
    out: list[list[int]] = []
    for c in sorted(cps):
        if out and c == out[-1][1] + 1:
            out[-1][1] = c
        else:
            out.append([c, c])
    return [(a, b) for a, b in out]


def fmt_ranges(rs: list[tuple[int, int]], limit: int | None) -> str:
    words = [f'{a:04X}' if a == b else f'{a:04X}-{b:04X}' for a, b in rs]
    if limit is not None and len(words) > limit:
        return ' '.join(words[:limit]) + f' ... ({len(words) - limit} more ranges)'
    return ' '.join(words)


def vertical(font: TTFont) -> dict[str, float]:
    """The vertical metrics per em, and the font's box (head yMax, -yMin) to set the Windows ones against."""
    u, h, o, hd = font['head'].unitsPerEm, font['hhea'], font['OS/2'], font['head']
    return {'hhea ascent': h.ascent / u, 'hhea descent': -h.descent / u, 'hhea gap': h.lineGap / u,
            'typo ascent': o.sTypoAscender / u, 'typo descent': -o.sTypoDescender / u, 'typo gap': o.sTypoLineGap / u,
            'win ascent': o.usWinAscent / u, 'win descent': o.usWinDescent / u,
            'box top': hd.yMax / u, 'box bottom': -hd.yMin / u}


def reach(font: TTFont, cps) -> tuple[float, float]:
    """How far above the baseline and below it (per em) the glyphs of the given code points reach."""
    u, gs, cmap = font['head'].unitsPerEm, font.getGlyphSet(), font.getBestCmap()
    top = bottom = 0.0
    for name in {cmap[c] for c in cps if c in cmap}:
        pen = BoundsPen(gs, ignoreSinglePoints=True)
        gs[name].draw(pen)
        if pen.bounds:
            top, bottom = max(top, pen.bounds[3] / u), max(bottom, -pen.bounds[1] / u)
    return top, bottom


def glyph_box(font: TTFont, cp: int) -> tuple[float, float, float, float] | None:
    name = font.getBestCmap().get(cp)
    if name is None:
        return None
    pen = BoundsPen(font.getGlyphSet(), ignoreSinglePoints=True)
    font.getGlyphSet()[name].draw(pen)
    return pen.bounds


def heights(font: TTFont) -> dict[str, float]:
    """Cap and x height measured on the outlines of 'H' and 'x' (the OS/2 fields can say otherwise)."""
    u = font['head'].unitsPerEm
    out = {}
    for what, cp in (('cap', 0x48), ('x', 0x78)):
        box = glyph_box(font, cp)
        out[what] = box[3] / u if box else float('nan')
    return out


def advances(font: TTFont) -> dict[int, float]:
    u, hmtx = font['head'].unitsPerEm, font['hmtx']
    return {cp: hmtx[name][0] / u for cp, name in font.getBestCmap().items()}


def class_table(con: dict[int, float], ours: dict[int, float]) -> dict[str, tuple[int, float, float, float, float]]:
    """class -> (code points both have, console mean, ours mean, console full share, ours full share)."""
    out = {}
    for name, cps in CLASSES:
        both = [c for c in cps if c in con and c in ours]
        if not both:
            continue
        out[name] = (len(both), statistics.fmean(con[c] for c in both), statistics.fmean(ours[c] for c in both),
                     sum(con[c] >= FULL for c in both) / len(both), sum(ours[c] >= FULL for c in both) / len(both))
    return out


def known_gap(t: int, cp: int) -> bool:
    return any(lo <= cp <= hi for lo, hi, _ in KNOWN_GAPS.get(t, ()))


def check_windows_box(t: int, vc: dict, vo: dict, need: tuple[float, float], r: Report) -> None:
    """The Windows ascent and descent: not below the console's (a glyph the console draws whole is not clipped) and
    not above it unless our glyphs at the code points the console also maps reach further (docs/dev/reference/
    fonts.md#metrics)."""
    r.say(f'   our glyphs at the console\'s code points reach {need[0]:.3f} up and {need[1]:.3f} down')
    for k, n in (('win ascent', need[0]), ('win descent', need[1])):
        lo, hi = vc[k], max(vc[k], n)
        r.check(lo - THRESHOLDS['line'] <= vo[k] <= hi + THRESHOLDS['line'],
                f'type {t}: {k} {vo[k]:.3f}, the console {vc[k]:.3f} (ours may reach {hi:.3f})')


def compare_text(t: int, con: TTFont, ours: TTFont, r: Report, list_all: bool) -> dict:
    """One text type: prints its tables, records the thresholds passed over, returns the summary numbers."""
    cc, oc = con.getBestCmap(), ours.getBestCmap()
    missing = set(cc) - set(oc)
    unknown = sorted(c for c in missing if not known_gap(t, c))
    r.say(f'== type {t} ({text_fonts.TYPES[t].file}): console {len(cc)} code points, ours {len(oc)}; missing in '
          f'ours {len(missing)} ({len(missing) - len(unknown)} known), extra in ours {len(set(oc) - set(cc))}')
    if unknown:
        r.say(f'   missing: {fmt_ranges(ranges(unknown), None if list_all else 40)}')
    r.check(not unknown, f'type {t}: {len(unknown)} code points the console has are missing (not in KNOWN_GAPS)')
    vc, vo = vertical(con), vertical(ours)
    r.say('   vertical (em)  ' + '  '.join(f'{k} {vc[k]:.3f}/{vo[k]:.3f}' for k in vc))
    for k in vc:
        if not k.startswith(('box', 'win')):
            r.check(abs(vc[k] - vo[k]) <= THRESHOLDS['line'], f'type {t}: {k} {vo[k]:.3f}, the console {vc[k]:.3f}')
    check_windows_box(t, vc, vo, reach(ours, set(cc) & set(oc)), r)
    hc, ho = heights(con), heights(ours)
    r.say(f'   cap height {hc["cap"]:.3f}/{ho["cap"]:.3f}  x height {hc["x"]:.3f}/{ho["x"]:.3f} (console/ours, '
          'measured on H and x)')
    for k in ('cap', 'x'):
        if hc[k] == hc[k]:   # the console's font has the letter (its type 2 has no ASCII letters)
            r.check(abs(hc[k] - ho[k]) <= THRESHOLDS['height'], f'type {t}: {k} height {ho[k]:.3f}, the console '
                    f'{hc[k]:.3f}')
    ac, ao = advances(con), advances(ours)
    table = class_table(ac, ao)
    r.say('   class               n   console  ours   full: console  ours')
    for name, (n, mc, mo, fc, fo) in table.items():
        r.say(f'   {name:<18}{n:>5}   {mc:.3f}   {mo:.3f}         {fc:5.0%}  {fo:5.0%}')
        if name in ('digits', 'space'):
            r.check(abs(mc - mo) <= THRESHOLDS['class advance'], f'type {t}: {name} advance {mo:.3f}, the console '
                    f'{mc:.3f}')
        if fc >= 1 - THRESHOLDS['full share']:
            r.check(fo >= fc - THRESHOLDS['full share'], f'type {t}: {name} full width {fo:.0%}, the console {fc:.0%}')
    shared = set(ac) & set(ao)
    diff = [c for c in shared if abs(ac[c] - ao[c]) > 0.02]
    latin = [c for c in diff if c < 0x250]
    r.say(f'   advance differs by more than 2 % of an em: {len(diff)} of {len(shared)} ({len(latin)} below U+0250)')
    return {'missing': len(missing), 'cap': (hc['cap'], ho['cap']), 'x': (hc['x'], ho['x']), 'classes': table,
            'diff': len(diff), 'latin diff': len(latin), 'vertical': (vc, vo)}


def icon_class(src: dict) -> dict[int, str]:
    """code point -> its drawing class: the recipe's base, or the glyph name's first part for unbased drawings."""
    glyphs = src['glyph']
    out = {}
    for cp, v in button_font.code_points(src).items():
        g = v.get('g', 'generic')
        base = glyphs[g].get('base', 'none')
        out[cp] = base if base != 'none' else g.split('.')[0]
    return out


def icon_facts(font: TTFont) -> dict[int, tuple[tuple[float, float, float, float], float] | None]:
    """code point -> (box in 1/1024 em, stroke = 2 * area / perimeter), None for an empty glyph."""
    s = 1024 / font['head'].unitsPerEm
    gs = font.getGlyphSet()
    out = {}
    for cp, name in font.getBestCmap().items():
        b, a, p = BoundsPen(gs, ignoreSinglePoints=True), AreaPen(gs), PerimeterPen(gs)
        for pen in (b, a, p):
            gs[name].draw(pen)
        if b.bounds is None or p.value == 0:
            out[cp] = None
            continue
        out[cp] = (tuple(v * s for v in b.bounds), 2 * abs(a.value) * s / p.value)
    return out


def box_diff(a, b) -> float:
    return max(abs(x - y) for x, y in zip(a, b, strict=True))


def compare_icons(con: TTFont, ours: TTFont, r: Report) -> dict:
    fc, fo = icon_facts(con), icon_facts(ours)
    classes = icon_class(button_font.load_source())
    both = [c for c in fc if fc[c] and fo.get(c)]
    over = sorted(c for c in both if box_diff(fc[c][0], fo[c][0]) > THRESHOLDS['icon box'])
    r.say(f'== type 5 ({button_font.FILE}): console {len(fc)} code points, {sum(1 for v in fc.values() if v)} with '
          f'ink; ours {len(fo)}; both drawn {len(both)}; box differs by more than {THRESHOLDS["icon box"]} units: '
          f'{len(over)}')
    r.check(len(over) <= THRESHOLDS['icons over'], f'type 5: {len(over)} icon boxes differ by more than '
            f'{THRESHOLDS["icon box"]} units (at most {THRESHOLDS["icons over"]})')
    r.say('   class            n   console box (median x0 y0 x1 y1)   ours box               stroke console/ours')
    by: dict[str, list[int]] = {}
    for c in both:
        by.setdefault(classes.get(c, '?'), []).append(c)
    for name in sorted(by, key=lambda k: -len(by[k])):
        cps = by[name]
        mc = [round(statistics.median(fc[c][0][i] for c in cps)) for i in range(4)]
        mo = [round(statistics.median(fo[c][0][i] for c in cps)) for i in range(4)]
        sc, so = statistics.median(fc[c][1] for c in cps), statistics.median(fo[c][1] for c in cps)
        r.say(f'   {name:<14}{len(cps):>4}   {mc[0]:>5} {mc[1]:>5} {mc[2]:>5} {mc[3]:>5}            '
              f'{mo[0]:>5} {mo[1]:>5} {mo[2]:>5} {mo[3]:>5}   {sc:5.0f} / {so:3.0f}')
    r.say('   the main menu\'s icons (console box, ours, largest difference):')
    for c in MAIN_MENU:
        if fc.get(c) and fo.get(c):
            d = box_diff(fc[c][0], fo[c][0])
            r.say(f'   {c:04X} {classes.get(c, "?"):<10} {[round(v) for v in fc[c][0]]} '
                  f'{[round(v) for v in fo[c][0]]} {d:.0f}; stroke {fc[c][1]:.0f}/{fo[c][1]:.0f}')
            r.check(d <= THRESHOLDS['main menu box'], f'type 5: U+{c:04X} box differs by {d:.0f} units')
    if over:
        r.say(f'   over: {" ".join(f"{c:04X}" for c in over[:80])}{" ..." if len(over) > 80 else ""}')
    return {'over': len(over), 'both': len(both), 'by class': {k: len(v) for k, v in by.items()}}


# ---- sheets (Pillow, a development dependency: imported only when drawing)

SAMPLES = {
    0: ('Aperte L + R para começar. 0123456789', 'HAMBURGEFONTSIV hamburgefontsiv', 'Ação ÀÉÍÓÚ ãõç ¿?¡! ×÷±'),
    1: ('Aperte 0123456789 ABC xyz', 'ΑΒΓΔ αβγδ АБВГ абвг', '按键开始。网球比赛'),
    2: ('Aperte 0123456789 ABC xyz', '→←↑↓ ①②③ ■□▲△', 'ÀÉÍÓÚ ãõç'),
    3: ('Aperte 0123456789 ABC xyz', 'ΑΒΓΔ αβγδ АБВГ абвг', '按鍵開始。網球比賽'),
    4: ('Aperte 0123456789 ABC xyz', '버튼을 눌러 시작하세요', 'ΑΒΓΔ АБВГ ①②③'),
}


def text_sheet(pairs: dict[int, tuple[bytes, bytes]], out: Path) -> Path:
    """Each text type's samples: the console's line in black above ours in blue, at the same pixel size."""
    from PIL import Image, ImageDraw, ImageFont  # noqa: PLC0415

    size, row = 40, 58
    img = Image.new('RGB', (1500, 30 + len(pairs) * (30 + 6 * row)), 'white')
    d = ImageDraw.Draw(img)
    y = 10
    for t, (con, ours) in pairs.items():
        fcon, fours = ImageFont.truetype(BytesIO(con), size), ImageFont.truetype(BytesIO(ours), size)
        d.text((10, y), f'type {t}: console (black) / ours (blue)', fill='gray')
        y += 30
        for line in SAMPLES[t]:
            d.text((20, y), line, font=fcon, fill='black')
            d.text((20, y + row), line, font=fours, fill=(0, 60, 160))
            y += 2 * row
    out.parent.mkdir(parents=True, exist_ok=True)
    img.save(out)
    return out


def icon_sheets(con: bytes, ours: bytes, cps: list[int], folder: Path) -> list[Path]:
    """Pages of 120 icons: the code point, the console's in black on the left, ours in blue on the right."""
    from PIL import Image, ImageDraw, ImageFont  # noqa: PLC0415

    fcon, fours = ImageFont.truetype(BytesIO(con), 56), ImageFont.truetype(BytesIO(ours), 56)
    cols, cw, ch = 10, 150, 96
    folder.mkdir(parents=True, exist_ok=True)
    pages = []
    for p, at in enumerate(range(0, len(cps), 120)):
        page = cps[at:at + 120]
        img = Image.new('RGB', (cols * cw, (len(page) + cols - 1) // cols * ch), 'white')
        d = ImageDraw.Draw(img)
        for i, c in enumerate(page):
            x, y = i % cols * cw, i // cols * ch
            d.text((x + 2, y + 2), f'{c:04X}', fill='gray')
            d.text((x + 8, y + 22), chr(c), font=fcon, fill='black')
            d.text((x + 78, y + 22), chr(c), font=fours, fill=(0, 60, 160))
            d.rectangle((x, y, x + cw - 1, y + ch - 1), outline=(220, 220, 220))
        pages.append(folder / f'buttons-{p}.png')
        img.save(pages[-1])
    return pages


def sheets_allowed(folder: Path) -> bool:
    """Sheets show the console's drawings: inside the repository they go only under build/ (git-ignored)."""
    p, root = folder.resolve(), ROOT.resolve()
    return not (p == root or root in p.parents) or p == root / 'build' or (root / 'build') in p.parents


def run(console: Path, ours: Path, sheets: Path | None, list_all: bool = False) -> Report:
    if sheets is not None and not sheets_allowed(sheets):
        raise CompareError(f'{sheets}: the sheets show the console\'s drawings; inside the repository they go under '
                           'build/ only')
    r = Report()
    raw: dict[int, tuple[bytes, bytes]] = {}
    for t in range(6):
        raw[t] = (decode(console_file(console, t).read_bytes()), our_file(ours, t).read_bytes())
    for t in range(5):
        compare_text(t, TTFont(BytesIO(raw[t][0]), lazy=True), TTFont(BytesIO(raw[t][1]), lazy=True), r, list_all)
    con5, ours5 = TTFont(BytesIO(raw[5][0])), TTFont(BytesIO(raw[5][1]))
    compare_icons(con5, ours5, r)
    if sheets is not None:
        drawn = [c for c, v in icon_facts(con5).items() if v]
        made = [text_sheet({t: raw[t] for t in range(5)}, sheets / 'text.png'),
                *icon_sheets(raw[5][0], raw[5][1], sorted(drawn), sheets)]
        r.say(f'sheets: {len(made)} in {sheets}')
    return r


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--console', type=Path, required=True, help="the folder of the console's six shared fonts")
    ap.add_argument('--ours', type=Path, default=ROOT / 'build' / 'fonts')
    ap.add_argument('--sheets', type=Path, default=ROOT / 'build' / 'fonts-compare')
    ap.add_argument('--no-sheets', action='store_true')
    ap.add_argument('--list', action='store_true', help='every missing range, not the first 40')
    a = ap.parse_args(argv)
    try:
        r = run(a.console, a.ours, None if a.no_sheets else a.sheets, a.list)
    except (CompareError, OSError) as e:
        print(f'compare: {e}', file=sys.stderr)
        return 2
    print('\n'.join(r.lines))
    for what in r.over:
        print(f'over: {what}')
    print(f'compare: {"within the thresholds" if not r.over else f"{len(r.over)} over the thresholds"}')
    return 1 if r.over else 0


if __name__ == '__main__':
    sys.exit(main())
