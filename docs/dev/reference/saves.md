# Saves and the user account

## What it is

What the game keeps between runs: its save data (one save per user, `fsp-srv` command 51) and the console's user
account (`acc:u0`). Both live under the `save-dir` option's folder, `build/save/` by default, and are written so that
a run that ends at any point (a crash, a kill, a power cut) leaves the last complete state.

## How it works

### The store on the host

A save is a folder, `<save-dir>/<program id>/account-<user id>/` (the program id in 16 upper-case hex digits; the user
id's 16 bytes in order, lower-case hex):

```
current     the name of the last commit ("c3"), replaced atomically
c3/         the last commit: the save's files as of the game's last Commit
working/    the working copy the game reads and changes
```

`save_open` (`runtime/sdk/fs/save_store.c`) initializes `current` only in an empty folder or one containing just the
possible first-open leftovers `c0/` and `current.tmp`. On later opens it checks the exact name (c followed by a
canonical unsigned 32-bit decimal) and the named directory before replacing `working/`. A missing or unreadable
marker in a populated store stops the mount. The service reports the host error and stops the run, so the game
cannot create an empty replacement. Once the copy succeeds, cleanup removes other canonical commit directories
and `current.tmp`. Keep manual backups outside this namespace. Directory enumeration errors abort a copy.
The game's file operations
change `working/` only. `Commit` refuses while a file is open for writing (WriteModeFileNotClosed, as the console),
copies `working/` to `c<N+1>/` with every file flushed to the disk, replaces `current` with `c<N+1>` atomically, then
removes `c<N>/`. Closing a save without Commit drops the working copy's changes: they are gone at the next open, as on
the console. A save is mounted once (a second open is TargetLocked); its tree-changing operations run under its lock,
so two guest threads creating one file get one success and one PathAlreadyExists. Folder trees are copied, emptied and
removed by `host_tree.c`. (plano-10) The commits under way, of every save, are counted (`save_commit_wait`): closing
the window waits for one to end, within its 3 s (`window.md#closing`); cut anyway, the save keeps its last whole
commit.

### Atomic writes

`plat_file_replace(path, data, n)` (`runtime/platform/platform.h`) writes `path.tmp`, flushes it, and replaces `path`
with it in one step: on Windows `FlushFileBuffers` then `MoveFileExW(MOVEFILE_REPLACE_EXISTING |
MOVEFILE_WRITE_THROUGH)`; on Linux `fsync`, `rename`, then `fsync` of the folder. A reader sees the old file or the
new one, never a part of either. `current` and the account's profile are written this way; a commit's files are
flushed (`plat_file_flush`) before `current` names them.

The platform's other file and folder calls for the store: `plat_file_open_rw`, `plat_file_pwrite` (overlapped on
Windows, `pwrite` on Linux, any offset; a write past the end grows the file), `plat_file_set_size`,
`plat_file_flush`, `plat_file_create` (fails if it exists), `plat_file_delete`, `plat_dir_create` (fails if it
exists), `plat_dir_delete` (empty only), `plat_rename` (never over an existing entry: `MoveFileExW` without
`REPLACE_EXISTING`, `renameat2(RENAME_NOREPLACE)`), `plat_path_kind`, `plat_dir_list`.

### The user account

The console has one user, made at the first run (`runtime/sdk/services/account_store.c`): a random non-zero user id
(16 bytes from the OS's random source), the nickname "Player", the time of creation. Its `ProfileBase` (0x38 bytes:
the user id, the last edit's POSIX time at `+0x10`, the UTF-8 nickname at `+0x18`, 0x20 bytes, NUL-terminated;
switchbrew, "Account services") is `<save-dir>/account/profile.bin`, written with `plat_file_replace`. A file of
another size, a zero user id or a nickname without its NUL is not a profile: a new user replaces it (logged). The
same user comes back every run, so the game finds its save again.

### The user's profile image

(Phase 5a3.) The game loads the user's picture at the title screen (`IProfile` 10 and 11,
`services.md#accu0`). On the console it is the icon the person chose, a 256x256 baseline JPEG. Here it is
`<save-dir>/account/image.jpg`: when there is none, the host writes a plain one (a 256x256 baseline JPEG of one
colour, #3C78D8, 589 bytes, made once with FFmpeg and kept in `account_store.c`, so every PC gives the same bytes). A
player may put their own there (`docs/user/account.md`): a baseline JPEG of 256x256 pixels and at most 128 KiB (the
buffer the game gives, `nro0+0xbed3c0`); another file is not used (the plain image is, and the log says why). The
file is read once a run.

## What the console does

A save is a journaled save image in the user partition, created by the system when the application is first launched
with that user (as the title's control data asks), committed by the game. The console's user accounts are made at
setup with a nickname and an icon the person chooses.

## What we do the same and where we differ

- Same: one user, picked at launch; the save opens empty the first time; changes are durable only at Commit, and a
  Commit is all or nothing; the results of misuse (`fs.md#results`).
- Different: a folder per save instead of a save image; the save is made at its first open (the console makes it
  before the game runs: the game cannot tell); the commit copies the whole save (the 1.1.1 boot's save is empty; a large
  save would make each Commit cost a full copy).

## Options

| Option | Variable | Default | Meaning |
|---|---|---|---|
| `save-dir` | `MTF_SAVE_DIR` | `build/save` | the folder of the saves and of the user account |

## How to test it

- Self-test `saves-platform-files` (`runtime/tests/test_saves.c`): create, positioned writes past the end, resize,
  flush, rename without replacing, kinds, listing, `plat_file_replace` twice leaves one file.
- `saves-paths`: the path rules and their results.
- `saves-reopen` checks damaged and missing markers, a missing commit, recovery after correcting the marker and
  preservation of a backup directory alongside a healthy save.
- `saves-store`: files and folders and the misuse results in one save; Commit; a close without Commit dropped; a
  crash's leftovers (an old commit folder, a half-written `current.tmp`) removed at the next open; the committed bytes
  read back; a delete committed.
- `saves-commit-wait`: none under way answers at once; one held gives up after its time (50 ms); one released from
  another thread ends the wait then; a real commit leaves none under way.
- `saves-fsp-srv`: `fsp-srv` 51 refuses the System space and an unknown user, mounts once, then CreateFile, OpenFile,
  Write, Read, GetSize, Commit refused with a write-mode file open and accepted once it closes, OpenDirectory, Read
  of entries, GetEntryCount, a bad path, and the save found again after a close, where this page says it is.
- `services-account` (`test_services.c`): the user and its profile file; (phase 5a3) the profile image's size and
  bytes through `IProfile` 10 and 11, a short buffer, and `account/image.jpg` written when missing.
- Linux: the same self-tests in WSL Ubuntu 24.04 (`build.md#known-problems`).

## Known problems

- Assumption: the save exists from the first launch with the user, empty, as the console makes it for a title whose
  control data asks for an account save; its size quota (control data) is not known and not enforced.
- Assumption: the nickname "Player"; on a console the person types one.
- The profile image is a plain blue square unless the player supplies `account/image.jpg`; that the console's images
  are baseline 256x256 JPEGs is nxnative's fact, not measured here.
- Each Commit copies the whole save; fine for small saves, measured on none yet (the boot's save is empty).
- A save is not locked against another process of this host using the same `save-dir`.

## Code files

`runtime/sdk/fs/save_store.c/.h`, `host_tree.c/.h`, `fs_results.h`; `runtime/sdk/services/fsp_srv.c`, `fsp_fs.c`,
`account_store.c`; `runtime/platform/platform.h`, `win32/plat_win32_file.c`, `win32/plat_win32_dir.c`,
`linux/plat_linux_file.c`, `linux/plat_linux_dir.c`; `runtime/tests/test_saves.c`, `test_services.c`.
