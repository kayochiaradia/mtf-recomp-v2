"""The game's movies: container, video codec, profile, size, frame rate, colour, audio codec, for every `.webm` in the
archive `42`, read from each file's headers and first clusters (`tools/survey/cra.py` reads the files).

Why: the console's video decoder is hardware, answered at `nn::codec`'s API with a decoder on the PC (decision 0009);
which library is needed depends on the codecs the game's files actually use, measured here rather than guessed from
the SDK's imports (the game imports H.264, VP8, VP9 and AV1 decoders). `docs/dev/game/movies.md` holds the result.

What it reads (Matroska/WebM, EBML): the DocType; Segment Info (TimecodeScale, Duration); each TrackEntry (type,
CodecID, PixelWidth/Height, DefaultDuration, SamplingFrequency, Channels); the first clusters' video block timestamps
(the frame rate when no DefaultDuration is given); the first video frame's uncompressed header for VP9 (profile, bit
depth, colour space and range) or VP8 (key frame size).

Usage:
  uv run python tools/survey/movies.py [--game-dir build/game/1.1.1] [--tsv FILE] [--check]
  --check reads each movie whole and checks the game's checksum (slower: every byte unscrambled)
"""

from __future__ import annotations

import argparse
import struct
import sys
from collections import Counter
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(Path(__file__).resolve().parent))
import cra  # noqa: E402

HEAD_BYTES = 6 << 20   # enough for the headers and about two seconds of a 1440p60 movie's clusters
FRAMES_FOR_RATE = 90

EBML, DOCTYPE = 0x1A45DFA3, 0x4282
SEGMENT, INFO, TRACKS, CLUSTER = 0x18538067, 0x1549A966, 0x1654AE6B, 0x1F43B675
TIMECODE_SCALE, DURATION = 0x2AD7B1, 0x4489
TRACK_ENTRY, TRACK_NUMBER, TRACK_TYPE, CODEC_ID, DEFAULT_DURATION = 0xAE, 0xD7, 0x83, 0x86, 0x23E383
VIDEO, PIXEL_W, PIXEL_H, AUDIO, SAMPLING, CHANNELS = 0xE0, 0xB0, 0xBA, 0xE1, 0xB5, 0x9F
CLUSTER_TIMECODE, SIMPLE_BLOCK, BLOCK_GROUP, BLOCK = 0xE7, 0xA3, 0xA0, 0xA1
MASTERS = {SEGMENT, INFO, TRACKS, TRACK_ENTRY, VIDEO, AUDIO, CLUSTER, BLOCK_GROUP}
VP9_COLOR = ('unknown', 'BT.601', 'BT.709', 'SMPTE-170', 'SMPTE-240', 'BT.2020', 'reserved', 'sRGB')


class MovieError(ValueError):
    pass


def _vint(d: bytes, at: int, keep_marker: bool) -> tuple[int, int]:
    if at >= len(d):
        raise MovieError('cut inside an element header')
    b = d[at]
    n = 1
    while n <= 8 and not b & (0x80 >> (n - 1)):
        n += 1
    if n > 8 or at + n > len(d):
        raise MovieError(f'bad EBML number at {at:#x}')
    v = b if keep_marker else b & (0xFF >> n)
    for k in range(1, n):
        v = v << 8 | d[at + k]
    if not keep_marker and v == (1 << (7 * n)) - 1:
        v = -1   # unknown size
    return v, at + n


def elements(d: bytes, start: int, end: int):
    """(id, data start, data end) of each element in [start, end); an unknown size runs to end."""
    at = start
    while at < end:
        eid, at = _vint(d, at, True)
        size, at = _vint(d, at, False)
        stop = end if size < 0 else min(at + size, end)
        yield eid, at, stop
        at = stop


def _uint(d: bytes, a: int, b: int) -> int:
    return int.from_bytes(d[a:b], 'big')


def _float(d: bytes, a: int, b: int) -> float:
    return struct.unpack('>f' if b - a == 4 else '>d', d[a:b])[0]


class _Bits:
    def __init__(self, d: bytes):
        self.d, self.at = d, 0

    def read(self, n: int) -> int:
        v = 0
        for _ in range(n):
            if self.at >> 3 >= len(self.d):
                raise MovieError('cut VP9 frame header')
            v = v << 1 | (self.d[self.at >> 3] >> (7 - (self.at & 7)) & 1)
            self.at += 1
        return v


def vp9_header(frame: bytes) -> dict:
    """Profile, bit depth, colour space and range of a VP9 key frame (VP9 bitstream spec 6.2, 7.2)."""
    b = _Bits(frame)
    if b.read(2) != 2:
        raise MovieError('not a VP9 frame (frame marker)')
    profile = b.read(1) | b.read(1) << 1
    if profile == 3:
        b.read(1)
    if b.read(1):
        return {'profile': profile, 'key': False}   # show_existing_frame
    key = b.read(1) == 0
    b.read(2)   # show_frame, error_resilient_mode
    out = {'profile': profile, 'key': key}
    if key:
        if b.read(24) != 0x498342:
            raise MovieError('VP9 sync code missing')
        depth = 8
        if profile >= 2:
            depth = 12 if b.read(1) else 10
        cs = b.read(3)
        full = 1
        if cs != 7:
            full = b.read(1)
            if profile in (1, 3):
                b.read(3)   # subsampling x/y, reserved
        out.update(depth=depth, color=VP9_COLOR[cs], range='full' if full else 'limited',
                   width=b.read(16) + 1, height=b.read(16) + 1)
    return out


def describe(data: bytes) -> dict:
    """The movie's facts from its first bytes."""
    info: dict = {'tracks': [], 'video_ts': []}
    for eid, a, b in elements(data, 0, len(data)):
        if eid == EBML:
            for e2, a2, b2 in elements(data, a, b):
                if e2 == DOCTYPE:
                    info['doctype'] = data[a2:b2].decode('latin1')
        elif eid == SEGMENT:
            _segment(data, a, b, info)
    return info


def _segment(d: bytes, a: int, b: int, info: dict) -> None:
    scale = 1_000_000
    video_track = None
    try:
        for eid, x, y in elements(d, a, b):
            if eid == INFO:
                for e2, x2, y2 in elements(d, x, y):
                    if e2 == TIMECODE_SCALE:
                        scale = _uint(d, x2, y2)
                    elif e2 == DURATION:
                        info['duration_raw'] = _float(d, x2, y2)
                info['scale'] = scale
            elif eid == TRACKS:
                for e2, x2, y2 in elements(d, x, y):
                    if e2 == TRACK_ENTRY:
                        t = _track(d, x2, y2)
                        info['tracks'].append(t)
                        if t.get('type') == 1 and video_track is None:
                            video_track = t
            elif eid == CLUSTER and video_track is not None:
                _cluster(d, x, y, info, video_track)
                if len(info['video_ts']) >= FRAMES_FOR_RATE:
                    return
    except MovieError:
        pass   # the read stops inside a cluster: what came before is kept


def _track(d: bytes, a: int, b: int) -> dict:
    t: dict = {}
    for eid, x, y in elements(d, a, b):
        if eid == TRACK_NUMBER:
            t['number'] = _uint(d, x, y)
        elif eid == TRACK_TYPE:
            t['type'] = _uint(d, x, y)
        elif eid == CODEC_ID:
            t['codec'] = d[x:y].decode('latin1')
        elif eid == DEFAULT_DURATION:
            t['default_ns'] = _uint(d, x, y)
        elif eid == VIDEO:
            for e2, x2, y2 in elements(d, x, y):
                if e2 == PIXEL_W:
                    t['width'] = _uint(d, x2, y2)
                elif e2 == PIXEL_H:
                    t['height'] = _uint(d, x2, y2)
        elif eid == AUDIO:
            for e2, x2, y2 in elements(d, x, y):
                if e2 == SAMPLING:
                    t['rate'] = _float(d, x2, y2)
                elif e2 == CHANNELS:
                    t['channels'] = _uint(d, x2, y2)
    return t


def _cluster(d: bytes, a: int, b: int, info: dict, video: dict) -> None:
    base = 0
    for eid, x, y in elements(d, a, b):
        if eid == CLUSTER_TIMECODE:
            base = _uint(d, x, y)
        elif eid in (SIMPLE_BLOCK, BLOCK_GROUP):
            if eid == BLOCK_GROUP:
                blk = next(((x2, y2) for e2, x2, y2 in elements(d, x, y) if e2 == BLOCK), None)
                if blk is None:
                    continue
                x, y = blk
            track, p = _vint(d, x, False)
            if track != video.get('number'):
                continue
            rel = struct.unpack('>h', d[p:p + 2])[0]
            info['video_ts'].append(base + rel)
            if 'first_frame' not in info:
                info['first_frame'] = d[p + 3:y]


def summary(path: str, size: int, data: bytes) -> dict:
    info = describe(data)
    scale = info.get('scale', 1_000_000)
    row = {'path': path, 'bytes': size, 'container': info.get('doctype', '?')}
    vids = [t for t in info['tracks'] if t.get('type') == 1]
    auds = [t for t in info['tracks'] if t.get('type') == 2]
    row['seconds'] = round(info['duration_raw'] * scale / 1e9, 2) if 'duration_raw' in info else None
    if vids:
        v = vids[0]
        row.update(video=v.get('codec'), width=v.get('width'), height=v.get('height'))
        fps = None
        if v.get('default_ns'):
            fps = 1e9 / v['default_ns']
        ts = sorted(set(info['video_ts']))
        if fps is None and len(ts) > 2:
            fps = (len(ts) - 1) / ((ts[-1] - ts[0]) * scale / 1e9)
        row['fps'] = round(fps, 3) if fps else None
        ff = info.get('first_frame')
        if ff and v.get('codec') == 'V_VP9':
            try:
                row.update({k: h for k, h in vp9_header(ff).items() if k in ('profile', 'depth', 'color', 'range')})
            except MovieError as e:
                row['profile'] = f'? ({e})'
    row['audio'] = ','.join(f"{t.get('codec')} {int(t.get('rate', 0))} Hz {t.get('channels', '?')} ch"
                            for t in auds) or 'none'
    row['tracks'] = len(info['tracks'])
    return row


COLUMNS = ('path', 'bytes', 'container', 'video', 'profile', 'depth', 'width', 'height', 'fps', 'seconds', 'color',
           'range', 'audio', 'tracks')


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split('\n\n')[0])
    ap.add_argument('--game-dir', type=Path, default=ROOT / 'build/game/1.1.1')
    ap.add_argument('--tsv', type=Path, help='write one row per movie here (under build/: it names the game\'s files)')
    ap.add_argument('--check', action='store_true', help='read every movie whole and check its checksum')
    args = ap.parse_args(argv)
    try:
        arc = cra.Archive(args.game_dir)
        movies = [e for e in arc.table.entries() if e.path.endswith('.webm')]
        rows = []
        for e in movies:
            head = arc.read(e) if args.check else arc.head(e, HEAD_BYTES)
            rows.append(summary(e.path, e.size, head[:HEAD_BYTES]))
    except (cra.CraError, OSError) as err:
        print(f'movies: {err}', file=sys.stderr)
        return 1
    if args.tsv:
        args.tsv.parent.mkdir(parents=True, exist_ok=True)
        with args.tsv.open('w', encoding='utf-8', newline='\n') as f:
            f.write('\t'.join(COLUMNS) + '\n')
            for r in rows:
                f.write('\t'.join('' if r.get(c) is None else str(r.get(c)) for c in COLUMNS) + '\n')
    groups = Counter((r.get('container'), r.get('video'), r.get('profile'), r.get('depth'), r.get('width'),
                      r.get('height'), r.get('fps'), r.get('color'), r.get('range'), r.get('audio')) for r in rows)
    total = sum(r['bytes'] for r in rows)
    print(f'{len(rows)} movies, {total:,} bytes{" (every checksum matches)" if args.check else ""}')
    print('count\tcontainer\tvideo\tprofile\tdepth\twidth\theight\tfps\tcolour\trange\taudio')
    for k, n in groups.most_common():
        print(f'{n}\t' + '\t'.join('' if v is None else str(v) for v in k))
    secs = [r['seconds'] for r in rows if r.get('seconds')]
    if secs:
        print(f'length: {sum(secs):.1f} s in all, longest {max(secs):.1f} s')
    return 0


if __name__ == '__main__':
    sys.exit(main())
