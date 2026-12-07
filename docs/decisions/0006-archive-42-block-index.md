# 0006. The archive `42` is read through a block index and a side file

Status: accepted (phase 4, 2026-12-07).

## Question

The game reads its RomFS archive `42` (8,172,385,024 bytes decoded) at any offset, from several threads. In the player's
`.nup` it is one zstd frame, which a decoder can only read from the start. How does the PC serve reads at any offset?

## Options weighed

1. **Decode the whole file at setup** (7.6 GiB on disk, besides the frame's 7.5 GiB in the package). Simple reads;
   doubles the disk cost.
2. **Decode on demand from the start of the frame**: each read decodes up to its offset (minutes for a read near the
   end), or with checkpoints of the decoder's state (its window is up to 2 GiB: the checkpoints would be as large as
   the file).
3. **A block index and a side file** (this choice): the frame is decoded once at setup; raw blocks are read in place in
   the package, RLE blocks are a byte, and only the compressed blocks' decoded bytes are kept, in a side file.

## Choice

Option 3, because of what the frame holds (measured on 1.1.1): 948,531 raw blocks, 0 RLE, 25,353 compressed; the side
file is 225,705,984 bytes (2.8% of the decoded size) and the index 22,986,806 bytes. Setup takes 8.2 s (6.5 s again into
another folder, byte-identical output); reads need no decoder at run time and share nothing but the open handles:
2,337 MiB/s from one thread, 4,777 MiB/s from four, 2,552 MiB/s sequential (`archive-42.md#measurements`). The checks at
setup (each raw block decodes to itself, the frame's checksum, the declared sizes) and at open (records contiguous,
inside their files, the files of the recorded sizes) refuse a package or index that changed.

## Revisit if

- an update's frame is mostly compressed blocks (the side file grows towards option 1; the tool reports the counts);
- the package moves often (the index records its absolute path; `romfs.py` rebuilds a stale index).

Code: `tools/prepare/zstd_index.py`, `tools/prepare/romfs.py`, `runtime/sdk/fs/blob_zidx.c`.
Reference: `docs/dev/reference/archive-42.md`.
