// Locate the installed driver core and encode a feature directory for NGX.
// doc: docs/dev/reference/vk-backend.md#ngx-abi
#include <locale.h>
#include <stdlib.h>
#include "platform/platform.h"
#include "platform/plat_ngx.h"

void *plat_ngx_core(void) { return plat_lib_open("libnvidia-ngx.so.1"); }
int plat_ngx_directory(const char *s, wchar_t *out, size_t cap) {
    locale_t loc = newlocale(LC_CTYPE_MASK, "C.UTF-8", NULL);
    if (!loc) return 0;
    locale_t was = uselocale(loc);
    size_t n = mbstowcs(out, s, cap);
    uselocale(was);
    freelocale(loc);
    return n < cap;
}
int plat_path_absolute(const char *s) { return *s == '/'; }

