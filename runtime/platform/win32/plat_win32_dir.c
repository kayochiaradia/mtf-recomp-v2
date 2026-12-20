// platform.h on Windows: creating, deleting, renaming and listing files and folders (the save data store's needs).
// doc: docs/dev/reference/saves.md#the-store-on-the-host
// Written for mtf-recomp-v2.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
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

int plat_path_absolute(const char *s) {
    return (*s && s[1] == ':' && (s[2] == '/' || s[2] == '\\')) || !strncmp(s, "\\\\", 2);
}

int plat_file_create(const char *path, uint64_t size) {
    wchar_t *w = wide(path);
    if (!w) return 0;
    HANDLE h = CreateFileW(w, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    free(w);
    if (h == INVALID_HANDLE_VALUE) return 0;
    FILE_END_OF_FILE_INFO e;
    e.EndOfFile.QuadPart = (LONGLONG)size;
    int ok = !size || SetFileInformationByHandle(h, FileEndOfFileInfo, &e, sizeof e);
    CloseHandle(h);
    return ok;
}

#define WIDE_CALL(path, call)                                                                                          \
    do {                                                                                                               \
        wchar_t *w = wide(path);                                                                                       \
        int ok_ = w && (call);                                                                                         \
        free(w);                                                                                                       \
        return ok_;                                                                                                    \
    } while (0)

int plat_file_delete(const char *path) { WIDE_CALL(path, DeleteFileW(w)); }
int plat_dir_create(const char *path) { WIDE_CALL(path, CreateDirectoryW(w, NULL)); }
int plat_dir_delete(const char *path) { WIDE_CALL(path, RemoveDirectoryW(w)); }

int plat_rename(const char *from, const char *to) {
    wchar_t *a = wide(from), *b = wide(to);
    int ok = a && b && MoveFileExW(a, b, MOVEFILE_WRITE_THROUGH);   // no MOVEFILE_REPLACE_EXISTING: fails if `to` exists
    free(a);
    free(b);
    return ok;
}

int plat_path_kind(const char *path) {
    wchar_t *w = wide(path);
    DWORD a = w ? GetFileAttributesW(w) : INVALID_FILE_ATTRIBUTES;
    free(w);
    if (a == INVALID_FILE_ATTRIBUTES) return 0;
    return a & FILE_ATTRIBUTE_DIRECTORY ? 2 : 1;
}

int plat_dir_list(const char *path, PlatDirFn fn, void *ctx) {
    size_t n = strlen(path);
    char *pat = malloc(n + 3);
    if (!pat) return -1;
    memcpy(pat, path, n);
    memcpy(pat + n, "/*", 3);
    wchar_t *w = wide(pat);
    free(pat);
    WIN32_FIND_DATAW d;
    if (!w) return -1;
    HANDLE h = FindFirstFileW(w, &d);
    DWORD error = GetLastError();
    free(w);
    if (h == INVALID_HANDLE_VALUE) return error == ERROR_FILE_NOT_FOUND ? 0 : -1;
    int count = 0;
    BOOL more = TRUE;
    for (; more; more = FindNextFileW(h, &d)) {
        if (!wcscmp(d.cFileName, L".") || !wcscmp(d.cFileName, L"..")) continue;
        char name[MAX_PATH * 3];
        if (!WideCharToMultiByte(CP_UTF8, 0, d.cFileName, -1, name, sizeof name, NULL, NULL)) {
            count = -1;
            break;
        }
        count++;
        uint64_t size = (uint64_t)d.nFileSizeHigh << 32 | d.nFileSizeLow;
        if (!fn(ctx, name, (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0, size)) break;
    }
    if (!more && GetLastError() != ERROR_NO_MORE_FILES) count = -1;
    FindClose(h);
    return count;
}
