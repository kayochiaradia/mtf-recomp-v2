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
cannot create an empty replacement. Once the copy succeeds, cleanup removes other canonical commit directories,
older working copies and `current.tmp`. A leftover the host will not delete (made while the game ran as administrator,
held by an antivirus) stays, with a line in the log, and is not used: the run works in `working-1/` to `working-9/`
instead of `working/`, and `Commit` takes the next number whose folder is free. Keep manual backups outside this namespace. Directory enumeration errors abort a copy.
The game's file operations
change `working/` only. `Commit` refuses while a file is open for writing (WriteModeFileNotClosed, as the console),
copies `working/` to `c<N+1>/` with every file flushed to the disk, replaces `current` with `c<N+1>` atomically, then
removes `c<N>/`. Closing a save without Commit drops the working copy's changes: they are gone at the next open, as on
the console. A save is mounted once (a second open is TargetLocked); its tree-changing operations run under its lock,
so two guest threads creating one file get one success and one PathAlreadyExists. Folder trees are copied, emptied and
removed by `host_tree.c`. (plano-10) The commits under way, of every save, are counted (`save_commit_wait`): closing
the window waits for one to end, within its 3 s (`window.md#closing`); cut anyway, the save keeps its last whole
commit.

### One game at a time

While a save is open, the process holds `<save-dir>/<program id>/account-<user id>.lock` (`plat_file_lock`: on Windows
a file shared with nobody that goes with its handle, on Linux `flock`), so it is let go however the process ends. A
second copy of the game waits up to 3 s, for one that is still closing, then stops with a message and touches nothing.
Two copies on one store would each remove the other's commits. A folder where no lock file can be made is used
without one.

### Backups

`--save-backup-dir` (empty: none) names a folder outside `save-dir` where each save keeps its last 10 states
(`runtime/sdk/fs/save_backup.c`), as `<save-backup-dir>/<program id>/account-<user id>/<local time>/`, for example
`2026-12-22_09-10-11`. The commits already survive a cut run; a backup is for the save's own folder being deleted.

- When a save opens, its last commit is copied unless the newest copy holds the same bytes. That state is never
  replaced afterwards.
- The run's commits share one more copy, replaced at each commit. A copy is made whole under a `.tmp` name first.
- Past 10 copies the oldest goes, but never the newest one from before a [save the game refused](#a-save-the-game-cannot-read)
  while its `unreadable-<time>` copy is there: ten more runs would otherwise push out every good state. Folders with any other name are the player's own and stay.
- An empty save is not copied. A copy that fails is reported once and the game goes on: the save itself is safe.

An installation keeps them in `{data}/save-backups`, beside the saves. In a checkout the launcher passes
`<root>/save-backups`, outside `build/` (`launcher.md#what-it-passes`). To restore one, close the game and copy the
files of the chosen state over those of the commit folder that `current` names. That a port should keep the saves
its commits replace is mkw-recomp's idea (its `fs_host.c`); the code is our own.

### A save the game cannot read

The game reads its save once, at the main menu (`NRO+0x92C940`), and checks its size, its sum and its version. When one is
wrong it gives up, and its caller does not look at the answer: the player starts over without a word, and the next save
goes over the old file. The generated code calls `save_refused` in the one place where the game gives up
(`recomp/versions.py` `SAVE_REFUSED_SITES`; `runtime/sdk/override/ov_save.c`), before anything is written:

- the last commit is copied to `unreadable-<time>` in the folder of the [backups](#backups), or in
  `<save>.unreadable/` without one (`save_keep_unreadable`). The limit of 10 does not count it and nothing removes it; the
  same bytes are kept once;
- a notice says so with the copy's place, on the screen of the controller applet (`applet_show_notice`), until A or B. The
  game goes on under it as it would: a new save.

A save that is empty or missing is a first run and says nothing.

### A save from elsewhere

The launcher's **Import a save** asks for a folder (`launcher/core/src/save_import.rs`). It finds `save400.dat`, the
one file of this game's save, in it or up to eight folders below, as Eden, Ryujinx, JKSV and the ports made from
mkw-recomp keep it, and inside the `.zip` files there (`zip.rs`: the archive's list, then that one file, checked by
its sum; not encrypted, split or 64-bit archives). The newest counts; for an archive, the archive's own date. In a store of this project the commit that `current` names counts, never
`working/`; `save-tx`, those ports' working copy, is skipped.

1. The player's last commit is copied to `<save-backup-dir>/<program id>/account-<user id>/before-import-<n>/`. The
   game's own backups never remove it, because its name is no date.
2. The new file is written to `account-<user id>.new`, beside the store, becomes the next commit by a rename, and
   `current` names it in one step. The game removes the old commit at its next start. An import cut short leaves only
   that folder, which the next one removes.
3. Before the game's first run there is no user: a profile is written as `account_store.c` writes it.

A folder without a save, one with only the player's own, and a store the game would refuse change nothing. The button
is off while the game runs, and the import holds the save's own lock ([one game at a time](#one-game-at-a-time)): with a
game that was started some other way it is refused, as that game's next commit would drop the imported one. An empty file is not a save; the rest of the contents is not checked, because the file is
encrypted by the game.

The file does not belong to a user. A save made by the old project under another user id opened at the main menu with
its progress; random bytes of the same size started the tutorial, as a new save does (2026-12-22, 329e9b9 plus the
working tree). A file taken from a console or an emulator: not tested.

What it does follows mkw-recomp's `tools/prepare/saves.py` (MIT, 2e0e9939); the code is ours.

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

### A save that cannot be written

A full disk or a folder that lost its write permission used to stop the run at the next save. Now the refused operation
answers UsableSpaceNotEnough (2002-0030, the console's), a notice says where the save should have gone, once until a
commit goes well again, and the game goes on. What was read before choosing this (1.1.1): the SDK ends the program for
an fs result only from 2002-1000 up (`IsAbortNeeded`, `sdk+0xFD930`), and the game's save (`NRO+0x119A340`) returns at a
failed write and ignores Commit's result.

- A commit is what needs new space; the game writes over a file of the same size. A refused one leaves the last commit
  whole and the working copy as it is, so the next commit that works has everything.
- After a failed write the game does not close the file. Such a file no longer holds the commits back: they would be
  refused with WriteModeFileNotClosed, for which the SDK does end the program.
- A read error still stops the run, and so does a store that cannot be prepared when the save opens: the game would
  start over an empty save.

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
| `save-backup-dir` | `MTF_SAVE_BACKUP_DIR` | none (an installation: `{data}/save-backups`) | the folder of the saves' last 10 states ([Backups](#backups)) |

## How to test it

- Self-test `saves-platform-files` (`runtime/tests/test_saves.c`): create, positioned writes past the end, resize,
  flush, rename without replacing, kinds, listing, `plat_file_replace` twice leaves one file.
- `saves-paths`: the path rules and their results.
- `saves-reopen` checks damaged and missing markers, a missing commit, recovery after correcting the marker and
  preservation of a backup directory alongside a healthy save.
- `saves-backups`: no copy of an empty or unchanged save, one per run that changed it, the player's own folder kept,
  the oldest deleted past 10, the last good state before a refused save kept.
- `saves-backups` also has the save the game cannot read: kept once, outside the limit, and beside the save without a
  folder for copies; `applet-controller` the notice.
- `saves-store`: files and folders and the misuse results in one save; Commit; a close without Commit dropped; a
  crash's leftovers (an old commit folder, a half-written `current.tmp`) removed at the next open; the committed bytes
  read back; a delete committed.
- `saves-unwritten`: a commit the host refuses answers UsableSpaceNotEnough, is told once, leaves the last commit, and
  the next one that works has the change.
- `saves-commit-wait`: none under way answers at once; one held gives up after its time (50 ms); one released from
  another thread ends the wait then; a real commit leaves none under way.
- `saves-fsp-srv`: `fsp-srv` 51 refuses the System space and an unknown user, mounts once, then CreateFile, OpenFile,
  Write, Read, GetSize, Commit refused with a write-mode file open and accepted once it closes, OpenDirectory, Read
  of entries, GetEntryCount, a bad path, and the save found again after a close, where this page says it is.
- `services-account` (`test_services.c`): the user and its profile file; (phase 5a3) the profile image's size and
  bytes through `IProfile` 10 and 11, a short buffer, and `account/image.jpg` written when missing.
- Importing: `cargo test` in `launcher/` (`save_import.rs`): the layouts, the newest, the copy first, the refusals.
- Linux: the same self-tests in WSL Ubuntu 24.04 (`build.md#known-problems`).

## Known problems

- Assumption: the save exists from the first launch with the user, empty, as the console makes it for a title whose
  control data asks for an account save; its size quota (control data) is not known and not enforced.
- Assumption: the nickname "Player"; on a console the person types one.
- The profile image is a plain blue square unless the player supplies `account/image.jpg`; that the console's images
  are baseline 256x256 JPEGs is nxnative's fact, not measured here.
- Each Commit copies the whole save; fine for small saves, measured on none yet (the boot's save is empty).

## Code files

`runtime/sdk/fs/save_store.c/.h`, `save_backup.c/.h`, `host_tree.c/.h`, `fs_results.h`; `runtime/sdk/services/fsp_srv.c`, `fsp_fs.c`,
`account_store.c`; `runtime/platform/platform.h`, `win32/plat_win32_file.c`, `win32/plat_win32_dir.c`,
`linux/plat_linux_file.c`, `linux/plat_linux_dir.c`; `launcher/core/src/save_import.rs`, `zip.rs`; `runtime/tests/test_saves.c`, `test_services.c`.
