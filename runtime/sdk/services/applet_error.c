// System error viewer used when a local network request fails.
// doc: docs/dev/reference/services.md#library-applets
#include "applet_library.h"
#include "base/log.h"

static uint32_t show(LibApplet *a) {
    uint32_t common[8], args[5] = {0};
    uint64_t size;
    if (!lib_applet_pop_in(a, common, sizeof common, &size) || size < sizeof common ||
        !lib_applet_pop_in(a, args, sizeof args, &size) || size < sizeof args) return R_AM(22);
    rt_say("applet: error viewer result %#x", args[4]);
    applet_show_error(a, args[4]);
    return 0;
}

const LibAppletKind APPLET_ERROR = {0x0100000e, "error viewer", show};
const LibAppletKind APPLET_ERROR_SYSTEM = {0xe, "system error viewer", show};
