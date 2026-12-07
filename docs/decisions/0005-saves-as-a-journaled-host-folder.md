# 0005. A save is a host folder with a copy-on-commit journal

Status: accepted (phase 4, 2026-12-07).

## Question

The game mounts its save data (`fsp-srv` 51), changes files in it and calls `Commit`. On the console the save is a
journaled image: nothing the game writes survives until `Commit`, and a `Commit` is all or nothing, even across a power
cut. Where and how does the PC keep it so that a crash, a kill or a power cut at any moment leaves the last commit?

## Options weighed

1. **The files as they are, written in place.** Simple, and the player can read them. But a write the game did not
   commit would survive a crash (the console would have dropped it), and a crash in the middle of a commit leaves half
   of it.
2. **A save image of our own** (a container file with its own allocation and journal). Faithful, and the commit could be
   a journal flip. A file system to write and test; the player's save is opaque on the host.
3. **A folder with a working copy and numbered commits** (this choice): the game works on `working/`; `Commit` copies it
   to `c<N+1>/` with every file flushed, replaces the one-line file `current` atomically, then removes `c<N>/`. Opening
   removes whatever a crash left (any folder other than the current commit, any file other than `current`) and copies
   the commit to `working/`.

## Choice

Option 3. Reasons:

- **The console's semantics**: uncommitted changes are gone at the next open; a commit is one atomic rename of `current`
  (the copy before it can be cut anywhere and is swept at the next open); the misuse results are the console's
  (`fs.md#results`: WriteModeFileNotClosed at `Commit`, TargetLocked, append mode).
- **Small and testable**: the store is one file (`save_store.c`) over the platform's file calls; the crash cases are
  self-tests (`saves-store`: an old commit folder and a half-written `current.tmp` are removed at the next open).
- **The player's files stay readable** in `c<N>/`.

## What it costs

A `Commit` copies the whole save. 1.1.1's boot mounts an empty save; a large save would make each commit cost a copy of
it (not measured: the game has not committed anything yet).

## Revisit if

- commits are frequent and the save is large enough for the copy to show on the frame's path (then: a copy of only the
  changed files, with hard links for the rest, or option 2);
- the console's save size quota (from the control data) matters to the game's behaviour.

Code: `runtime/sdk/fs/save_store.c`, `host_tree.c`, `runtime/sdk/services/fsp_fs.c`, `fsp_srv.c`; platform calls in
`runtime/platform/*/plat_*_dir.c` and `plat_*_file.c`. Reference: `docs/dev/reference/saves.md`.
