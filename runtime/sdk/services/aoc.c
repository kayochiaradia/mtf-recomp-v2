// aoc:u: add-on content for the application (nn::aoc::IAddOnContentManager). This host installs no add-on content,
// so the answers are a console's for a title with none installed. doc: docs/dev/reference/services.md#aocu
//
// Written for mtf-recomp-v2 from switchbrew's "NS services" (aoc:u command ids); no code copied.
#include "base/log.h"
#include "base/result.h"
#include "services.h"

// 50 CheckAddOnContentMountStatus(pid, u64 reserved): the SDK's nn::aoc::CheckAddOnContentMountStatus, which
// nn::account::OpenUser calls first (measured: the SDK's call site). It fails when add-on content the process mounted
// has gone (its card or storage removed); with none mounted there is nothing to lose: success.
static void aoc_check_mount_status(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    if (!rq->send_pid) rs->result = R_INVALID_HANDLE;
}

static const IpcCommand AOC_CMDS[] = {
    {50, "CheckAddOnContentMountStatus", aoc_check_mount_status},
};
static const IpcInterface AOC = {"aoc:u (nn::aoc::IAddOnContentManager)", AOC_CMDS, COUNT(AOC_CMDS), 0, 0, NULL};

IpcObject *aoc_u_new(void) { return ipc_object_new(&AOC, NULL); }
