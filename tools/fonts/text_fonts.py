"""The project's own text fonts for the console's built-in font types 0 to 4 (standard, Chinese simplified, Chinese
simplified extension, Chinese traditional, Korean), made from pinned SIL OFL fonts.

Why: the game asks the system for its built-in fonts (nn::pl) and draws with them whatever its own fonts lack (measured:
the substitute '?', the copyright sign in Chinese, the ASCII it prefills at boot) and the button icons (type 5,
button_font.py). The project ships its own set instead of the console's (docs/decisions/0011-own-font-set.md): each
type's font plays the same role, made here from Noto Sans (Latin, Greek, Cyrillic) and Noto Sans CJK (JP, SC, TC, KR).

How, two ways (docs/dev/reference/fonts.md#what-we-ship):
- merged (types 0 and 2): Latin, Greek and Cyrillic of Noto Sans with, for the standard font, Noto Sans CJK JP: its
  kanji within the cp932 repertoire and every symbol and kana it has (the console's standard font is Latin, Greek,
  Cyrillic and Japanese with symbols). The
  outlines are drawn into one new TrueType font (CFF sources converted with cu2qu, overlaps kept: TrueType fills by
  non-zero winding).
- subset (types 1, 3 and 4): the region's Noto Sans CJK cut down to the role's code points, its CFF outlines kept as
  they are (half the size of TrueType for the same glyphs: the six fonts must fit the console's 17 MiB of shared
  memory, decision 0011). Chinese simplified keeps all the regional font has (GB 18030); Chinese traditional the cp950
  (Big5) repertoire and Korean the cp949 one, each with every symbol, kana and Latin letter of the font.
In both ways the Latin, Greek and Cyrillic letters are Noto Sans' (in the subsets they replace the letters the CJK font
draws narrower than an em), scaled to the console's cap and x height, with the console's widths for the classes it
sets alike (every digit, the space, and in the Chinese simplified and Korean fonts the characters set in a full em),
and the console's vertical metrics (docs/dev/reference/fonts.md#metrics). Each type then adds the characters
coverage.toml lists (the console's font of the type has them), from the first pinned font that has each: Noto Sans,
Noto Sans CJK (the region's first), Noto Sans Math, Symbols, Symbols 2; its C0 controls as empty glyphs; and the
private-use code points coverage.toml aliases (and, for Chinese traditional, Big5's ETEN cells) pointing at the glyphs
of the characters an encoding standard gives them. Names are our own (Noto is a
trademark; the OFL names no Reserved Font Name for these fonts, renaming is still the clean way for a Modified
Version); no hinting (the engine renders the unhinted CFF fonts of the game itself, measured).

Used by build_fonts.py (`uv run python tools/fonts/build_fonts.py`).
"""

from __future__ import annotations

import math
import tomllib
import unicodedata
from dataclasses import dataclass
from functools import cache
from pathlib import Path
from typing import NamedTuple

from cff_glyphs import CffGlyphs
from fontTools import subset
from fontTools.fontBuilder import FontBuilder
from fontTools.pens.boundsPen import BoundsPen
from fontTools.pens.cu2quPen import Cu2QuPen
from fontTools.pens.recordingPen import DecomposingRecordingPen
from fontTools.pens.transformPen import TransformPen
from fontTools.pens.ttGlyphPen import TTGlyphPen
from fontTools.ttLib import TTFont

LATIN = 'NotoSans-Regular.ttf'
LATIN_NARROW = 'NotoSans-SemiCondensed.ttf'
CJK = {'JP': 'NotoSansJP-Regular.otf', 'SC': 'NotoSansSC-Regular.otf', 'TC': 'NotoSansTC-Regular.otf',
       'KR': 'NotoSansKR-Regular.otf'}
# drawn to match Noto Sans: scaled with it, like it
SYMBOL_FONTS = ('NotoSansMath-Regular.ttf', 'NotoSansSymbols-Regular.ttf', 'NotoSansSymbols2-Regular.ttf')
COVERAGE = Path(__file__).with_name('coverage.toml')
# letterlike symbols to miscellaneous symbols and arrows: the console's CJK fonts set them a full em
SYMBOL_BLOCKS = ((0x2100, 0x2BFF),)
# Microsoft cp950 maps Big5's ETEN rows C6A1 to C8FE to these private-use code points, in order
ETEN = (0xF6B1, 0xF848)
# doc: docs/dev/reference/fonts.md#metrics
# The console's built-in text fonts put the ascent at 880 and the descent at 120 of 1000 (901 and 123 of 1024 in the
# fonts on a 1024-unit em) and the typographic line gap at half an em; ours the same.
ASCENT, DESCENT, TYPO_GAP = 880, -120, 500
UPM = 1000
# The console's Latin letters, cap and x height per 1000: types 0, 1, 2 and 4 share one design, type 3 has its own
HEIGHTS, HEIGHTS_TC = (788, 589), (765, 559)
SPACES = (0x20, 0xA0)
# Hangul syllables, compatibility jamo, parenthesised and circled Hangul: set in a full em in the Korean font
HANGUL = ((0xAC00, 0xD7A3), (0x3131, 0x318E), (0x3200, 0x321E), (0x3260, 0x327F))
# Latin, Greek, Cyrillic and their marks: taken from Noto Sans, so the merged fonts write them the same way
LGC_RANGES = ((0x0000, 0x036F), (0x0370, 0x03FF), (0x0400, 0x052F), (0x1E00, 0x1EFF), (0x2C60, 0x2C7F),
              (0xA720, 0xA7FF))
# the large blocks a code page limits (ideographs, Hangul syllables); everything else of a CJK font is kept
BIG_BLOCKS = ((0x3400, 0x4DBF), (0x4E00, 0x9FFF), (0xAC00, 0xD7AF), (0xF900, 0xFAFF), (0x20000, 0x3FFFF))
OFL_LICENCE = ('This Font Software is licensed under the SIL Open Font License, Version 1.1. This license is available '
               'with a FAQ at: https://openfontlicense.org')
OFL_URL = 'https://openfontlicense.org'


@dataclass(frozen=True)
class TextFont:
    """One built-in font type of the set: its file, its own names, its sources, the code points it keeps and the
    console's metrics it takes (docs/dev/reference/fonts.md#metrics)."""
    type: int
    file: str
    family: str        # the name the font engine reports (unique per type: the game loads several into one engine)
    cjk: str | None    # the region's Noto Sans CJK file, or None
    way: str           # 'merged' (TrueType drawn from Noto Sans and the CJK font) or 'subset' (the CJK font, CFF kept)
    charset: str | None   # the legacy code page whose repertoire limits the CJK part (None: all the CJK font has)
    latin: str = LATIN    # the width of Noto Sans its Latin, Greek and Cyrillic letters are drawn from
    heights: tuple[int, int] = HEIGHTS   # the cap and x height those letters are scaled to (the console's)
    digit: int = 660      # every digit's advance (tabular, each digit centred)
    space: int = 333      # the space's and the no-break space's advance
    line_gap: int = 0     # hhea's line gap
    win: tuple[int, int] = (1131, 369)   # the console's Windows ascent and descent, the least ours has
    core: str = 'cp932'   # the code page whose characters' glyphs the Windows ascent and descent hold whole
    full_em: str = ''     # set in a full em and centred: 'gb2312' (its two-byte characters), 'hangul' (HANGUL)
    regions: tuple[str, ...] = ('JP', 'SC', 'TC', 'KR')   # the CJK fonts an added character is looked for in
    symbols_em: bool = True   # symbols of SYMBOL_BLOCKS drawn from Noto Sans or its symbol fonts set in a full em
    eten: bool = False        # Big5's ETEN private-use code points point at their characters


# doc: docs/dev/reference/fonts.md#what-we-ship
TYPES = (
    TextFont(0, 'standard.ttf', 'MTFR Sans', 'NotoSansJP-Regular.otf', 'merged', 'cp932'),
    TextFont(1, 'chinese-simplified.otf', 'MTFR Sans SC', 'NotoSansSC-Regular.otf', 'subset', None,
             win=(991, 509), core='gbk', full_em='gb2312', regions=('SC', 'TC', 'JP', 'KR')),
    TextFont(2, 'chinese-simplified-ext.ttf', 'MTFR Sans SC Ext', None, 'merged', None, core='gbk',
             regions=('SC', 'JP', 'TC', 'KR')),
    TextFont(3, 'chinese-traditional.otf', 'MTFR Sans TC', 'NotoSansTC-Regular.otf', 'subset', 'cp950',
             latin=LATIN_NARROW, heights=HEIGHTS_TC, digit=529, space=283, line_gap=500, win=(1135, 365),
             core='cp950', regions=('TC', 'JP', 'KR', 'SC'), symbols_em=False, eten=True),
    TextFont(4, 'korean.otf', 'MTFR Sans KR', 'NotoSansKR-Regular.otf', 'subset', 'cp949', core='cp949',
             full_em='hangul', regions=('KR', 'TC', 'JP', 'SC')),
)


def parse_ranges(text: str) -> frozenset[int]:
    """'0041 0100-017F' -> the code points."""
    out: set[int] = set()
    for item in text.split():
        lo, _, hi = item.partition('-')
        out.update(range(int(lo, 16), int(hi or lo, 16) + 1))
    return frozenset(out)


def parse_aliases(text: str) -> dict[int, int]:
    """'E78D=FE10 F001=FB01' -> {private-use code point: the character it stands for}."""
    return {int(a, 16): int(b, 16) for a, b in (item.split('=') for item in text.split())}


class Coverage(NamedTuple):
    add: frozenset[int]        # characters to add
    controls: frozenset[int]   # C0 controls mapped to an empty glyph
    alias: dict[int, int]      # private-use code point -> the character whose glyph it takes


@cache
def coverage(type_: int) -> Coverage:
    """The type's additions from coverage.toml, its ETEN cells (Chinese traditional) joined to the aliases."""
    entry = tomllib.loads(COVERAGE.read_text(encoding='utf-8'))['types'].get(str(type_), {})
    alias = parse_aliases(entry.get('alias', ''))
    if TYPES[type_].eten:
        alias = {p: c for p in range(ETEN[0], ETEN[1] + 1) if (c := eten(p))} | alias
    return Coverage(parse_ranges(entry.get('add', '')), parse_ranges(entry.get('controls', '')), alias)


def canonical(cp: int) -> int | None:
    """The unified ideograph a CJK compatibility ideograph stands for (its canonical decomposition), else None."""
    d = unicodedata.decomposition(chr(cp))
    return int(d, 16) if 0xF900 <= cp <= 0xFAFF and d and ' ' not in d and not d.startswith('<') else None


def eten(pua: int) -> int | None:
    """The character of an ETEN private-use code point: Microsoft cp950 puts Big5 C6A1 to C8FE there in order (157
    cells a lead byte, from trail 40), and Big5-HKSCS decodes those bytes to their characters."""
    i = pua - (ETEN[0] - 63)
    t = i % 157
    try:
        s = bytes([0xC6 + i // 157, 0x40 + t if t < 63 else 0x62 + t]).decode('big5hkscs')
    except UnicodeDecodeError:
        return None
    return ord(s) if len(s) == 1 and not 0xE000 <= ord(s) <= 0xF8FF else None


def in_ranges(cp: int, ranges: tuple[tuple[int, int], ...]) -> bool:
    return any(lo <= cp <= hi for lo, hi in ranges)


def full_em(spec: TextFont) -> frozenset[int]:
    """The code points the type sets in a full em, centred: what GB 2312 encodes in two bytes (its symbols, pinyin,
    Greek and Cyrillic: a Chinese font draws them a full em wide) or the Hangul blocks."""
    if spec.full_em == 'gb2312':
        return frozenset(repertoire('gb2312') - set(range(0x20, 0x7F)))
    if spec.full_em == 'hangul':
        return frozenset(c for lo, hi in HANGUL for c in range(lo, hi + 1))
    return frozenset()


@cache
def repertoire(codec: str) -> frozenset[int]:
    """The code points a legacy double-byte code page encodes (its single bytes and every lead/trail pair)."""
    out = set(range(0x20, 0x7F))
    for a in range(0x80, 0x100):
        try:
            out.update(ord(ch) for ch in bytes([a]).decode(codec))
        except UnicodeDecodeError:
            pass
        for b in range(0x40, 0x100):
            try:
                out.update(ord(ch) for ch in bytes([a, b]).decode(codec))
            except UnicodeDecodeError:
                pass
    return frozenset(out)


def plan(spec: TextFont, latin: dict[int, str], cjk: dict[int, str] | None) -> dict[int, tuple[str, str]]:
    """A merged font: code point -> (source, glyph name). Latin, Greek and Cyrillic from Noto Sans, the rest from the
    CJK font (keep_subset's rule), then Noto Sans for every symbol the CJK font lacks (all of Noto Sans for a font
    without a CJK part)."""
    keep_cjk = keep_subset(spec, cjk) if cjk else set()
    out: dict[int, tuple[str, str]] = {}
    for cp, name in latin.items():
        if in_ranges(cp, LGC_RANGES):
            out[cp] = ('latin', name)
    for cp in sorted(keep_cjk):
        if cp not in out:
            out[cp] = ('cjk', cjk[cp])
    for cp, name in latin.items():
        out.setdefault(cp, ('latin', name))
    return out


def keep_subset(spec: TextFont, cjk: dict[int, str]) -> set[int]:
    """A subset font's code points: all the CJK font has, or its ideographs and syllables within the code page and
    everything else it has."""
    if not spec.charset:
        return set(cjk)
    rep = repertoire(spec.charset)
    return {c for c in cjk if c in rep or not in_ranges(c, BIG_BLOCKS)}


def _draw(glyphset, name: str, cubic: bool):
    """A source glyph as a TrueType glyph: components resolved, cubic curves converted (max error 1 unit) and CFF's
    counter-clockwise outer contours turned clockwise."""
    rec = DecomposingRecordingPen(glyphset)
    glyphset[name].draw(rec)
    pen = TTGlyphPen(None)
    rec.replay(Cu2QuPen(pen, max_err=1.0, reverse_direction=cubic))
    return pen.glyph()


def _bounds(glyphset, name: str):
    """The glyph's ink bounds (a lone move, cff_glyphs' shift in front of a subroutine, is not ink)."""
    pen = BoundsPen(glyphset, ignoreSinglePoints=True)
    glyphset[name].draw(pen)
    return pen.bounds


class Latin:
    """The type's Noto Sans scaled to the console's cap and x height (one factor for both axes, so the letters keep
    their shapes and side bearings), and the cell each scaled glyph takes: its own advance, or the console's width for
    the classes the console sets alike (the digits, the space, the full-em characters and, but in type 3, the symbols
    of SYMBOL_BLOCKS), centred in it. Noto Sans' symbol fonts, drawn to match it, are scaled the same way."""

    def __init__(self, spec: TextFont, sources: Path):
        self.spec, self.font = spec, TTFont(sources / spec.latin)
        self.glyphs, self.cmap = self.font.getGlyphSet(), self.font.getBestCmap()
        self.cap, self.x = (_bounds(self.glyphs, self.cmap[c])[3] for c in (0x48, 0x78))
        self.scale = sum(spec.heights) / (self.cap + self.x)
        self.full = full_em(spec)

    def cell(self, cp: int, name: str, font: TTFont | None = None) -> tuple[float, int]:
        """(shift right, advance) of the code point's glyph (of this Noto Sans or the given font) once scaled."""
        advance = (self.font if font is None else font)['hmtx'][name][0] * self.scale
        if 0x30 <= cp <= 0x39:
            target = self.spec.digit
        elif cp in SPACES:
            target = self.spec.space
        elif cp in self.full or (self.spec.symbols_em and in_ranges(cp, SYMBOL_BLOCKS)):
            target = UPM
        else:
            return 0.0, round(advance)
        return (target - advance) / 2, target

    def fit(self, glyphs, name: str, dx: float) -> tuple[float, float, float]:
        """(factor, shift right, shift up) bringing the scaled glyph inside the console's box (the type's Windows
        ascent and descent: every glyph of the console's fonts lies inside it, measured): a glyph taller than the box
        made smaller about its middle, then moved down or up into it; (1, dx, 0) for one already inside."""
        b = _bounds(glyphs, name)
        if not b:
            return 1.0, dx, 0.0
        top, bottom = b[3] * self.scale, b[1] * self.scale
        up, down = self.spec.win
        k = min(1.0, (up + down) / (top - bottom)) if top > bottom else 1.0
        dy = min(0.0, up - k * top)
        dy = max(dy, -down - k * bottom)
        centre = (b[0] + b[2]) / 2 * self.scale + dx
        return k, k * dx + (1 - k) * centre, dy

    def drawing(self, name: str, dx: float, glyphs=None, fit: bool = False):
        """A function drawing the glyph (of this Noto Sans or the given glyph set) scaled and shifted right by dx into
        a pen (TrueType contours); with fit, brought inside the console's box (Latin.fit)."""
        glyphs = self.glyphs if glyphs is None else glyphs
        k, x, y = self.fit(glyphs, name, dx) if fit else (1.0, dx, 0.0)

        def draw(pen):
            rec = DecomposingRecordingPen(glyphs)
            glyphs[name].draw(rec)
            rec.replay(TransformPen(pen, (self.scale * k, 0, 0, self.scale * k, x, y)))
        return draw

    def glyph(self, name: str, dx: float, glyphs=None, fit: bool = False):
        pen = TTGlyphPen(None)
        self.drawing(name, dx, glyphs, fit)(pen)
        return pen.glyph()

    def heights(self) -> tuple[int, int]:
        """The scaled cap and x height, for OS/2."""
        return round(self.cap * self.scale), round(self.x * self.scale)


class Sources:
    """The pinned fonts a type draws from, opened when first needed. An added character comes from the first that has
    it: the type's Noto Sans, the Noto Sans CJK fonts (its region first), Noto Sans Math, Symbols, Symbols 2."""

    def __init__(self, spec: TextFont, folder: Path, latin: Latin):
        self.folder, self.latin = folder, latin
        self.order = [spec.latin] + [CJK[r] for r in spec.regions] + list(SYMBOL_FONTS)
        self.fonts: dict[str, TTFont] = {}
        self.sets: dict[str, object] = {}
        self.info: dict[str, tuple[str, str]] = {}   # file -> (copyright notice, family), read when opened
        self.used: list[str] = []
        self._open(spec.latin, latin.font)

    def _open(self, file: str, font: TTFont) -> None:
        self.fonts[file] = font
        self.info[file] = (font['name'].getDebugName(0) or '', font['name'].getDebugName(1) or file)

    def font(self, file: str) -> TTFont:
        if file not in self.fonts:
            self._open(file, TTFont(self.folder / file))
        return self.fonts[file]

    def glyphs(self, file: str):
        if file not in self.sets:
            self.sets[file] = self.font(file).getGlyphSet()
        return self.sets[file]

    def find(self, cp: int) -> tuple[str, str] | None:
        """(file, glyph name) of the first source that has the code point."""
        for file in self.order:
            name = self.font(file).getBestCmap().get(cp)
            if name:
                return file, name
        return None

    @staticmethod
    def scaled(file: str) -> bool:
        """Noto Sans and its symbol fonts are scaled with the Latin letters; the CJK fonts keep their size."""
        return file not in CJK.values()

    def use(self, file: str) -> None:
        if file not in self.used:
            self.used.append(file)

    def notices(self) -> tuple[str, str]:
        """(the copyright notices, the families) of the fonts used, for the name table."""
        notices = dict.fromkeys(self.info[f][0] for f in self.used if self.info[f][0])
        families = dict.fromkeys(self.info[f][1] for f in self.used)
        return ' '.join(notices), ', '.join(families)


def _names(spec: TextFont, copyright_: str, description: str) -> dict:
    ps = spec.family.replace(' ', '') + '-Regular'
    return {'copyright': copyright_, 'familyName': spec.family, 'styleName': 'Regular',
            'uniqueFontIdentifier': f'mtf-recomp-v2;{ps}', 'fullName': spec.family, 'psName': ps,
            'version': 'Version 1.000', 'description': description, 'licenseDescription': OFL_LICENCE,
            'licenseInfoURL': OFL_URL}


def reach(font: TTFont, cps) -> tuple[float, float]:
    """How far above and below the baseline (font units) the glyphs of the given code points reach."""
    gs, cmap = font.getGlyphSet(), font.getBestCmap()
    top = bottom = 0.0
    for name in {cmap[c] for c in cps if c in cmap}:
        b = _bounds(gs, name)
        if b:
            top, bottom = max(top, b[3]), max(bottom, -b[1])
    return top, bottom


def _vertical(font: TTFont, spec: TextFont, heights: tuple[int, int]) -> None:
    """The console's vertical metrics; the Windows ascent and descent raised where a glyph of the type's code page
    reaches further (a glyph beyond the code page may reach past them, as none like it is in the console's font)."""
    font['hhea'].ascent, font['hhea'].descent, font['hhea'].lineGap = ASCENT, DESCENT, spec.line_gap
    os2 = font['OS/2']
    os2.sTypoAscender, os2.sTypoDescender, os2.sTypoLineGap = ASCENT, DESCENT, TYPO_GAP
    top, bottom = reach(font, repertoire(spec.core))
    os2.usWinAscent, os2.usWinDescent = max(spec.win[0], math.ceil(top)), max(spec.win[1], math.ceil(bottom))
    os2.sCapHeight, os2.sxHeight = heights
    os2.fsType, os2.achVendID = 0, 'NONE'


def build_merged(spec: TextFont, sources: Path, out: Path) -> tuple[Path, Sources, list[int]]:
    latin = Latin(spec, sources)
    found = Sources(spec, sources, latin)
    cjk_font = found.font(spec.cjk) if spec.cjk else None
    file_of = {'latin': spec.latin, 'cjk': spec.cjk}
    chosen = {cp: (file_of[src], name)
              for cp, (src, name) in plan(spec, latin.cmap, cjk_font.getBestCmap() if cjk_font else None).items()}
    cov = coverage(spec.type)
    added = sorted(cov.add.union(cov.alias.values()) - set(chosen))   # drawn inside the console's box (Latin.fit)
    missing = []
    for cp in added:
        hit = chosen.get(canonical(cp)) or found.find(cp)
        if hit:
            chosen[cp] = hit
        else:
            missing.append(cp)
    chosen.update({p: chosen[c] for p, c in cov.alias.items() if p not in chosen and c in chosen})
    added = set(added) | set(cov.alias)
    order = ['.notdef']
    glyphs = {'.notdef': _draw(latin.glyphs, '.notdef', False)}
    advances = {'.notdef': latin.font['hmtx']['.notdef'][0]}
    named: dict[tuple, str] = {}
    cmap: dict[int, str] = {}
    for cp in sorted(chosen):
        file, name = chosen[cp]
        src = found.font(file)
        cell = latin.cell(cp, name, src) if found.scaled(file) else None
        key = (file, name, cell, cp in added)
        if key not in named:
            new = f'g{len(order)}'
            named[key] = new
            order.append(new)
            found.use(file)
            if cell:
                glyphs[new] = latin.glyph(name, cell[0], found.glyphs(file), fit=cp in added)
                advances[new] = cell[1]
            else:
                glyphs[new], advances[new] = _draw(found.glyphs(file), name, True), src['hmtx'][name][0]
        cmap[cp] = named[key]
    if cov.controls - set(cmap):
        order.append('control')
        glyphs['control'], advances['control'] = TTGlyphPen(None).glyph(), spec.space
        cmap.update({c: 'control' for c in cov.controls if c not in cmap})
    fb = FontBuilder(UPM, isTTF=True)
    fb.setupGlyphOrder(order)
    fb.setupCharacterMap(cmap)
    fb.setupGlyf(glyphs)
    glyf = fb.font['glyf']
    fb.setupHorizontalMetrics({g: (advances[g], getattr(glyf[g], 'xMin', 0)) for g in order})
    fb.setupHorizontalHeader(ascent=ASCENT, descent=DESCENT, lineGap=spec.line_gap)
    notices, families = found.notices()
    fb.setupNameTable(_names(spec, notices, f'Modified Version (OFL-1.1) of {families}: subset, merged, scaled and '
                                            'converted to TrueType by mtf-recomp-v2 tools/fonts'), mac=False)
    src_os2 = (cjk_font or latin.font)['OS/2']
    fb.setupOS2(usWeightClass=400, fsSelection=0x40, ulCodePageRange1=src_os2.ulCodePageRange1,
                ulCodePageRange2=src_os2.ulCodePageRange2)
    fb.setupPost(keepGlyphNames=False)
    _vertical(fb.font, spec, latin.heights())
    fb.font['OS/2'].recalcUnicodeRanges(fb.font)
    path = out / spec.file
    fb.save(str(path))
    return path, found, missing


def build_subset(spec: TextFont, sources: Path, out: Path) -> tuple[Path, Sources, list[int]]:
    latin = Latin(spec, sources)
    found = Sources(spec, sources, latin)
    font = found.font(spec.cjk)
    found.use(spec.cjk)
    cov = coverage(spec.type)
    wanted = cov.add.union(cov.alias.values())
    region = font.getBestCmap()
    opts = subset.Options()
    opts.layout_features = ['vert', 'vrt2']   # the vertical forms, as the console's fonts carry (their GSUB)
    opts.name_IDs = []
    opts.notdef_outline = True
    opts.glyph_names = False
    opts.hinting = False
    s = subset.Subsetter(opts)
    s.populate(unicodes=sorted(keep_subset(spec, region) | (wanted & set(region))))
    s.subset(font)
    if redraw_letters(font, latin)['drawn']:
        found.use(spec.latin)
    missing = add_characters(font, spec, latin, found, wanted, cov)
    notices, families = found.notices()
    names = _names(spec, notices, f'Modified Version (OFL-1.1) of {families}: subset, letters redrawn, spaced and '
                                  'added by mtf-recomp-v2 tools/fonts')
    font['name'].names = []
    ids = {'copyright': 0, 'familyName': 1, 'styleName': 2, 'uniqueFontIdentifier': 3, 'fullName': 4, 'version': 5,
           'psName': 6, 'description': 10, 'licenseDescription': 13, 'licenseInfoURL': 14}
    for key, nid in ids.items():
        font['name'].setName(names[key], nid, 3, 1, 0x409)
    cff = font['CFF '].cff
    cff.fontNames = [names['psName']]
    top = cff.topDictIndex[0]
    top.FullName, top.FamilyName = spec.family, spec.family
    for i, fd in enumerate(getattr(top, 'FDArray', None) or []):
        fd.FontName = f"{names['psName']}-{i}"
    _vertical(font, spec, latin.heights())
    path = out / spec.file
    font.save(str(path))
    return path, found, missing


def add_characters(font: TTFont, spec: TextFont, latin: Latin, found: Sources, wanted: frozenset[int],
                   cov: Coverage) -> list[int]:
    """A subset's additions: each wanted character it lacks, drawn from the first source that has it (a CJK
    compatibility ideograph points at its canonical ideograph's glyph when the font has it); the C0 controls at an
    empty glyph a space wide; the aliases at their characters' glyphs. Returns the characters no source has."""
    glyphs = CffGlyphs(font)
    cmap = font.getBestCmap()
    letter, ideograph = cmap[0x41], cmap.get(0x4E00, cmap[0x41])   # the font descriptors new glyphs take
    new: dict[int, str] = {}
    missing = []
    for cp in sorted(wanted - set(cmap)):
        if canonical(cp) in cmap:
            new[cp] = cmap[canonical(cp)]
            continue
        hit = found.find(cp)
        if hit is None:
            missing.append(cp)
            continue
        file, name = hit
        src = found.font(file)
        found.use(file)
        if found.scaled(file):
            dx, advance = latin.cell(cp, name, src)
            new[cp] = glyphs.add(latin.drawing(name, dx, found.glyphs(file), fit=True), advance, letter)
        else:
            new[cp] = glyphs.add(found.glyphs(file)[name].draw, src['hmtx'][name][0], ideograph, reverse=False)
    if cov.controls - set(cmap):
        empty = glyphs.add(lambda pen: None, spec.space, cmap[0x20])
        new.update({c: empty for c in cov.controls if c not in cmap})
    known = {**cmap, **new}
    new.update({p: known[c] for p, c in cov.alias.items() if p not in known and c in known})
    glyphs.map(new)
    return missing


def redraw_letters(font: TTFont, latin: Latin) -> dict[str, int]:
    """A subset's letters as the merged fonts': each Latin, Greek or Cyrillic character the CJK font draws narrower
    than an em drawn anew from the type's Noto Sans in its cell; each full-em character it draws narrower moved to
    the middle of an em (its outline and subroutines kept). Returns how many of each."""
    glyphs = CffGlyphs(font)
    hmtx = font['hmtx']
    done: set[str] = set()
    counts = {'drawn': 0, 'centred': 0}
    for cp, name in sorted(font.getBestCmap().items()):
        width = hmtx[name][0]
        if name in done or width >= UPM:
            continue
        if in_ranges(cp, LGC_RANGES) and cp in latin.cmap:
            dx, advance = latin.cell(cp, latin.cmap[cp])
            glyphs.draw_new(name, latin.drawing(latin.cmap[cp], dx), advance)
            counts['drawn'] += 1
        elif cp in latin.full:
            glyphs.shift(name, round((UPM - width) / 2), UPM)
            counts['centred'] += 1
        else:
            continue
        done.add(name)
    return counts


def build(spec: TextFont, sources: Path, out: Path) -> dict:
    """Writes the type's font to out/<file>; returns its facts (glyphs, code points, size)."""
    out.mkdir(parents=True, exist_ok=True)
    path, found, missing = (build_merged if spec.way == 'merged' else build_subset)(spec, sources, out)
    made = TTFont(path, lazy=True)
    return {'type': spec.type, 'file': spec.file, 'family': spec.family, 'way': spec.way,
            'glyphs': made['maxp'].numGlyphs, 'code_points': len(made.getBestCmap()), 'bytes': path.stat().st_size,
            'sources': found.used, 'not_found': ' '.join(f'{c:04X}' for c in missing)}
