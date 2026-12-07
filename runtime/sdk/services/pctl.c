// pctl: parental controls (nn::pctl::detail::ipc::IParentalControlServiceFactory and IParentalControlService). The
// answers are a console's with no parental controls set: nothing is restricted.
// doc: docs/dev/reference/services.md#pctl
// Written for mtf-recomp-v2 from switchbrew's "Parental Control services" page (command ids, arguments); no code
// copied.
#include "base/log.h"
#include "base/result.h"
#include "services.h"

// ---- IParentalControlService
static void svc_initialize(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    (void)rq;
    (void)rs;
}

static const IpcCommand SERVICE_CMDS[] = {
    {1, "Initialize", svc_initialize},
};
static const IpcInterface SERVICE = {"nn::pctl::detail::ipc::IParentalControlService", SERVICE_CMDS,
                                     COUNT(SERVICE_CMDS), 0, 0, NULL};

// ---- IParentalControlServiceFactory: both take a reserved u64 and the client's process id
static void create_service(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    if (!rq->send_pid) {
        rs->result = R_INVALID_HANDLE;
        return;
    }
    ipc_object_return(rs, ipc_object_new(&SERVICE, NULL));
}

static const IpcCommand FACTORY_CMDS[] = {
    {0, "CreateService", create_service},
    {1, "CreateServiceWithoutInitialize", create_service},
};
static const IpcInterface FACTORY = {"pctl (nn::pctl::detail::ipc::IParentalControlServiceFactory)", FACTORY_CMDS,
                                     COUNT(FACTORY_CMDS), 0, 0, NULL};

IpcObject *pctl_new(void) { return ipc_object_new(&FACTORY, NULL); }
