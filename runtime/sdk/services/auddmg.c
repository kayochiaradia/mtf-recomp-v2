// auddmg:u: the audio device manager (nn::audio::devmgr::IUserSessionManager and the IUserSession it opens).
// doc: docs/dev/reference/audio.md#auddmgu
//
// What the console does: the audio system module's device manager knows the virtual devices (the main output
// "MainAudioOut", and others), the physical devices behind them and the streams attached to them. Every
// AudioRendererManagerImpl::OpenAudioRenderer of the server (sdk+0x20f15c) opens a session (devmgr::Initialize) and
// asks whether "MainAudioOut" is available for output (IsVirtualDeviceAvailable, functionality 1) before it makes the
// renderer; a renderer is only made when the answer is success.
// What we do: the commands the game reaches, with the console's answers where the SDK's own code establishes them.
// "MainAudioOut" for output is available: every renderer of the console sends its mix to it (the server's DeviceSink
// commands name it), so a console where it is not available opens no renderer, which no game with sound meets. Any
// other device or functionality has no answer established here: it stops the run with a report.
// The command ids and message layouts are the client proxies' in the SDK (CmifProxy<devmgr::IUserSessionManager> and
// <devmgr::IUserSession>): manager command 0 takes {u32 2, the applet resource user id, u64 0} and the client's
// process id; session command 200 takes the device's name (a NameStorage, sent as an in-buffer of type 5) and the
// functionality (u32) and returns only a Result.
#include <string.h>

#include "base/log.h"
#include "dispatch.h"
#include "services.h"

enum { FUNC_OUTPUT = 1 };

// IUserSession command 200: IsVirtualDeviceAvailable(name, functionality) -> Result
static void is_virtual_device_available(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    char name[0x101] = "";
    IpcBuf b = ipc_in_buffer(rq, 0);
    uint64_t n = b.size < 0x100 ? b.size : 0x100;
    if (b.addr && n) memcpy(name, (const void *)(uintptr_t)b.addr, (size_t)n);
    uint32_t func = 0;
    ipc_in(rq, &func, 0, 4);
    if (func == FUNC_OUTPUT && !strcmp(name, "MainAudioOut")) {
        rs->result = 0;
        return;
    }
    rt_fatal("auddmg:u: IsVirtualDeviceAvailable(\"%s\", functionality %u): the console's answer for this device is "
             "not established (docs/dev/reference/audio.md#auddmgu)", name, func);
}

static const IpcCommand SESSION_CMDS[] = {
    {200, "IsVirtualDeviceAvailable", is_virtual_device_available},
};
static const IpcInterface SESSION = {"nn::audio::devmgr::IUserSession", SESSION_CMDS, COUNT(SESSION_CMDS), 0, 0, NULL};

// IUserSessionManager command 0: a session for the client (devmgr::detail::InitializeImpl). The name of the command
// is not in the SDK; its u32 argument (2 from InitializeImpl) is logged.
static void open_session(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    uint32_t kind = 0;
    uint64_t aruid = 0, extra = 0;
    ipc_in(rq, &kind, 0, 4);
    ipc_in(rq, &aruid, 8, 8);
    ipc_in(rq, &extra, 0x10, 8);
    rt_log("auddmg:u: a session (u32 %u, applet resource user id %#llx, u64 %#llx)", kind, (unsigned long long)aruid,
           (unsigned long long)extra);
    ipc_object_return(rs, ipc_object_new(&SESSION, NULL));
}

static const IpcCommand MANAGER_CMDS[] = {
    {0, "OpenSession", open_session},
};
static const IpcInterface MANAGER = {"auddmg:u (nn::audio::devmgr::IUserSessionManager)", MANAGER_CMDS,
                                     COUNT(MANAGER_CMDS), 0, 0, NULL};

IpcObject *auddmg_u_new(void) { return ipc_object_new(&MANAGER, NULL); }
