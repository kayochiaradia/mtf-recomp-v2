// Locate optional local vendor files relative to this executable.
#pragma once
#include <stddef.h>
int vk_vendor_path(char *out, size_t capacity, const char *directory, const char *name);
int vk_vendor_find(char *out, size_t capacity, const char *name, const char *companion);
