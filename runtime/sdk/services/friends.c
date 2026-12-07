// friend:u: friends and presence (nn::friends::detail::ipc::IServiceCreator and the interfaces it hands out).
// doc: docs/dev/reference/services.md#friendu
//
// Written for mtf-recomp-v2 from switchbrew's "Friend services" (command ids); no code copied. The console this host
// answers for has a user with no Nintendo Account linked and no network, so the friends daemon has nothing to give;
// each command answers that.
#include "base/log.h"
#include "base/result.h"
#include "services.h"

static const IpcInterface FRIEND_SERVICE = {"nn::friends::detail::ipc::IFriendService", NULL, 0, 0, 0, NULL};

static void create_friend_service(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self, (void)rq;
    ipc_object_return(rs, ipc_object_new(&FRIEND_SERVICE, NULL));
}

static const IpcCommand CREATOR_CMDS[] = {
    {0, "CreateFriendService", create_friend_service},
};
static const IpcInterface CREATOR = {"friend:u (nn::friends::detail::ipc::IServiceCreator)", CREATOR_CMDS,
                                     COUNT(CREATOR_CMDS), 0, 0, NULL};

IpcObject *friend_u_new(void) { return ipc_object_new(&CREATOR, NULL); }
