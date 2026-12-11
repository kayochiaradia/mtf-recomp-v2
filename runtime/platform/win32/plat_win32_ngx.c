// Locate the installed driver core and encode a feature directory for NGX.
// doc: docs/dev/reference/vk-backend.md#ngx-abi
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wchar.h>
#include <string.h>
#include "platform/plat_ngx.h"

void *plat_ngx_core(void) {
    wchar_t path[2048];
    DWORD bytes = sizeof path - sizeof L"\\_nvngx.dll";
    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\NVIDIA Corporation\\Global\\NGXCore", L"FullPath",
                     RRF_RT_REG_SZ, NULL, path, &bytes) != ERROR_SUCCESS) return NULL;
    wcscat(path, L"\\_nvngx.dll");
    return LoadLibraryW(path);
}
int plat_ngx_directory(const char *s, wchar_t *out, size_t cap) {
    return MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, out, (int)cap) > 0;
}
int plat_path_absolute(const char *s) {
    return (*s && s[1] == ':' && (s[2] == '/' || s[2] == '\\')) || !strncmp(s, "\\\\", 2);
}

