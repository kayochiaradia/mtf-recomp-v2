// The installer places each provider's files in one directory.
#include <stdio.h>
#include "platform/platform.h"
#include "vk_vendor_lib.h"

int vk_vendor_path(char *out, size_t capacity, const char *directory, const char *name) {
    int n = snprintf(out, capacity, "%s/%s", directory, name);
    return n > 0 && (size_t)n < capacity;
}

// doc: docs/dev/reference/install-folders.md#optional-vendor-libraries
int vk_vendor_find(char *out, size_t capacity, const char *name, const char *companion) {
    char exe[2048], installed[2100], path[2200];
    if (!plat_exe_dir(exe, sizeof exe) || !vk_vendor_path(installed, sizeof installed, exe, "vendor-libs")) return 0;
    const char *dirs[] = {installed, exe};
    for (unsigned i = 0; i < 2; i++) {
        if (companion && !(vk_vendor_path(path, sizeof path, dirs[i], companion) && plat_file_exists(path))) continue;
        if (vk_vendor_path(out, capacity, dirs[i], name) && plat_file_exists(out)) return 1;
    }
    return 0;
}
