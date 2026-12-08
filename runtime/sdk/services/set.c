// set: the system settings service (nn::settings::ISettingsServer). Only the command the game's code reaches.
// doc: docs/dev/reference/services.md#set
// Written for mtf-recomp-v2 from switchbrew's "Settings services" page (command 0 GetLanguageCode: no input, a
// LanguageCode out); no code copied.
#include "services.h"

// 0 GetLanguageCode() -> LanguageCode: the system language, the same value appletOE's GetDesiredLanguage gives
// (this host takes every language as supported, so the title's language is the system's).
static void get_language_code(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    (void)rq;
    uint64_t code = settings_language_code(settings_language());
    IPC_OUT(rs, code);
}

static const IpcCommand CMDS[] = {
    {0, "GetLanguageCode", get_language_code},
};
static const IpcInterface SERVICE = {"set (nn::settings::ISettingsServer)", CMDS, COUNT(CMDS), 0, 0, NULL};

IpcObject *set_new(void) { return ipc_object_new(&SERVICE, NULL); }
