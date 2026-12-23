// sm: the service manager, reached through the named port "sm:" (TIPC since firmware 12). It hands the game a
// session to each service by name, if the process may use it. doc: docs/dev/reference/services.md#sm
// Written for mtf-recomp-v2 from switchbrew's "Services API" and Atmosphère's sm (sm_user_service.cpp, for the
// command ids and the access check); no code copied.
#include <stdio.h>
#include <string.h>

#include "base/log.h"
#include "base/result.h"
#include "ipc/ipc.h"
#include "services.h"

#define R_SM(d) (0x15u | (uint32_t)(d) << 9)
#define R_SM_INVALID_CLIENT R_SM(2)
#define R_SM_NOT_ALLOWED R_SM(8)
#define R_SM_INVALID_SERVICE_NAME R_SM(6)

static char g_access[64][9];
static int g_naccess = -1;   // -1: no list given (the self-tests): every name is allowed

void sm_set_access(const char (*names)[9], int n) {
    g_naccess = n > 64 ? 64 : n;
    for (int i = 0; i < g_naccess; i++) memcpy(g_access[i], names[i], 9);
}

static int allowed(const char *name) {
    if (g_naccess < 0) return 1;
    for (int i = 0; i < g_naccess; i++) {
        const char *a = g_access[i];
        size_t n = strlen(a);
        if (n && a[n - 1] == '*' ? !strncmp(a, name, n - 1) : !strcmp(a, name)) return 1;
    }
    return 0;
}

typedef struct { int registered; } SmState;

static void cmd_register_client(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    SmState *st = self->state;
    st->registered = 1;
    (void)rq;
    rs->result = R_OK;
}

static void cmd_get_service_handle(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    SmState *st = self->state;
    // TIPC has a fixed response layout even on errors. sdk+0x161e94 reads the result at word 4.
    rs->nmove = 1;
    rs->move[0] = 0;
    char name[9] = {0};
    if (!ipc_in(rq, name, 0, 8)) {
        rs->result = R_SM_INVALID_SERVICE_NAME;
        return;
    }
    if (!st->registered) {
        rs->result = R_SM_INVALID_CLIENT;
        return;
    }
    if (!name[0]) {
        rs->result = R_SM_INVALID_SERVICE_NAME;
        return;
    }
    if (!allowed(name)) {
        rt_say("sm: the game asked for \"%s\", which its NPDM does not allow: answered NotAllowed as the console does",
               name);
        rs->result = R_SM_NOT_ALLOWED;
        return;
    }
    IpcObject *root = ipc_service_open(name);
    if (!root) {
        rt_say("sm: the game asked for service \"%s\", which the console has and this host does not implement yet",
               name);
        kern_backtrace("sm: caller");
        kern_exit_process(79, "an unimplemented service was reached");
    }
    rt_log("sm: GetServiceHandle \"%s\"", name);
    rs->nmove = 0;
    ipc_object_return(rs, root);
}

static const IpcCommand CMDS[] = {
    {0, "RegisterClient", cmd_register_client},
    {1, "GetServiceHandle", cmd_get_service_handle},
};
static SmState g_state;
static const IpcInterface SM = {"sm:", CMDS, 2, 0, 1, NULL};

IpcObject *sm_root(void) { return ipc_object_new(&SM, &g_state); }
