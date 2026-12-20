// platform.h on Linux: creating, deleting, renaming and listing files and folders (the save data store's needs).
// doc: docs/dev/reference/saves.md#the-store-on-the-host
// Written for mtf-recomp-v2.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE   // also set by tools/build/build.py: renameat2
#endif
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../platform.h"

int plat_path_absolute(const char *s) { return *s == '/'; }

int plat_file_create(const char *path, uint64_t size) {
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (fd < 0) return 0;
    int ok = ftruncate(fd, (off_t)size) == 0;
    close(fd);
    return ok;
}

int plat_file_delete(const char *path) { return unlink(path) == 0; }
int plat_dir_create(const char *path) { return mkdir(path, 0755) == 0; }
int plat_dir_delete(const char *path) { return rmdir(path) == 0; }

int plat_rename(const char *from, const char *to) {
    return renameat2(AT_FDCWD, from, AT_FDCWD, to, RENAME_NOREPLACE) == 0;   // fails if `to` exists
}

int plat_path_kind(const char *path) {
    struct stat st;
    if (stat(path, &st)) return 0;
    return S_ISDIR(st.st_mode) ? 2 : 1;
}

int plat_dir_list(const char *path, PlatDirFn fn, void *ctx) {
    DIR *d = opendir(path);
    if (!d) return -1;
    int count = 0;
    for (;;) {
        errno = 0;
        struct dirent *e = readdir(d);
        if (!e) {
            if (errno) count = -1;
            break;
        }
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        struct stat st;
        if (fstatat(dirfd(d), e->d_name, &st, 0)) {
            count = -1;
            break;
        }
        count++;
        if (!fn(ctx, e->d_name, S_ISDIR(st.st_mode), S_ISDIR(st.st_mode) ? 0 : (uint64_t)st.st_size)) break;
    }
    closedir(d);
    return count;
}
