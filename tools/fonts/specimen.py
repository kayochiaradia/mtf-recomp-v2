"""Draws the specimen sheet of the project's font set: the button icons of every controller family in rows, the same
button in the same column, every code point of the extension range, and a sample line in each of the game's 14
languages with the font the game uses for it. Free rasteriser only (Pillow's FreeType), from the built files.

Run: `uv run python tools/fonts/specimen.py [build/fonts] [build/fonts-specimen.png]` (after build_fonts.py).
doc: docs/dev/reference/fonts.md#how-to-test-it
"""

from __future__ import annotations

import sys
from io import BytesIO
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

sys.path.insert(0, str(Path(__file__).resolve().parent))
import button_font  # noqa: E402
import glyph_map  # noqa: E402
import text_fonts  # noqa: E402

ROOT = Path(__file__).resolve().parents[2]

# the columns of the family rows: (header, code point)
COLUMNS = (
    ('A', 0xE0E0), ('B', 0xE0E1), ('X', 0xE0E2), ('Y', 0xE0E3), ('L', 0xE0E4), ('R', 0xE0E5), ('ZL', 0xE0E6),
    ('ZR', 0xE0E7), ('+', 0xE0EF), ('-', 0xE0F0), ('L stick', 0xE101), ('R stick', 0xE102), ('L press', 0xE104),
    ('R press', 0xE105), ('d-pad', 0xE110), ('up', 0xE111), ('down', 0xE112), ('left', 0xE113), ('right', 0xE114),
    ('dir R', 0xE0AB), ('dir L', 0xE0AE), ('A o', 0xE0A0), ('B o', 0xE0A1), ('L o', 0xE0A4), ('R o', 0xE0A5),
    ('+ o', 0xE0B5), ('- o', 0xE0B6), ('home', 0xE0F4), ('capture', 0xE0F5),
)
ROWS = (
    ('nintendo', 'label'), ('xbox', 'label'), ('xbox', 'position'), ('xbox360', 'label'),
    ('playstation', 'position'), ('dualshock3', 'position'), ('steam', 'label'), ('generic', 'position'),
    ('keyboard', 'label'),
)
# a line in each of the game's languages; the font type the console's text would fall back to for it
SAMPLES = (
    ('en', 0, 'Press  to start. Hold  +  to quit.'),
    ('pt-BR', 0, 'Aperte  para começar. Ação, coração, informações.'),
    ('es-419', 0, 'Presiona  para empezar. ¿Año? ¡Señal!'),
    ('es', 0, 'Pulsa  para empezar. Niño, pingüino, acción.'),
    ('fr', 0, 'Appuyez sur  pour commencer. Œuvre, garçon, élève, 1.'),
    ('de', 0, 'Drücke , um zu starten. Größe, Straße, Übung.'),
    ('it', 0, 'Premi  per iniziare. Perché, città, più.'),
    ('nl', 0, 'Druk op  om te beginnen. Café, ruïne, één.'),
    ('pl', 0, 'Naciśnij , aby zacząć. Zażółć gęślą jaźń.'),
    ('ru', 0, 'Нажмите , чтобы начать. Съешь же ещё этих булок.'),
    ('ja', 0, 'ボタンでスタート。テニスの試合を始めよう！'),
    ('ko', 4, ' 버튼을 눌러 시작하세요. 테니스 경기를 시작합니다.'),
    ('zh-Hans', 1, '按键开始。网球比赛即将开始！©'),
    ('zh-Hant', 3, '按鍵開始。網球比賽即將開始！©'),
)
TEXT_FILES = {t.type: t.file for t in text_fonts.TYPES}
INK, PAPER, DIM, RULE = (25, 30, 45), (250, 250, 247), (120, 125, 140), (215, 215, 210)


def draw_text_runs(d: ImageDraw.ImageDraw, x: int, y: int, text: str, text_font, icon_font) -> None:
    """A line whose private-use code points come from the icon font, the rest from the text font (as the game's
    fallback does)."""
    for ch in text:
        f = icon_font if 0xE000 <= ord(ch) <= 0xF8FF else text_font
        d.text((x, y), ch, font=f, fill=INK)
        x += int(round(f.getlength(ch)))


def render(fonts: Path, out: Path) -> Path:
    raw = (fonts / button_font.FILE).read_bytes()
    m = glyph_map.parse((fonts / button_font.MAP).read_text(encoding='utf-8'))
    label = ImageFont.truetype(str(fonts / TEXT_FILES[0]), 22)
    small = ImageFont.truetype(str(fonts / TEXT_FILES[0]), 15)
    cell, size, left = 64, 46, 230
    full = sorted(c for c in range(0xE000, 0xE160))
    per_row = 32
    grid_rows = (len(full) + per_row - 1) // per_row
    width = max(left + cell * len(COLUMNS) + 20, 60 + per_row * 52 + 20, 1500)
    height = 70 + 40 + cell * len(ROWS) + 60 + grid_rows * 78 + 60 + len(SAMPLES) * 52 + 40
    img = Image.new('RGB', (width, height), PAPER)
    d = ImageDraw.Draw(img)
    d.text((20, 18), 'mtf-recomp-v2 fonts: button glyphs per controller family (one column = one button of the game)',
           font=label, fill=INK)
    y = 70
    for i, (head, _) in enumerate(COLUMNS):
        d.text((left + i * cell + 4, y), head, font=small, fill=DIM)
    y += 40
    for fam, layout in ROWS:
        font = ImageFont.truetype(BytesIO(glyph_map.apply(raw, m, fam, layout)), size)
        d.text((20, y + 12), f'{fam} ({layout})' if fam in ('xbox',) else fam, font=label, fill=INK)
        for i, (_, cp) in enumerate(COLUMNS):
            d.text((left + i * cell + 6, y + 4), chr(cp), font=font, fill=INK)
        d.line((20, y + cell - 4, width - 20, y + cell - 4), fill=RULE)
        y += cell
    y += 30
    d.text((20, y), 'Every code point U+E000-E15F of the Nintendo set (the generic placeholder where the console has '
           'no drawing or a legacy pictograph)', font=label, fill=INK)
    y += 34
    nint = ImageFont.truetype(BytesIO(raw), 36)
    for r in range(grid_rows):
        d.text((20, y + 10), f'{full[r * per_row]:04X}', font=small, fill=DIM)
        for c in range(per_row):
            k = r * per_row + c
            if k < len(full):
                d.text((70 + c * 52, y), chr(full[k]), font=nint, fill=INK)
        y += 78
    y += 20
    d.text((20, y), 'The 14 languages: text font of the type the game falls back to, icons from buttons.ttf',
           font=label, fill=INK)
    y += 40
    texts = {t: ImageFont.truetype(str(fonts / f), 30) for t, f in TEXT_FILES.items()}
    icon30 = ImageFont.truetype(BytesIO(raw), 30)
    for lang, t, text in SAMPLES:
        d.text((20, y + 6), lang, font=small, fill=DIM)
        draw_text_runs(d, 110, y, text, texts[t], icon30)
        y += 52
    out.parent.mkdir(parents=True, exist_ok=True)
    img.save(out)
    return out


def main(argv: list[str]) -> int:
    fonts = Path(argv[1]) if len(argv) > 1 else ROOT / 'build' / 'fonts'
    out = Path(argv[2]) if len(argv) > 2 else ROOT / 'build' / 'fonts-specimen.png'
    print(render(fonts, out))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
