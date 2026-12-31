// System error viewer: the game opens it when a network request is refused or GameShare does not start. What this
// program does not have is said in words; any other result shows its code, as before.
// doc: docs/dev/reference/services.md#the-error-viewer
#include "applet_library.h"
#include "base/log.h"
#include "base/result.h"
#include "lan.h"

static const char *title_of(uint32_t result, const char **body) {
    if (result == STREAMPLAY_UNAVAILABLE) {
        *body = "ui.gameshare.unavailable.body";
        return "ui.gameshare.unavailable.title";
    }
    if (result != R_MODULE(110, 300)) return *body = NULL;   // 2110-0300, nifm's answer without a network
    int lan = nifm_lan_refused();
    *body = lan ? "ui.lan.unavailable.body" : "ui.online.unavailable.body";
    return lan ? "ui.lan.unavailable.title" : "ui.online.unavailable.title";
}

static uint32_t show(LibApplet *a) {
    uint32_t common[8], args[5] = {0};
    uint64_t size;
    if (!lib_applet_pop_in(a, common, sizeof common, &size) || size < sizeof common ||
        !lib_applet_pop_in(a, args, sizeof args, &size) || size < sizeof args) return R_AM(22);
    rt_say("applet: error viewer result %#x", args[4]);
    const char *body, *title = title_of(args[4], &body);
    applet_show_error(a, args[4], title, body);
    return 0;
}

const LibAppletKind APPLET_ERROR = {0x0100000e, "error viewer", show};
const LibAppletKind APPLET_ERROR_SYSTEM = {0xe, "system error viewer", show};
