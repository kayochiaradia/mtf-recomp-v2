# File systems

## What it is

What `fsp-srv` serves the game: its RomFS as one storage (read-only, 7.6 GiB, from the player's copy) and its save
data as file systems (read-write, kept on the host). Below both are the readers of host bytes (`BlobReader`) and the
save store (`saves.md`). The service's commands are in `services.md#fsp-srv`.

## How it works

### Blob readers

`runtime/sdk/fs/blob.h`: a `BlobReader` is a run of bytes of a known size served by positioned reads, safe from any
number of threads (no shared file position). Two kinds:

- `blob_file(path, off, size)`: a range of a host file (a RomFS file stored raw in the package, a side file, the
  image's header and tables). Refused when the file is shorter than the range.
- `blob_zidx(index)`: a file stored as one zstd frame, through its block index (`archive-42.md#reading`).

`blob_read` checks the range against the size (a read past the end is refused and logged) before the reader runs.

### The RomFS image

On the console the game opens its RomFS as one storage (`fsp-srv` command 200, `OpenDataStorageByCurrentProcess`) and
the SDK reads the image's header, tables and files out of it. The player's copy does not hold that image: a `.nup`
packs the RomFS's files one by one (some zstd-compressed), a dump folder holds them as files.
`tools/prepare/romfs.py` builds the image's header and four tables with the console builder's rules (file data from
`0x200`, files sorted by path, 16-byte aligned, the tables after the data; name hashes as the builder computes them)
and writes where each piece of the image comes from:

```
build/game/<version>/romfs/
  meta.bin        the header (0x50 bytes) followed by the four tables
  map.tsv         one line per piece: offset, size, kind, source offset, source, RomFS path
  files/<i>       side files (zstd entries up to 64 MiB, decoded)
  files/<i>.zidx  block index of a larger zstd entry, and files/<i>.side its compressed blocks' bytes
  state.json      the step's key: an unchanged key (and current indexes) skips the step
```

Piece kinds: `meta` (from `meta.bin`), `package` / `file` (in place in the package or folder), `side` (a decoded side
file), `zidx` (through a block index), `unread` (kept for a file no reader serves: a read of it is a fatal error naming
it, exit 80; no file of 1.1.1 is unread since this phase). For 1.1.1 the image is `0x1e71cc598` bytes in four pieces:
the header, `.nrr/nrr.nrr` (a 4 KiB zstd entry, a side file), the archive `42` (`zidx`) and the tables.
`runtime/sdk/fs/romfs.c` serves reads from the map; each piece's reader opens at its first read, under the RomFS's
lock; a gap between pieces reads as zeros, as the image's padding does; a failed host read is fatal (exit 81).

### Save file systems

`fsp-srv` command 51 (`OpenSaveDataFileSystem`) hands the game an `IFileSystem` over a save of the save store
(`saves.md`); `runtime/sdk/services/fsp_fs.c` maps its commands, and those of the `IFile` and `IDirectory` objects it
opens, onto the store:

| Interface | Commands |
|---|---|
| `IFileSystem` | 0 CreateFile(u32 option, s64 size, path), 1 DeleteFile, 2 CreateDirectory, 3 DeleteDirectory, 4 DeleteDirectoryRecursively, 5 RenameFile, 6 RenameDirectory, 7 GetEntryType, 8 OpenFile(u32 mode), 9 OpenDirectory(u32 mode), 10 Commit, 13 CleanDirectoryRecursively |
| `IFile` | 0 Read(u32 option, s64 offset, s64 size, B buffer) -> s64, 1 Write(u32 option: bit 0 flush, s64 offset, s64 size, A buffer), 2 Flush, 3 SetSize, 4 GetSize |
| `IDirectory` | 0 Read(B buffer of DirectoryEntry) -> s64 count, 1 GetEntryCount |

Paths come in X buffers, NUL-terminated; they must start with `/`, have no empty, `.` or `..` part and none of
`: * ? < > | \`, and be at most 0x300 bytes (`save_path_ok`). An `nn::fs::DirectoryEntry` is 0x310 bytes: the name
(0x301 bytes, NUL-terminated), the type at `+0x304` (0 directory, 1 file), the size at `+0x308`. A directory's entries
are listed when it opens, sorted by name, and `Read` hands them out in that order. An `IFile` holds a reference to its
`IFileSystem`, so a save stays open while one of its files is.

### Results

`runtime/sdk/fs/fs_results.h`, module 2, values from Atmosphère's `fs_results.hpp` (values only,
`docs/research/atmosphere-ro.md#licence`):

| Result | Description | When |
|---|---|---|
| PathNotFound | 1 | no such entry, or no parent folder, or an entry of the other kind |
| PathAlreadyExists | 2 | create or rename onto an existing entry |
| TargetLocked | 7 | delete or rename of an open file (or a folder holding one); a save mounted twice |
| DirectoryNotEmpty | 8 | DeleteDirectory of a folder that holds entries |
| TargetNotFound | 1002 | OpenSaveDataFileSystem for a user that does not exist |
| OutOfRange | 3005 | a read starting past the end of a file |
| TooLongPath, InvalidCharacter, InvalidPathFormat, NotNormalized | 6003, 6004, 6005, 6007 | path checks |
| InvalidOffset, InvalidSize, NullptrArgument | 6061, 6062, 6063 | arguments |
| InvalidOpenMode | 6072 | neither read nor write, or unknown bits |
| InvalidSaveDataSpaceId | 6082 | a space other than User |
| FileExtensionWithoutOpenModeAllowAppend | 6201 | a write past the end without the append mode |
| ReadNotPermitted, WriteNotPermitted | 6202, 6203 | the file's open mode |
| WriteModeFileNotClosed | 6457 | Commit while a file is open for writing |

## What the console does

`fsp-srv` serves the RomFS from the installed content (an NCA's section) and save data from the user partition's save
images, each a journaled file system whose changes become durable only at Commit (switchbrew, "Filesystem services").

## What we do the same and where we differ

- Same: the RomFS image's bytes, offsets and tables; the save commands, their arguments, their results and the journal
  (nothing survives without Commit).
- Different: the RomFS is put together from the player's copy (`map.tsv`); a save is a host folder (`saves.md`), not
  a save image; the host's file system sets the limits (no save size quota yet).

## Options

`game-dir` (where `romfs/` is read), `save-dir` (`saves.md#options`).

## How to test it

- Self-tests `fs-romfs-map` and (phase 5a2) `fs-data-storage` (`runtime/tests/test_fs.c`: `fsp-srv` 1, 1005 and
  200 on an image of its own, the storage's GetSize and Read with its range and offset errors), `blob-file` and
  `blob-zidx`, `blob-joined` (`test_blob.c`),
  `saves-paths`, `saves-store`, `saves-fsp-srv` (`test_saves.c`).
- `tests/test_romfs_prepare.py`, `tests/test_zstd_index.py`.

## Known problems

- Assumption: a file may be open more than once at the same time, in any modes (the host shares it); whether the
  console refuses a second write-mode open of one file was not checked.
- No save data size quota: the console's save has a journal size and a data size from the title's control data,
  which a `.nup` does not carry.
- `IFileSystem` commands 11 GetFreeSpaceSize, 12 GetTotalSpaceSize, 14 GetFileTimeStampRaw and 15 QueryEntry are not
  in the table (the boot has not reached them); reaching one is a fatal error naming it.

## Code files

`runtime/sdk/fs/blob.h`, `blob_file.c`, `blob_zidx.c`, `romfs.c/.h`, `save_store.c/.h`, `host_tree.c/.h`,
`fs_results.h`; `runtime/sdk/services/fsp_srv.c`, `fsp_fs.c`; `tools/prepare/romfs.py`, `zstd_index.py`.
