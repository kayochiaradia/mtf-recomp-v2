# The archive `42`

## What it is

`42` is the game's big RomFS file: 8,172,385,024 bytes (`0x1e71cb300`, 7.6 GiB) once decoded, nearly all of the
RomFS image. In the `.nup` it is stored as one zstd frame, which a zstd decoder can only read from the start. The game
reads it by offset, from several threads, through `fsp-srv`'s RomFS storage (`fs.md#the-romfs-image`). Setup makes it
readable by offset once (`tools/prepare/zstd_index.py`, run by `tools/prepare/romfs.py`); the runtime reads it through
that index (`runtime/sdk/fs/blob_zidx.c`) without decoding anything.

## How it works

### The frame

A zstd frame is a header, then blocks, each with a 3-byte header: raw (the bytes as they are), RLE (one byte
repeated) or compressed (sequences and literals that may copy from anything decoded earlier in the frame, and may reuse
the previous block's entropy tables). Measured on 1.1.1's frame: 948,531 of its 973,884 blocks are raw (97.2% of the
decoded bytes), none is RLE, 25,353 are compressed, spread over the file. So a raw block's bytes can
be read in place in the package, an RLE block's bytes are known from its one byte, and only the compressed blocks need
the decoder, which needs everything before them.

### The block index

`tools/prepare/zstd_index.py build` decodes the frame once, front to back (Python 3.14's `compression.zstd`, window up
to 2^31), and checks while it goes: every raw block decodes to its own bytes, every RLE block to its size, the frame's
XXH64 checksum (the decoder checks it), the end of the frame at the end of its entry, the declared content size, and
the size the RomFS gives the file. It writes:

- `files/<i>.zidx`, the index: a 0x48-byte header (`MTFZIDX1`, version 1, record size 24, the frame's place and size,
  the decoded size, the record count, the side file's and the source's sizes, where the source's path is), then one
  24-byte record per run of bytes: decoded offset, location, size, kind (0 raw: location is the offset in the
  package; 1 RLE: location is the byte; 2 side: location is the offset in the side file), then the source's path.
  Neighbouring compressed blocks are one side record; neighbouring RLE blocks of one byte, one RLE record. The format
  is in the tool's docstring.
- `files/<i>.side`: the decoded bytes of the compressed blocks only, in frame order.

Both are written to a temporary name, flushed and renamed. `romfs.py` rebuilds an index when it is missing or stale:
`zstd_index.is_current` compares the source's resolved path and size, the frame's place and size and the decoded
size, and the side file's size. `map.tsv` names the file with kind `zidx` and source `files/<i>.zidx`.

### Reading

`blob_zidx(index)` (a `BlobReader`, `fs.md#blob-readers`) loads the records, checks them (contiguous from 0 to the
decoded size, each inside the file it points into, the side file and the source of the sizes the index recorded) and
opens the package and the side file. A read finds the record holding its first byte by binary search and walks
records: raw and side bytes with positioned reads (`plat_file_pread`, overlapped on Windows, `pread` on Linux), RLE
bytes with `memset`. zstd cut the raw parts into blocks of 8 KiB with a 3-byte header before each, so the records of a
raw stretch lie 3 bytes apart in the package (939,285 of 948,531 pairs). They are read with one call, up to 1 MiB,
straight into the caller's buffer, and then moved together over the headers (`read_joined`): until 2026-12-23 a 1 MiB
read cost about 123 system calls. Nothing is shared between reads but the open handles, so any number of guest threads read at
once. The RomFS opens the reader at its first read of the file (`romfs.c`, `source()`).

### Measurements

Intel Core i9-11900K (8 cores, 16 threads), 64 GB, the `.nup` and `build/` on the same NVMe SSD, Windows 11 Pro
26200, 2026-12-06/07, tree not committed:

| What | Result |
|---|---|
| index build (`romfs.py`; the package likely in the OS file cache from earlier steps) | 8.2 s |
| the same build again into another folder (`zstd_index.py build`) | 6.5 s; index and side file byte-identical to the first |
| frame blocks | 948,531 raw, 0 RLE, 25,353 compressed |
| records | 957,777: 948,531 raw, 0 RLE, 9,246 side (neighbouring compressed blocks joined) |
| index file | 22,986,806 bytes |
| side file | 225,705,984 bytes (2.8% of the decoded size) |
| `zstd_index.py verify --samples 300` (decodes the frame again, compares random ranges) | all 300 match, 18.8 s |
| SHA-256 of three ranges, Python (`verify --hash`) and the runtime (`--bench-romfs`) | equal |
| runtime: opening the image and `42`'s reader | 0.011 s |
| runtime: 4,000 random reads of 4 KiB to 1 MiB, 1 thread | 5,275 MiB/s (2,277 before the joined reads) |
| the same, 4 threads at once (4,000 each) | 12,300 MiB/s (5,069 before) |
| runtime: 256 MiB sequential in 1 MiB reads | 5,911 MiB/s (2,418 before) |

With handles opened for synchronous I/O, Windows serialized the threads' reads on the handle: 4 threads read
1,694 MiB/s against 2,998 MiB/s for 1 (`symptoms.md`); the handles are now overlapped, with a per-thread event.

## What the console does

The console reads the game's RomFS from the installed content: an NCA whose sections are already decrypted and
decompressed block by block by the fs service; the game sees a storage it reads at any offset.

## What we do the same and where we differ

- Same: the game reads `42` at any offset, from any thread, and gets the bytes the console's storage holds.
- Different: the bytes come from the player's `.nup` in place (raw blocks) and from a side file made at setup
  (compressed blocks), not from an NCA. The side file costs 215 MiB of disk; decoding the whole file would cost 7.6 GiB,
  and decoding on demand is not possible for compressed blocks without everything before them.

## Options

`tools/prepare/romfs.py [--game-dir DIR] [--force]` makes the index with the rest of the RomFS step.
`tools/prepare/zstd_index.py build SOURCE FRAME_OFFSET FRAME_SIZE INDEX [--expect-size N]`;
`zstd_index.py verify INDEX [--samples N] [--hash OFF:LEN ...]`. The runtime's `--bench-romfs` measures reads of `42`
and prints three hashes (`build.md#options`).

## How to test it

- `uv run python -m unittest discover -s tests -p test_zstd_index.py`: a frame put together block by block (raw, two
  RLE blocks of one byte, a compressed block from `compression.zstd`) inside a larger file: the records, the joined RLE
  record, the side file's bytes, 200 random ranges against the decoder's output, staleness, `verify`, and refusals (a
  wrong expected size leaves no side file, a reserved block type, a cut frame, not zstd, a damaged index).
- `tests/test_romfs_prepare.py`: a synthetic `.nup` whose large zstd entry gets an index and reads back through it;
  an unchanged copy keeps its index.
- Self-test `blob-zidx` (`runtime/tests/test_blob.c`): an index written by hand in the tool's format; whole reads,
  reads across a raw, an RLE and a side record, reads past the end refused, 4 threads of 2,000 random reads each, and
  three damaged indexes refused (a gap, a record past the side file, a side file of another size).
- With the game: `zstd_index.py verify build/game/1.1.1/romfs/files/1.zidx --samples 300 --hash 0:0x100000` and
  `build/bin/avx2/mtf-recomp.exe --bench-romfs`, whose hashes must match.

## Known problems

- The index records the package's absolute path; moving the package makes the index stale (`romfs.py` rebuilds it).
- The bench ran with the package likely in the OS file cache; a cold read from disk was not measured.

## Code files

`tools/prepare/zstd_index.py`, `tools/prepare/romfs.py`; `runtime/sdk/fs/blob.h`, `blob_zidx.c`, `blob_file.c`,
`romfs.c`; `runtime/app/bench.c`; `runtime/platform/win32/plat_win32_file.c`, `linux/plat_linux_file.c`;
`tests/test_zstd_index.py`, `tests/test_romfs_prepare.py`; `runtime/tests/test_blob.c`.
