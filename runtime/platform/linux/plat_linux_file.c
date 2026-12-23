// platform.h on Linux: files and folders. doc: docs/dev/reference/kernel.md#platform
// Written for mtf-recomp-v2 after mkw-recomp runtime/platform/linux_fs.c @ 6de36c19aea8e8818a0b20ae403e7e72a40a162a
// (MIT, Copyright (c) 2026 Adrià): pread-based reads, mkdir -p.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE   // also set by tools/build/build.py
#endif
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

#include "../platform.h"

struct PlatFile { int fd; };

PlatFile *plat_file_open(const char *path) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return NULL;
    PlatFile *f = malloc(sizeof *f);
    if (!f) {
        close(fd);
        return NULL;
    }
    f->fd = fd;
    return f;
}

int64_t plat_file_pread(PlatFile *f, void *buf, uint64_t n, uint64_t off) {
    uint64_t done = 0;
    while (done < n) {
        ssize_t r = pread(f->fd, (char *)buf + done, n - done, (off_t)(off + done));
        if (r < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (!r) break;
        done += (uint64_t)r;
    }
    return (int64_t)done;
}

PlatFile *plat_file_open_rw(const char *path) {
    int fd = open(path, O_RDWR | O_CLOEXEC);
    if (fd < 0) return NULL;
    PlatFile *f = malloc(sizeof *f);
    if (!f) {
        close(fd);
        return NULL;
    }
    f->fd = fd;
    return f;
}

int64_t plat_file_pwrite(PlatFile *f, const void *buf, uint64_t n, uint64_t off) {
    uint64_t done = 0;
    while (done < n) {
        ssize_t r = pwrite(f->fd, (const char *)buf + done, n - done, (off_t)(off + done));
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return -1;
        done += (uint64_t)r;
    }
    return (int64_t)done;
}

int plat_file_set_size(PlatFile *f, uint64_t n) { return ftruncate(f->fd, (off_t)n) == 0; }
int plat_file_flush(PlatFile *f) { return fsync(f->fd) == 0; }

int64_t plat_file_size(PlatFile *f) {
    struct stat st;
    return fstat(f->fd, &st) == 0 ? (int64_t)st.st_size : -1;
}

void plat_file_close(PlatFile *f) {
    if (!f) return;
    close(f->fd);
    free(f);
}

PlatFile *plat_file_lock(const char *path, int *taken) {
    *taken = 0;
    int fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0) return NULL;
    PlatFile *f = malloc(sizeof *f);
    if (!f || flock(fd, LOCK_EX | LOCK_NB)) {
        *taken = f && errno == EWOULDBLOCK;
        close(fd);
        free(f);
        return NULL;
    }
    f->fd = fd;   // the file stays: removing it would let a third process lock a new one beside this
    return f;
}

uint8_t *plat_file_read(const char *path, uint64_t *size) {
    PlatFile *f = plat_file_open(path);
    if (!f) return NULL;
    int64_t n = plat_file_size(f);
    uint8_t *p = n >= 0 ? malloc((size_t)n + 1) : NULL;
    if (p && plat_file_pread(f, p, (uint64_t)n, 0) != n) {
        free(p);
        p = NULL;
    }
    plat_file_close(f);
    if (p) {
        p[n] = 0;
        if (size) *size = (uint64_t)n;
    }
    return p;
}

int plat_file_write(const char *path, const void *data, uint64_t n) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return 0;
    uint64_t done = 0;
    while (done < n) {
        ssize_t r = write(fd, (const char *)data + done, n - done);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        done += (uint64_t)r;
    }
    close(fd);
    return done == n;
}

int plat_file_replace(const char *path, const void *data, uint64_t n) {
    size_t len = strlen(path);
    char *tmp = malloc(len + 5);
    if (!tmp) return 0;
    memcpy(tmp, path, len);
    memcpy(tmp + len, ".tmp", 5);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644), ok = 0;
    if (fd >= 0) {
        uint64_t done = 0;
        while (done < n) {
            ssize_t r = write(fd, (const char *)data + done, n - done);
            if (r < 0 && errno == EINTR) continue;
            if (r <= 0) break;
            done += (uint64_t)r;
        }
        ok = done == n && fsync(fd) == 0;
        close(fd);
        if (ok) ok = rename(tmp, path) == 0;
        if (ok) {   // the rename itself is durable once the folder is synced
            char *slash = strrchr(tmp, '/');
            if (slash) *slash = 0;
            int d = open(slash ? tmp : ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
            if (d >= 0) {
                fsync(d);
                close(d);
            }
        } else {
            unlink(tmp);
        }
    }
    free(tmp);
    return ok;
}

int plat_file_exists(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

int plat_mkdir_p(const char *path) {
    size_t n = strlen(path);
    char *p = malloc(n + 1);
    if (!p) return 0;
    memcpy(p, path, n + 1);
    int ok = 1;
    for (size_t i = 1; i <= n && ok; i++) {
        if (p[i] != '/' && p[i] != 0) continue;
        char c = p[i];
        p[i] = 0;
        if (mkdir(p, 0755) != 0 && errno != EEXIST) ok = 0;
        p[i] = c;
    }
    free(p);
    return ok;
}

int plat_exe_path(char *out, size_t cap) {
    ssize_t n = readlink("/proc/self/exe", out, cap - 1);
    if (n <= 0) return 0;
    out[n] = 0;
    return 1;
}

int plat_exe_dir(char *out, size_t cap) {
    ssize_t n = readlink("/proc/self/exe", out, cap - 1);
    if (n <= 0) return 0;
    out[n] = 0;
    char *s = strrchr(out, '/');
    if (s) *s = 0;
    return 1;
}

int plat_path_seeks(const char *path) {
    struct stat s;
    if (stat(path, &s)) return 0;
    static const char *const AT[] = {"queue", "../queue"};   // a whole disk; a partition of one
    for (int i = 0; i < 2; i++) {
        char at[96];
        snprintf(at, sizeof at, "/sys/dev/block/%u:%u/%s/rotational", major(s.st_dev), minor(s.st_dev), AT[i]);
        FILE *f = fopen(at, "r");
        if (!f) continue;
        int c = fgetc(f);
        fclose(f);
        return c == '1';
    }
    return 0;
}

int plat_system_font(char *out, size_t cap) {
    static const char *const PATHS[] = {
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",    // Debian, Ubuntu
        "/usr/share/fonts/TTF/DejaVuSans.ttf",                // Arch, SteamOS
        "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf",  // Fedora
        "/usr/share/fonts/dejavu/DejaVuSans.ttf",             // openSUSE, older Fedora
    };
    for (size_t i = 0; i < sizeof PATHS / sizeof PATHS[0]; i++) {
        if (!plat_file_exists(PATHS[i])) continue;
        int k = snprintf(out, cap, "%s", PATHS[i]);
        return k > 0 && (size_t)k < cap;
    }
    return 0;
}
