"""tools/survey/sound_groups.py on a made-up sound archive: no game data."""

from __future__ import annotations

import struct
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools' / 'survey'))
import sound_groups  # noqa: E402


def archive(rows: list[tuple[str, int]]) -> bytes:
    """An FSAR of these (name, sound player) with only what the reader uses."""
    names, table, pool = b'', struct.pack('<I', len(rows)), 4 + 12 * len(rows)
    for name, _ in rows:
        raw = name.encode() + b'\0'
        table += struct.pack('<III', 0x1F01, pool + len(names), len(raw))
        names += raw
    strg = struct.pack('<IIII', 0x2400, 16, 0, 0) + table + names
    first = 4 + 8 * len(rows)
    sounds = struct.pack('<I', len(rows))
    sounds += b''.join(struct.pack('<II', 0x2200, first + 0x1C * i) for i in range(len(rows)))
    for i, (_, player) in enumerate(rows):
        sounds += struct.pack('<IIIIIII', 0, 0x04000000 | player, 96, 0, 0, 1, i)
    info = struct.pack('<II', 0x2100, 8) + sounds
    at = 0x40
    head = b'FSAR\xff\xfe' + struct.pack('<HIIHH', at, 0x20600, 0, 2, 0)
    head += struct.pack('<III', 0x2000, at, len(strg) + 8)
    head += struct.pack('<III', 0x2001, at + len(strg) + 8, len(info) + 8)
    return head.ljust(at, b'\0') + b'STRG' + struct.pack('<I', len(strg) + 8) + strg + b'INFO' + \
        struct.pack('<I', len(info) + 8) + info


class SoundGroupsTests(unittest.TestCase):
    def test_reads_names_and_players(self):
        rows = [('STRM_A', 0), ('WSD_B', 6), ('SEQ_C', 52)]
        self.assertEqual(sound_groups.sounds(archive(rows)), rows)

    def test_refuses_another_file(self):
        for bad in (b'FWAR\xff\xfe' + bytes(64), b'FSAR\xfe\xff' + bytes(64), b'FSAR\xff\xfe' + bytes(64)):
            with self.assertRaises(sound_groups.SarError):
                sound_groups.sounds(bad)

    def test_the_fever_rackets_player(self):
        rows = [('WSD_RACKET_X_SHOT', 9), ('WSD_RACKET_Y_SHOT2', 9), ('WSD_B', 6)]
        self.assertEqual(sound_groups.fever_player(rows), 9)
        for bad in ([('WSD_B', 6)], [*rows, ('WSD_RACKET_Z_SHOT', 4)]):
            with self.assertRaises(sound_groups.SarError):
                sound_groups.fever_player(bad)
        self.assertIn('#define PLAYER_FEVER 9\n', sound_groups.header(['BALL'], 9))

    def test_groups(self):
        for name, player, want in (
                ('STRM_X', 0, 'MUSIC'), ('WSD_A_VOICE_B', 0, 'VOICES'), ('STRM_SONG_MOVIE1', 0, 'EFFECTS'),
                ('WSD_X', 6, 'BALL'), ('WSD_X', 7, 'BALL'), ('WSD_RACKET_X_SHOT2', 9, 'BALL'),
                ('WSD_RACKET_X_HIT', 9, 'EFFECTS'), ('WSD_X', 2, 'UMPIRE'), ('WSD_X', 3, 'UMPIRE'),
                ('WSD_KANSEI_X', 1, 'CROWD'), ('WSD_X', 5, 'EFFECTS'), ('WSD_X', 10, 'VOICES')):
            with self.subTest(name=name, player=player):
                self.assertEqual(sound_groups.group(name, player), want)

    def test_table(self):
        self.assertEqual(sound_groups.runs(['BALL', 'BALL', 'MUSIC', 'BALL']), [(0, 'BALL'), (2, 'MUSIC'), (3, 'BALL')])
        text = sound_groups.header(['BALL', 'MUSIC'], 9)
        self.assertIn('#define SOUND_COUNT 2', text)
        self.assertIn('{0, SOUND_BALL}, {1, SOUND_MUSIC},', text)


if __name__ == '__main__':
    unittest.main()
