// Copies of a save kept in another folder, so that losing the save's own folder does not lose the player's progress.
// doc: docs/dev/reference/saves.md#backups
#pragma once

#define SAVE_BACKUPS 10   // the copies kept of each save

// Copies `commit` (a save's last commit) to `dir` unless the newest copy there already holds the same files or the
// commit holds none, then deletes the oldest ones past SAVE_BACKUPS. session: the name of this run's copy, empty before
// its first one; a later call with it replaces that copy instead of adding one. 1: there is nothing left to copy.
int save_backup(const char *dir, const char *commit, char session[32]);
