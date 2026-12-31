"""Sorts the game's sounds into the groups the player sets the volume of, and writes the table the runtime reads.

Why: the game gives each sound a number (nn::atk's sound id, an index into the sound archive's table) and the archive
gives each number a name and a sound player (music, umpire, ball, feet, a character...). The runtime sees the number of
a sound when the game works out its volume (docs/dev/reference/audio.md#sound-groups), so it needs number -> group.
The table holds runs of numbers only: no name of the game leaves the player's copy.

The archive (`FSAR`, little-endian): header, then references to the sections STRG (names), INFO and FILE. INFO starts
with references to its tables: the sounds first, the sound players sixth. A sound's record: +0 file, +4 sound player,
+8 volume (u8), +0x14 the options' flags (bit 0: the first option is the name's index).

Usage:
  uv run python tools/survey/sound_groups.py [--game-dir build/game/1.1.1] [--check]
"""

from __future__ import annotations

import argparse
import re
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'tools' / 'survey'))
import cra  # noqa: E402

OUT = ROOT / 'runtime' / 'audio' / 'sound_groups_table.h'
ARCHIVE = 'snd/-oco-.bfsar'
GROUPS = ('MUSIC', 'BALL', 'EFFECTS', 'VOICES', 'UMPIRE', 'CROWD')
CROWD = re.compile(r'KANSEI|HAKUSHU|BOOING|DOYOMEKI|^STRM_ENV_')
RACKET_HIT = re.compile(r'^WSD_RACKET_.*_SHOT\d?$')   # the fever rackets' own hits, among the court's effects
HITS = 6              # the sound player of the ordinary hits
FIRST_CHARACTER = 10


class SarError(ValueError):
    """Not a sound archive this reader knows."""


def sounds(b: bytes) -> list[tuple[str, int]]:
    """(name, sound player's index) of every sound, in the order of their numbers."""
    def u32(o):
        return struct.unpack_from('<I', b, o)[0]

    def refs(at, base):
        return [base + struct.unpack_from('<I', b, at + 8 + 8 * i)[0] for i in range(u32(at))]

    if b[:4] != b'FSAR' or b[4:6] != b'\xff\xfe':
        raise SarError('not a little-endian FSAR')
    sections = {}
    for i in range(struct.unpack_from('<H', b, 0x10)[0]):
        off = u32(0x14 + 12 * i + 4)
        sections[b[off:off + 4]] = off + 8
    if b'STRG' not in sections or b'INFO' not in sections:
        raise SarError('no STRG or no INFO section')
    strings = sections[b'STRG'] + u32(sections[b'STRG'] + 4)
    names = []
    for i in range(u32(strings)):
        off, size = struct.unpack_from('<II', b, strings + 4 + 12 * i + 4)
        names.append(b[strings + off:strings + off + size].rstrip(b'\0').decode('latin1'))
    info = sections[b'INFO']
    table = info + u32(info + 4)
    out = []
    for at in refs(table, table):
        name = u32(at + 0x18) if u32(at + 0x14) & 1 else len(names)
        out.append((names[name] if name < len(names) else '', u32(at + 4) & 0xFFFFFF))
    return out


def group(name: str, player: int) -> str:
    if player == 0:   # the music's player; four character voices and the movies' whole sound go through it too
        return 'VOICES' if '_VOICE_' in name else 'EFFECTS' if name.startswith('STRM_SONG_MOVIE') else 'MUSIC'
    if CROWD.search(name):
        return 'CROWD'
    if player in (6, 7) or RACKET_HIT.match(name):   # the ball (the ordinary hits) and its bounce
        return 'BALL'
    if player in (2, 3):                             # the umpire and the talking flower
        return 'UMPIRE'
    return 'VOICES' if player >= FIRST_CHARACTER else 'EFFECTS'


def fever_player(rows: list[tuple[str, int]]) -> int:
    """The sound player the Fever Rackets' own hits go through: one, or this is another archive."""
    players = {player for name, player in rows if RACKET_HIT.match(name)}
    if len(players) != 1:
        raise SarError(f'the rackets\' hits go through {len(players)} sound players, not one')
    return players.pop()


def runs(groups: list[str]) -> list[tuple[int, str]]:
    """(the first number of a run, its group)."""
    return [(i, g) for i, g in enumerate(groups) if i == 0 or groups[i - 1] != g]


def header(groups: list[str], fever: int) -> str:
    lines = ['// Written by tools/survey/sound_groups.py from the player\'s copy (1.1.1): do not edit.',
             '// Runs of sound numbers: each entry\'s group holds up to the next one\'s first number.',
             f'#define SOUND_COUNT {len(groups)}',
             '// The sound players of the ordinary hits and of the Fever Rackets\' own effects.',
             f'#define PLAYER_HITS {HITS}', f'#define PLAYER_FEVER {fever}', 'static const SoundRun RUNS[] = {']
    row = '   '
    for first, g in runs(groups):
        item = f' {{{first}, SOUND_{g}}},'
        if len(row) + len(item) > 116:
            lines.append(row)
            row = '   '
        row += item
    return '\n'.join([*lines, row, '};']) + '\n'


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--game-dir', type=Path, default=ROOT / 'build' / 'game' / '1.1.1')
    ap.add_argument('--check', action='store_true', help='compare with the table in the repository, write nothing')
    a = ap.parse_args(argv)
    try:
        arc = cra.Archive(a.game_dir)
        entry = next((e for e in arc.table.entries() if e.path == ARCHIVE), None)
        if entry is None:
            raise SarError(f'{ARCHIVE} is not in the archive')
        rows = sounds(arc.read(entry))
        text = header([group(*s) for s in rows], fever_player(rows))
    except (SarError, cra.CraError, OSError) as e:
        print(f'sound_groups: {e}', file=sys.stderr)
        return 1
    if a.check:
        same = OUT.read_text(encoding='utf-8') == text
        print('sound_groups: the table is current' if same else 'sound_groups: the table differs')
        return 0 if same else 1
    OUT.write_text(text, encoding='utf-8', newline='\n')
    print(f'sound_groups: wrote {OUT.relative_to(ROOT).as_posix()}')
    return 0


if __name__ == '__main__':
    sys.exit(main())
