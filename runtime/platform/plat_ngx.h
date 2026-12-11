// Platform paths used by the optional NGX driver loader.
#pragma once
#include <stddef.h>
#include <wchar.h>
void *plat_ngx_core(void);   // release with plat_lib_close
int plat_ngx_absolute(const char *path);
int plat_ngx_directory(const char *path, wchar_t *out, size_t cap);
