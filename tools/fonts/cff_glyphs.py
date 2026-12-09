"""Edits the glyphs of a CFF OpenType font (Noto Sans CJK's are CID-keyed) in place: draws a glyph anew, moves one
sideways, adds one, and points code points at glyphs, keeping the subroutines of every glyph it does not draw anew.

Why: the Chinese and Korean fonts of the set keep Noto Sans CJK's CFF outlines (half the size of TrueType: the six fonts
must fit the console's shared memory, decision 0011). Bringing them to the console's proportions
(docs/dev/reference/fonts.md#metrics) draws their Latin part anew from Noto Sans, centres their Hangul in a full em and
adds what they lack; recompiling the whole font without its subroutines would not fit, so only the glyphs drawn anew
are written without them.

How: a glyph drawn anew is a Type 2 charstring written by fontTools' T2CharStringPen (contours turned
counter-clockwise, PostScript's direction; no subroutine calls). A glyph moved sideways keeps its program with dx added
to its first move: every later move of a Type 2 charstring is relative, so the whole outline follows; when that first
move is inside a subroutine (shared, not changed), a move of dx goes in front of it. Its old explicit width is dropped
and the new one written in front. Stem hints must come before the first move, so a glyph with hints is refused (the
set's fonts are subset without hints). An added glyph takes the lowest free CID and the font descriptor of a glyph named
by the caller. The horizontal metrics, and the vertical ones when the font has them, are kept in step. Used by
text_fonts.py.
"""

from __future__ import annotations

from fontTools.misc.psCharStrings import T2CharString, T2WidthExtractor
from fontTools.pens.boundsPen import BoundsPen
from fontTools.pens.reverseContourPen import ReverseContourPen
from fontTools.pens.t2CharStringPen import T2CharStringPen
from fontTools.ttLib import TTFont

VERTICAL_ORIGIN = 880   # where a glyph's top is measured from in vertical writing, for a font without a VORG table
HINTS = frozenset(('hstem', 'vstem', 'hstemhm', 'vstemhm', 'hintmask', 'cntrmask'))


class CffEditError(ValueError):
    pass


class _WidthOf(T2WidthExtractor):
    """The width extractor, also saying whether the width was written in the program (its first number)."""

    explicit = False

    def popallWidth(self, evenOdd=0):
        if not self.gotWidth and evenOdd ^ (len(self.operandStack) % 2):
            self.explicit = True
        return super().popallWidth(evenOdd)


def _moved(program: list, dx: int) -> list:
    """A charstring program (without its width) whose outline is dx further right: the first move takes dx when it
    is in the program itself; when it is inside a subroutine, a move of dx goes first (a lone point, which renderers
    and ink bounds ignore); a glyph without an outline is left as it is."""
    at = next((i for i, t in enumerate(program) if isinstance(t, str)), None)
    op = program[at] if at is not None else 'endchar'
    if op == 'rmoveto':
        program[at - 2] += dx
    elif op == 'hmoveto':
        program[at - 1] += dx
    elif op == 'vmoveto':
        program[at - 1:at + 1] = [dx, program[at - 1], 'rmoveto']
    elif op != 'endchar':
        program[:0] = [dx, 0, 'rmoveto']
    return program


class CffGlyphs:
    """The glyphs of one CFF font (CID-keyed, as Noto Sans CJK, or not), edited in place (the caller saves the font)."""

    def __init__(self, font: TTFont):
        if 'CFF ' not in font:
            raise CffEditError('not a CFF font')
        self.font = font
        self.top = font['CFF '].cff.topDictIndex[0]
        self.cid = hasattr(self.top, 'FDSelect')
        self.charstrings = self.top.CharStrings
        self.order = font.getGlyphOrder()
        self.gid = {name: i for i, name in enumerate(self.order)}
        taken = {int(n[3:]) for n in self.order if n.startswith('cid') and n[3:].isdigit()}
        # a CID is 16 bits and Noto Sans CJK's reach 65534: new glyphs take the free ones, the lowest first
        self.free_cids = (c for c in range(1, 0x10000) if c not in taken)

    def private(self, name: str):
        if self.cid:
            return self.top.FDArray[self.top.FDSelect[self.gid[name]]].Private
        return self.top.Private

    def _width_arg(self, private, width: int) -> list[int]:
        return [] if width == private.defaultWidthX else [width - private.nominalWidthX]

    def draw_new(self, name: str, draw, width: int, reverse: bool = True) -> None:
        """Replaces the glyph's outline with what `draw(pen)` draws in font units: TrueType's clockwise contours,
        turned, or with reverse=False a PostScript outline (another CFF font's glyph) as it is."""
        private = self.private(name)
        pen = T2CharStringPen(None, None)
        draw(ReverseContourPen(pen) if reverse else pen)
        cs = pen.getCharString(private=private, globalSubrs=self.charstrings.globalSubrs)
        cs.program[:0] = self._width_arg(private, width)
        self.charstrings[name] = cs
        self._metrics(name, width)

    def shift(self, name: str, dx: int, width: int) -> None:
        """Moves the glyph's outline right by dx, keeping its program and subroutines, and gives it a new width."""
        old = self.charstrings[name]
        old.decompile()
        if HINTS & {t for t in old.program if isinstance(t, str)}:
            raise CffEditError(f'{name} has stem hints: a move cannot go before them')
        private = old.private
        ext = _WidthOf(getattr(private, 'Subrs', []), old.globalSubrs, private.nominalWidthX, private.defaultWidthX)
        ext.execute(old)
        program = _moved(list(old.program[1:] if ext.explicit else old.program), dx)
        program[:0] = self._width_arg(private, width)
        self.charstrings[name] = T2CharString(program=program, private=private, globalSubrs=old.globalSubrs)
        self.font['hmtx'][name] = (width, self.font['hmtx'][name][1] + dx)   # the vertical metrics do not change

    def add(self, draw, width: int, like: str, reverse: bool = True) -> str:
        """A new glyph drawn by `draw(pen)` (as draw_new), in the font descriptor of glyph `like`; returns its name."""
        cid = next(self.free_cids, None)
        if cid is None:
            raise CffEditError('no free CID left')
        name = f'cid{cid:05d}'
        index = self.charstrings.charStringsIndex
        self.charstrings.charStrings[name] = len(index)
        index.append(T2CharString(program=['endchar'], private=self.private(like),
                                  globalSubrs=self.charstrings.globalSubrs))
        if self.cid:
            self.top.FDSelect.append(self.top.FDSelect[self.gid[like]])
        self.gid[name] = len(self.order)
        self.order.append(name)
        if self.top.charset is not self.order:   # fontTools' glyph order of a CFF font is often its charset list
            self.top.charset.append(name)
        self.font.setGlyphOrder(self.order)
        self.draw_new(name, draw, width, reverse)
        return name

    def bounds(self, name: str):
        pen = BoundsPen(None, ignoreSinglePoints=True)
        self.charstrings[name].draw(pen)
        return pen.bounds

    def _metrics(self, name: str, width: int) -> None:
        b = self.bounds(name)
        self.font['hmtx'][name] = (width, round(b[0]) if b else 0)
        if 'vmtx' in self.font:
            vorg = self.font.get('VORG')
            origin = vorg.VOriginRecords.get(name, vorg.defaultVertOriginY) if vorg else VERTICAL_ORIGIN
            height = self.font['vmtx'].metrics.get(name, (1000, 0))[0]
            self.font['vmtx'][name] = (height, origin - round(b[3]) if b else 0)

    def map(self, cps: dict[int, str]) -> None:
        """Points code points at glyphs in every Unicode subtable of the character map."""
        for table in self.font['cmap'].tables:
            if not table.isUnicode() or table.format == 14:
                continue
            for cp, name in cps.items():
                if cp <= 0xFFFF or table.format in (12, 13):
                    table.cmap[cp] = name
