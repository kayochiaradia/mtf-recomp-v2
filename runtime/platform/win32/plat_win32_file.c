// platform.h on Windows: files and folders with UTF-8 paths. doc: docs/dev/reference/kernel.md#platform
// Written for mtf-recomp-v2 after mkw-recomp runtime/platform/win32_fs.c @ 6de36c19aea8e8818a0b20ae403e7e72a40a162a
// (MIT, Copyright (c) 2026 Adrià): wide-character paths converted at the boundary, positioned reads.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winioctl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../platform.h"

static wchar_t *wide(const char *s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    wchar_t *w = n > 0 ? malloc((size_t)n * sizeof *w) : NULL;
    if (w && !MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n)) {
        free(w);
        w = NULL;
    }
    return w;
}

void *plat_lib_open_local(const char *path) {
    wchar_t *name = wide(path);
    HMODULE module = name ? LoadLibraryExW(name, NULL, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32) : NULL;
    free(name);
    return module;
}

struct PlatFile { HANDLE h; };

PlatFile *plat_file_open(const char *path) {
    wchar_t *w = wide(path);
    if (!w) return NULL;
    // overlapped: Windows serializes every read of a handle opened for synchronous I/O, so threads reading one file
    // at once would wait for each other
    HANDLE h = CreateFileW(w, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED, NULL);
    free(w);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    PlatFile *f = malloc(sizeof *f);
    if (!f) {
        CloseHandle(h);
        return NULL;
    }
    f->h = h;
    return f;
}

// One event per thread waits for that thread's reads (an overlapped read with no event would signal the handle,
// which every thread reading the file shares).
static _Thread_local HANDLE t_read_event;

void plat_win32_file_thread_ended(void) {
    if (t_read_event) CloseHandle(t_read_event);
    t_read_event = NULL;
}

int64_t plat_file_pread(PlatFile *f, void *buf, uint64_t n, uint64_t off) {
    if (!t_read_event && !(t_read_event = CreateEventW(NULL, TRUE, FALSE, NULL))) return -1;
    uint64_t done = 0;
    while (done < n) {
        OVERLAPPED o = {0};
        uint64_t at = off + done;
        o.Offset = (DWORD)at;
        o.OffsetHigh = (DWORD)(at >> 32);
        o.hEvent = t_read_event;
        DWORD want = n - done > (1u << 30) ? (1u << 30) : (DWORD)(n - done), got = 0;
        if (!ReadFile(f->h, (char *)buf + done, want, NULL, &o) && GetLastError() != ERROR_IO_PENDING) {
            if (GetLastError() == ERROR_HANDLE_EOF) break;
            return -1;
        }
        if (!GetOverlappedResult(f->h, &o, &got, TRUE)) {
            if (GetLastError() == ERROR_HANDLE_EOF) break;
            return -1;
        }
        if (!got) break;
        done += got;
    }
    return (int64_t)done;
}

PlatFile *plat_file_open_rw(const char *path) {
    wchar_t *w = wide(path);
    if (!w) return NULL;
    // shared as the read-only opens are: the save store lets a file be open more than once (saves.md, assumptions)
    HANDLE h = CreateFileW(w, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED, NULL);
    free(w);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    PlatFile *f = malloc(sizeof *f);
    if (!f) {
        CloseHandle(h);
        return NULL;
    }
    f->h = h;
    return f;
}

int64_t plat_file_pwrite(PlatFile *f, const void *buf, uint64_t n, uint64_t off) {
    if (!t_read_event && !(t_read_event = CreateEventW(NULL, TRUE, FALSE, NULL))) return -1;
    uint64_t done = 0;
    while (done < n) {
        OVERLAPPED o = {0};
        uint64_t at = off + done;
        o.Offset = (DWORD)at;
        o.OffsetHigh = (DWORD)(at >> 32);
        o.hEvent = t_read_event;
        DWORD want = n - done > (1u << 30) ? (1u << 30) : (DWORD)(n - done), put = 0;
        if (!WriteFile(f->h, (const char *)buf + done, want, NULL, &o) && GetLastError() != ERROR_IO_PENDING) return -1;
        if (!GetOverlappedResult(f->h, &o, &put, TRUE) || !put) return -1;
        done += put;
    }
    return (int64_t)done;
}

int plat_file_set_size(PlatFile *f, uint64_t n) {
    FILE_END_OF_FILE_INFO e;
    e.EndOfFile.QuadPart = (LONGLONG)n;
    return SetFileInformationByHandle(f->h, FileEndOfFileInfo, &e, sizeof e) != 0;
}

int plat_file_flush(PlatFile *f) { return FlushFileBuffers(f->h) != 0; }

int64_t plat_file_size(PlatFile *f) {
    LARGE_INTEGER s;
    return GetFileSizeEx(f->h, &s) ? s.QuadPart : -1;
}

void plat_file_close(PlatFile *f) {
    if (!f) return;
    CloseHandle(f->h);
    free(f);
}

PlatFile *plat_file_lock(const char *path, int *taken) {
    *taken = 0;
    wchar_t *w = wide(path);
    PlatFile *f = w ? malloc(sizeof *f) : NULL;
    if (f) {
        // shared with nobody; gone with its handle, so nothing is left beside the save
        f->h = CreateFileW(w, GENERIC_WRITE, 0, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_DELETE_ON_CLOSE, NULL);
        if (f->h == INVALID_HANDLE_VALUE) {
            *taken = GetLastError() == ERROR_SHARING_VIOLATION;
            free(f);
            f = NULL;
        }
    }
    free(w);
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
    wchar_t *w = wide(path);
    if (!w) return 0;
    HANDLE h = CreateFileW(w, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    free(w);
    if (h == INVALID_HANDLE_VALUE) return 0;
    uint64_t done = 0;
    while (done < n) {
        DWORD want = n - done > (1u << 30) ? (1u << 30) : (DWORD)(n - done), put = 0;
        if (!WriteFile(h, (const char *)data + done, want, &put, NULL) || !put) break;
        done += put;
    }
    CloseHandle(h);
    return done == n;
}

int plat_file_replace(const char *path, const void *data, uint64_t n) {
    size_t len = strlen(path);
    char *tmp = malloc(len + 5);
    if (!tmp) return 0;
    memcpy(tmp, path, len);
    memcpy(tmp + len, ".tmp", 5);
    wchar_t *wt = wide(tmp), *wp = wide(path);
    free(tmp);
    int ok = 0;
    HANDLE h = wt ? CreateFileW(wt, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL)
                  : INVALID_HANDLE_VALUE;
    if (h != INVALID_HANDLE_VALUE) {
        uint64_t done = 0;
        while (done < n) {
            DWORD want = n - done > (1u << 30) ? (1u << 30) : (DWORD)(n - done), put = 0;
            if (!WriteFile(h, (const char *)data + done, want, &put, NULL) || !put) break;
            done += put;
        }
        ok = done == n && FlushFileBuffers(h);
        CloseHandle(h);
        // MOVEFILE_WRITE_THROUGH: returns once the rename is on the disk
        if (ok && wp) ok = MoveFileExW(wt, wp, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
        if (!ok) DeleteFileW(wt);
    }
    free(wt);
    free(wp);
    return ok;
}

int plat_file_exists(const char *path) {
    wchar_t *w = wide(path);
    if (!w) return 0;
    DWORD a = GetFileAttributesW(w);
    free(w);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

int plat_mkdir_p(const char *path) {
    size_t n = strlen(path);
    char *p = malloc(n + 1);
    if (!p) return 0;
    memcpy(p, path, n + 1);
    int ok = 1;
    for (size_t i = 1; i <= n && ok; i++) {
        if (p[i] != '/' && p[i] != '\\' && p[i] != 0) continue;
        if (i == 2 && p[1] == ':') continue;   // "C:" itself
        char c = p[i];
        p[i] = 0;
        wchar_t *w = wide(p);
        if (!w) ok = 0;
        else {
            if (!CreateDirectoryW(w, NULL) && GetLastError() != ERROR_ALREADY_EXISTS) ok = 0;
            free(w);
        }
        p[i] = c;
    }
    free(p);
    return ok;
}

int plat_system_font(char *out, size_t cap) {
    wchar_t w[MAX_PATH];
    UINT n = GetWindowsDirectoryW(w, MAX_PATH);
    if (!n || n >= MAX_PATH) return 0;
    char dir[MAX_PATH * 3];
    if (WideCharToMultiByte(CP_UTF8, 0, w, -1, dir, (int)sizeof dir, NULL, NULL) <= 0) return 0;
    static const char *const NAMES[] = {"arial.ttf", "segoeui.ttf", "tahoma.ttf"};
    for (size_t i = 0; i < sizeof NAMES / sizeof NAMES[0]; i++) {
        int k = snprintf(out, cap, "%s\\Fonts\\%s", dir, NAMES[i]);
        if (k > 0 && (size_t)k < cap && plat_file_exists(out)) return 1;
    }
    return 0;
}

// Adapted from SavageWindRecomp runtime/nvn/vulkan/cache_pack.c (cache_pack_on_hard_drive) @
// a1dbf05a6cf2c54882dba41ea5572589e33629c6 (MIT, Copyright (c) 2026 Revivedx and the Savage Wind Recomp contributors):
// the volume opened with no access, which needs no rights, and asked for its seek penalty. Changed: UTF-8 paths, and
// the volume by its own name, so that one mounted in a folder is found too.
int plat_path_seeks(const char *path) {
    wchar_t full[MAX_PATH * 2], root[MAX_PATH * 2], volume[64];
    wchar_t *w = wide(path);
    DWORD n = w ? GetFullPathNameW(w, MAX_PATH * 2, full, NULL) : 0;
    free(w);
    if (!n || n >= MAX_PATH * 2 || !GetVolumePathNameW(full, root, MAX_PATH * 2) ||
        !GetVolumeNameForVolumeMountPointW(root, volume, 64)) return 0;   // a network folder has none
    size_t len = wcslen(volume);
    if (len && volume[len - 1] == L'\\') volume[len - 1] = 0;   // with it the name is the root folder, not the volume
    HANDLE h = CreateFileW(volume, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    STORAGE_PROPERTY_QUERY q = {.PropertyId = StorageDeviceSeekPenaltyProperty, .QueryType = PropertyStandardQuery};
    DEVICE_SEEK_PENALTY_DESCRIPTOR d = {0};
    DWORD got = 0;
    int ok = DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof q, &d, sizeof d, &got, NULL) && got >= sizeof d;
    CloseHandle(h);
    return ok && d.IncursSeekPenalty;
}

int plat_exe_path(char *out, size_t cap) {
    wchar_t w[MAX_PATH * 2];
    DWORD n = GetModuleFileNameW(NULL, w, MAX_PATH * 2);
    if (!n || n >= MAX_PATH * 2) return 0;
    return WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)cap, NULL, NULL) > 0;
}

int plat_exe_dir(char *out, size_t cap) {
    wchar_t w[MAX_PATH * 2];
    DWORD n = GetModuleFileNameW(NULL, w, MAX_PATH * 2);
    if (!n || n >= MAX_PATH * 2) return 0;
    while (n && w[n - 1] != L'\\' && w[n - 1] != L'/') n--;
    if (n) n--;
    w[n] = 0;
    return WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)cap, NULL, NULL) > 0;
}
