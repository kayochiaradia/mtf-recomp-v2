"""Builds the project's own font set into build/fonts: one font per built-in font type of the console (the game reads
them through nn::pl, runtime/sdk/services/pl_fonts.c), the button glyph map and the licence texts.

Why: the console's built-in fonts come from its firmware; the project ships its own instead (decision 0011): the text
fonts made from pinned Noto fonts (SIL OFL 1.1, fetched and hash-checked by tools/build/deps.py) and the button-icon
font drawn from tools/fonts/buttons.toml. Nothing of the console's is read.

How: fetch the pins (once, into build/deps/dl), build the five text fonts in parallel (text_fonts.py) and the button
font with its map (button_font.py), copy the licences, check the six fit the console's shared memory, write a stamp.
A build is kept while its stamp (the pins, these scripts, buttons.toml, fontTools and skia-pathops) is unchanged.

Output (build/fonts, copied beside the executable as fonts/ by an installer: docs/dev/reference/fonts.md#install):
  standard.ttf, chinese-simplified.otf, chinese-simplified-ext.ttf, chinese-traditional.otf, korean.otf, buttons.ttf,
  buttons.map, ui-ellipsis.ttf, menu-regular.ttf, menu-bold.ttf, menu-display.ttf, OFL-Noto-Sans.txt,
  OFL-Noto-Sans-CJK.txt, OFL-Noto-Sans-Symbols.txt, OFL-MTFR-Buttons.txt, OFL-Atkinson-Hyperlegible-Next.txt,
  OFL-Encode-Sans.txt, stamp.json
doc: docs/dev/reference/fonts.md#rebuild

Usage: uv run python tools/fonts/build_fonts.py [--out DIR] [--jobs N] [--force]
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import shutil
import sys
import time
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(ROOT / 'tools' / 'build'))
import button_font  # noqa: E402
import deps  # noqa: E402
import text_fonts  # noqa: E402

# the console's built-in fonts' shared memory: 0x1100000 bytes hold the six (each behind an 8-byte header)
SHARED_MEMORY = 0x1100000
HEADER = 8
LICENCES = {'Noto Sans OFL.txt': 'OFL-Noto-Sans.txt', 'Noto Sans CJK LICENSE': 'OFL-Noto-Sans-CJK.txt',
            'Atkinson Hyperlegible Next OFL.txt': 'OFL-Atkinson-Hyperlegible-Next.txt',
            'Encode Sans OFL.txt': 'OFL-Encode-Sans.txt'}
# The settings menu's faces: its regular and bold as their project ships them, byte for byte; the face of the name in
# its banner is made here (menu_display).
MENU_FACES = {'AtkinsonHyperlegibleNext-Regular.ttf': 'menu-regular.ttf',
              'AtkinsonHyperlegibleNext-Bold.ttf': 'menu-bold.ttf'}
MENU_DISPLAY = 'menu-display.ttf'
# Noto Sans Math, Symbols and Symbols 2: the OFL text (the same as Noto Sans') under their own copyright notices
SYMBOLS_LICENCE = 'OFL-Noto-Sans-Symbols.txt'
SCRIPTS = ('build_fonts.py', 'text_fonts.py', 'cff_glyphs.py', 'coverage.toml', 'button_font.py', 'buttons.toml')
BUTTONS_COPYRIGHT = ('Copyright 2026 the mtf-recomp-v2 contributors (MTFR Buttons: the drawings).\n'
                     'Copyright 2022 The Noto Project Authors (https://github.com/notofonts/latin-greek-cyrillic) '
                     '(the letters, from Noto Sans Regular).\n')


class FontsError(RuntimeError):
    pass


def sources() -> dict[str, Path]:
    """The pinned files, fetched and checked: pin name -> file."""
    return {pin.name: deps.download(pin) for pin in deps.FONT_PINS}


def stamp_of(src: dict[str, Path]) -> str:
    import fontTools
    import pathops
    h = hashlib.sha256()
    for pin in deps.FONT_PINS:
        h.update(pin.sha256.encode())
    for name in SCRIPTS:
        h.update((HERE / name).read_bytes())
    h.update(f'fontTools {fontTools.version} skia-pathops {pathops.__version__}'.encode())
    return h.hexdigest()


def files() -> list[str]:
    return [t.file for t in text_fonts.TYPES] + [button_font.FILE, button_font.MAP] + list(LICENCES.values()) + \
        [SYMBOLS_LICENCE, 'OFL-MTFR-Buttons.txt', 'ui-ellipsis.ttf'] + list(MENU_FACES.values()) + [MENU_DISPLAY]


# doc: docs/dev/reference/fonts.md#ui-ellipsis
def ui_ellipsis(source: Path, output: Path) -> None:
    """egui selects whole faces. Offer just the baseline ellipsis before the standard face for Western text."""
    from fontTools import subset
    from fontTools.ttLib import TTFont
    with TTFont(source) as font:
        options = subset.Options()
        options.name_IDs = ['*']  # retain the font's attribution and licence
        keep = subset.Subsetter(options=options)
        keep.populate(unicodes=[0x2026])
        keep.subset(font)
        # a Modified Version keeps the licence and notices (name IDs 0, 13, 14) and takes a name of its own, as every
        # font of the set does (the Noto fonts reserve no name; renaming is the clean way)
        for nid, value in {1: 'MTFR Sans Ellipsis', 3: 'mtf-recomp-v2;MTFRSansEllipsis-Regular',
                           4: 'MTFR Sans Ellipsis', 6: 'MTFRSansEllipsis-Regular'}.items():
            font['name'].setName(value, nid, 3, 1, 0x409)
        font.save(output)


# doc: docs/dev/reference/fonts.md#the-menus-faces
def menu_display(source: Path, output: Path) -> None:
    """The face of the program's name in the menu's banner: the variable Encode Sans at weight 900 and width 95, cut
    to ASCII. The licence reserves the name "Encode Sans", so this Modified Version takes another; its notices stay."""
    from fontTools import subset
    from fontTools.ttLib import TTFont
    from fontTools.varLib import instancer
    with TTFont(source) as variable:
        font = instancer.instantiateVariableFont(variable, {'wght': 900, 'wdth': 95},
                                                 overlap=instancer.OverlapMode.REMOVE)
        options = subset.Options()
        options.name_IDs = [0, 1, 2, 3, 4, 5, 6, 13, 14]
        keep = subset.Subsetter(options=options)
        keep.populate(unicodes=range(0x20, 0x7F))
        keep.subset(font)
        for nid, value in {1: 'MTFR Display', 2: 'Regular', 3: 'mtf-recomp-v2;MTFRDisplay-Black',
                           4: 'MTFR Display', 6: 'MTFRDisplay-Black'}.items():
            font['name'].setName(value, nid, 3, 1, 0x409)
        font.save(output)


def symbols_notice(src: dict[str, Path]) -> str:
    """The copyright notices of Noto Sans Math, Symbols and Symbols 2, as their fonts give them, one per line."""
    from fontTools.ttLib import TTFont
    lines = []
    for file in text_fonts.SYMBOL_FONTS:
        notice = TTFont(src[file], lazy=True)['name'].getDebugName(0)
        lines.append(f'{notice} ({file.removesuffix(".ttf")})')
    return '\n'.join(lines) + '\n'


def shared_memory_bytes(sizes: list[int]) -> int:
    """The shared memory the runtime lays the fonts out in: each font behind its header, 4-byte aligned, rounded up
    to a page (runtime/sdk/services/pl_fonts.c)."""
    at = 0
    for n in sizes:
        at += HEADER + (n + 3) // 4 * 4
    return (at + 0xFFF) // 0x1000 * 0x1000


def _text(args: tuple[int, str, str]) -> dict:
    t, src, out = args
    t0 = time.monotonic()
    facts = text_fonts.build(text_fonts.TYPES[t], Path(src), Path(out))
    facts['seconds'] = round(time.monotonic() - t0, 1)
    return facts


def build(out: Path, jobs: int, force: bool = False) -> dict:
    src = sources()
    stamp = stamp_of(src)
    stamp_file = out / 'stamp.json'
    if not force and stamp_file.is_file() and all((out / f).is_file() for f in files()):
        old = json.loads(stamp_file.read_text(encoding='utf-8'))
        if old.get('stamp') == stamp:
            print(f'fonts: up to date ({out})')
            return old
    tmp = out.with_name(out.name + '.tmp')
    if tmp.exists():
        shutil.rmtree(tmp)
    tmp.mkdir(parents=True)
    dl = src[text_fonts.LATIN].parent
    t0 = time.monotonic()
    with ProcessPoolExecutor(max_workers=max(1, jobs)) as pool:
        # the largest first, so the parallel build ends sooner
        order = sorted(range(len(text_fonts.TYPES)), key=lambda t: text_fonts.TYPES[t].way != 'subset')
        facts = list(pool.map(_text, [(t, str(dl), str(tmp)) for t in order]))
        facts.sort(key=lambda f: f['type'])
        facts.append(button_font.build(src[button_font.LETTERS], tmp))
    ui_ellipsis(tmp / text_fonts.TYPES[2].file, tmp / 'ui-ellipsis.ttf')
    menu_display(src['EncodeSans-variable.ttf'], tmp / MENU_DISPLAY)
    for pin_name, name in (LICENCES | MENU_FACES).items():
        shutil.copyfile(src[pin_name], tmp / name)
    ofl = src['Noto Sans OFL.txt'].read_text(encoding='utf-8')
    body = ofl[ofl.index('This Font Software'):]
    (tmp / 'OFL-MTFR-Buttons.txt').write_text(BUTTONS_COPYRIGHT + '\n' + body, encoding='utf-8', newline='\n')
    (tmp / SYMBOLS_LICENCE).write_text(symbols_notice(src) + '\n' + body, encoding='utf-8', newline='\n')
    sizes = [f['bytes'] for f in facts]
    shm = shared_memory_bytes(sizes)
    if shm > SHARED_MEMORY:
        raise FontsError(f'the six fonts need {shm:#x} bytes of shared memory, more than the console\'s '
                         f'{SHARED_MEMORY:#x}: the set must shrink (docs/dev/reference/fonts.md#what-we-ship)')
    for f in facts:
        f['sha256'] = hashlib.sha256((tmp / f['file']).read_bytes()).hexdigest()
    result = {'stamp': stamp, 'fonts': facts, 'shared_memory': shm, 'seconds': round(time.monotonic() - t0, 1)}
    (tmp / 'stamp.json').write_text(json.dumps(result, indent=1) + '\n', encoding='utf-8')
    if out.exists():
        shutil.rmtree(out)
    tmp.replace(out)
    return result


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--out', type=Path, default=ROOT / 'build' / 'fonts')
    ap.add_argument('--jobs', type=int, default=min(4, os.cpu_count() or 1))
    ap.add_argument('--force', action='store_true')
    a = ap.parse_args(argv)
    try:
        r = build(a.out, a.jobs, a.force)
    except (FontsError, deps.DepsError) as e:
        print(f'fonts: {e}', file=sys.stderr)
        return 1
    for f in r['fonts']:
        print(f"fonts: type {f['type']} {f['file']}: {f['glyphs']} glyphs, {f['code_points']} code points, "
              f"{f['bytes']} bytes")
        if f.get('not_found'):
            print(f"fonts:   coverage.toml characters no source has: {f['not_found']}")
    print(f"fonts: {a.out}; shared memory {r['shared_memory']:#x} of {SHARED_MEMORY:#x} bytes; {r['seconds']} s")
    return 0


if __name__ == '__main__':
    sys.exit(main())
