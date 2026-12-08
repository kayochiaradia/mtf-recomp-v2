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
Vertical metrics are set to the console's proportions (docs/dev/reference/fonts.md#metrics); names are our own (Noto
is a trademark; the OFL names no Reserved Font Name for these fonts, renaming is still the clean way for a Modified
Version); no hinting (the engine renders the unhinted CFF fonts of the game itself, measured).

Used by build_fonts.py (`uv run python tools/fonts/build_fonts.py`).
"""

from __future__ import annotations

from dataclasses import dataclass
from pathlib import Path

from fontTools import subset
from fontTools.fontBuilder import FontBuilder
from fontTools.pens.cu2quPen import Cu2QuPen
from fontTools.pens.recordingPen import DecomposingRecordingPen
from fontTools.pens.ttGlyphPen import TTGlyphPen
from fontTools.ttLib import TTFont

# doc: docs/dev/reference/fonts.md#metrics
# The console's built-in fonts put the ascent at 901 and the descent at 123 of 1024 units (types 0, 1, 2, 4 and 5;
# type 3 is 880 and 120 of 1000, the same proportions), the typographic line gap at half an em, and the Windows
# ascent and descent at 1158 and 378 of 1024. The same proportions on our 1000-unit em:
ASCENT, DESCENT, TYPO_GAP, WIN_ASCENT, WIN_DESCENT = 880, -120, 500, 1131, 369
UPM = 1000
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
    """One built-in font type of the set: its file, its own names, its sources and the code points it keeps."""
    type: int
    file: str
    family: str        # the name the font engine reports (unique per type: the game loads several into one engine)
    cjk: str | None    # the region's Noto Sans CJK file, or None
    way: str           # 'merged' (TrueType drawn from Noto Sans and the CJK font) or 'subset' (the CJK font, CFF kept)
    charset: str | None   # the legacy code page whose repertoire limits the CJK part (None: all the CJK font has)


# doc: docs/dev/reference/fonts.md#what-we-ship
TYPES = (
    TextFont(0, 'standard.ttf', 'MTFR Sans', 'NotoSansJP-Regular.otf', 'merged', 'cp932'),
    TextFont(1, 'chinese-simplified.otf', 'MTFR Sans SC', 'NotoSansSC-Regular.otf', 'subset', None),
    TextFont(2, 'chinese-simplified-ext.ttf', 'MTFR Sans SC Ext', None, 'merged', None),
    TextFont(3, 'chinese-traditional.otf', 'MTFR Sans TC', 'NotoSansTC-Regular.otf', 'subset', 'cp950'),
    TextFont(4, 'korean.otf', 'MTFR Sans KR', 'NotoSansKR-Regular.otf', 'subset', 'cp949'),
)
LATIN = 'NotoSans-Regular.ttf'


def in_ranges(cp: int, ranges: tuple[tuple[int, int], ...]) -> bool:
    return any(lo <= cp <= hi for lo, hi in ranges)


def repertoire(codec: str) -> set[int]:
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
    return out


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


def _names(spec: TextFont, copyright_: str, description: str) -> dict:
    ps = spec.family.replace(' ', '') + '-Regular'
    return {'copyright': copyright_, 'familyName': spec.family, 'styleName': 'Regular',
            'uniqueFontIdentifier': f'mtf-recomp-v2;{ps}', 'fullName': spec.family, 'psName': ps,
            'version': 'Version 1.000', 'description': description, 'licenseDescription': OFL_LICENCE,
            'licenseInfoURL': OFL_URL}


def _vertical(font: TTFont, ymax: int, ymin: int) -> None:
    font['hhea'].ascent, font['hhea'].descent, font['hhea'].lineGap = ASCENT, DESCENT, 0
    os2 = font['OS/2']
    os2.sTypoAscender, os2.sTypoDescender, os2.sTypoLineGap = ASCENT, DESCENT, TYPO_GAP
    os2.usWinAscent, os2.usWinDescent = max(WIN_ASCENT, ymax), max(WIN_DESCENT, -ymin)
    os2.fsType, os2.achVendID = 0, 'NONE'


def build_merged(spec: TextFont, sources: Path, out: Path) -> Path:
    latin_font = TTFont(sources / LATIN)
    latin_set = latin_font.getGlyphSet()
    cjk_font = TTFont(sources / spec.cjk) if spec.cjk else None
    cjk_set = cjk_font.getGlyphSet() if cjk_font else None
    chosen = plan(spec, latin_font.getBestCmap(), cjk_font.getBestCmap() if cjk_font else None)
    order = ['.notdef']
    glyphs = {'.notdef': _draw(latin_set, '.notdef', False)}
    advances = {'.notdef': latin_font['hmtx']['.notdef'][0]}
    named: dict[tuple[str, str], str] = {}
    cmap: dict[int, str] = {}
    for cp in sorted(chosen):
        src, name = chosen[cp]
        if (src, name) not in named:
            new = f'g{len(order)}'
            named[(src, name)] = new
            order.append(new)
            if src == 'latin':
                glyphs[new], advances[new] = _draw(latin_set, name, False), latin_font['hmtx'][name][0]
            else:
                glyphs[new], advances[new] = _draw(cjk_set, name, True), cjk_font['hmtx'][name][0]
        cmap[cp] = named[(src, name)]
    fb = FontBuilder(UPM, isTTF=True)
    fb.setupGlyphOrder(order)
    fb.setupCharacterMap(cmap)
    fb.setupGlyf(glyphs)
    glyf = fb.font['glyf']
    fb.setupHorizontalMetrics({g: (advances[g], getattr(glyf[g], 'xMin', 0)) for g in order})
    fb.setupHorizontalHeader(ascent=ASCENT, descent=DESCENT, lineGap=0)
    copyright_lines = [latin_font['name'].getDebugName(0)] + ([cjk_font['name'].getDebugName(0)] if cjk_font else [])
    fb.setupNameTable(_names(spec, ' '.join(c for c in copyright_lines if c),
                             'Modified Version (OFL-1.1) of Noto Sans' + (' and Noto Sans CJK' if cjk_font else '')
                             + ': subset, merged and converted to TrueType by mtf-recomp-v2 tools/fonts'), mac=False)
    src_os2 = (cjk_font or latin_font)['OS/2']
    fb.setupOS2(usWeightClass=400, sxHeight=src_os2.sxHeight, sCapHeight=src_os2.sCapHeight, fsSelection=0x40,
                ulCodePageRange1=src_os2.ulCodePageRange1, ulCodePageRange2=src_os2.ulCodePageRange2)
    fb.setupPost(keepGlyphNames=False)
    _vertical(fb.font, max(getattr(glyf[g], 'yMax', 0) for g in order),
              min(getattr(glyf[g], 'yMin', 0) for g in order))
    fb.font['OS/2'].recalcUnicodeRanges(fb.font)
    path = out / spec.file
    fb.save(str(path))
    return path


def build_subset(spec: TextFont, sources: Path, out: Path) -> Path:
    font = TTFont(sources / spec.cjk)
    copyright_ = font['name'].getDebugName(0)
    keep = keep_subset(spec, font.getBestCmap())
    opts = subset.Options()
    opts.layout_features = ['vert', 'vrt2']   # the vertical forms, as the console's fonts carry (their GSUB)
    opts.name_IDs = []
    opts.notdef_outline = True
    opts.glyph_names = False
    opts.hinting = False
    s = subset.Subsetter(opts)
    s.populate(unicodes=sorted(keep))
    s.subset(font)
    names = _names(spec, copyright_, 'Modified Version (OFL-1.1) of Noto Sans CJK: subset by mtf-recomp-v2 '
                                     'tools/fonts')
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
    src_os2 = TTFont(sources / spec.cjk, lazy=True)['OS/2']
    _vertical(font, src_os2.usWinAscent, -src_os2.usWinDescent)
    path = out / spec.file
    font.save(str(path))
    return path


def build(spec: TextFont, sources: Path, out: Path) -> dict:
    """Writes the type's font to out/<file>; returns its facts (glyphs, code points, size)."""
    out.mkdir(parents=True, exist_ok=True)
    path = (build_merged if spec.way == 'merged' else build_subset)(spec, sources, out)
    made = TTFont(path, lazy=True)
    return {'type': spec.type, 'file': spec.file, 'family': spec.family, 'way': spec.way,
            'glyphs': made['maxp'].numGlyphs, 'code_points': len(made.getBestCmap()), 'bytes': path.stat().st_size,
            'sources': [LATIN] * (spec.way == 'merged') + ([spec.cjk] if spec.cjk else [])}
