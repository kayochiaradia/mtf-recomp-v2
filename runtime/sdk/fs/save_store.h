// A save data file system kept in a host folder, journaled as the console's: the game works on a working copy, and
// only Commit makes its changes durable, as one step (an interrupted run leaves the last commit). Paths are the fs's
// own ("/dir/file"), already normalized by the caller (save_path_ok). Each call returns an fs result (0 = success).
// doc: docs/dev/reference/saves.md
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "fs_results.h"

#define SAVE_PATH_MAX 0x300   // nn::fs::EntryNameLengthMax: the longest path the fs takes

enum { SAVE_OPEN_READ = 1, SAVE_OPEN_WRITE = 2, SAVE_OPEN_APPEND = 4 };

typedef struct SaveFs SaveFs;
typedef struct SaveFile SaveFile;

// The save in folder dir (made, empty, when missing; a crash's leftovers cleaned): its last commit becomes the
// working copy. TargetLocked while already open. The service treats TargetNotFound (cannot prepare the store)
// and TooLongPath as host failures so the game cannot replace an unreadable save with an empty one.
// SAVE_IN_USE while another process of this PC has it open (<dir>.lock), after a wait for one that is closing.
#define SAVE_IN_USE 0xffffffffu   // no result of the console's: the service stops the run
uint32_t save_open(const char *dir, SaveFs **out);
// Keeps copies of this save in folder dir from now on: of the commit it opened with, and of this run's last one.
void save_keep_backups(SaveFs *s, const char *dir);
// The game does not take a save it read: the last commit of the save open now is copied aside before the game writes
// over it, in the folder of its copies, or in <dir>.unreadable without one. where: the copy. 1: it is kept.
int save_keep_unreadable(char *where, size_t cap);
// The host refused a write of a save (a full disk, a folder that cannot be written): the call answers
// UsableSpaceNotEnough and the game goes on. tell is called at the first one, and again after a commit went well.
void save_watch_failure(void (*tell)(const char *dir));
void save_close(SaveFs *s);   // the working copy's changes since the last commit are dropped, as on the console
uint32_t save_commit(SaveFs *s);
// Commits under way, of every save: closing the window waits for them (docs/dev/reference/window.md#closing).
// 1: none under way; 2: one was, and it ended within ns; 0: one still is after ns. save_commit_hold(+1, -1) is what
// save_commit does around its work (the self-tests hold it by hand).
int save_commit_wait(uint64_t ns);
void save_commit_hold(int delta);

// A path as the fs takes it: starts with '/', no empty, "." or ".." part, none of :*?<>|, at most SAVE_PATH_MAX.
// The path without a trailing '/' goes to out (cap >= SAVE_PATH_MAX + 1).
uint32_t save_path_ok(const char *in, char *out);

uint32_t save_create_file(SaveFs *s, const char *path, uint64_t size);
uint32_t save_delete_file(SaveFs *s, const char *path);
uint32_t save_create_dir(SaveFs *s, const char *path);
uint32_t save_delete_dir(SaveFs *s, const char *path, int recursive);
uint32_t save_clean_dir(SaveFs *s, const char *path);       // deletes what the folder holds, keeps it
uint32_t save_rename(SaveFs *s, const char *from, const char *to, int dir);
uint32_t save_entry_type(SaveFs *s, const char *path, uint32_t *type);   // 0 directory, 1 file (nn::fs)

uint32_t save_file_open(SaveFs *s, const char *path, int mode, SaveFile **out);
void save_file_close(SaveFile *f);
uint32_t save_file_read(SaveFile *f, uint64_t off, void *dst, uint64_t n, uint64_t *got);
uint32_t save_file_write(SaveFile *f, uint64_t off, const void *src, uint64_t n, int flush);
uint32_t save_file_set_size(SaveFile *f, uint64_t n);
uint32_t save_file_size(SaveFile *f, uint64_t *n);
uint32_t save_file_flush(SaveFile *f);

// Entries of a folder, as nn::fs::DirectoryEntry wants them: name, type (0 directory, 1 file), size of a file.
typedef struct {
    char name[0x301];
    uint8_t type;
    uint64_t size;
} SaveEntry;
// Every entry of path (folders, files or both: mode bit 0 folders, bit 1 files), sorted by name; *out malloc'd.
uint32_t save_list(SaveFs *s, const char *path, int mode, SaveEntry **out, int64_t *n);
