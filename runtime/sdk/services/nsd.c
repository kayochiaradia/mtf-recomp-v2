// nsd:u: the name service of the Nintendo servers (nn::nsd::detail::IManager). It maps a server name of the SDK
// (which carries "%" for the environment) to the host name of the environment the console is set to. This host
// resolves names only; it asks no one. doc: docs/dev/reference/services.md#nsdu
// Written for mtf-recomp-v2 from switchbrew's "Sockets services" page (nsd:u 11 GetEnvironmentIdentifier: a 8-byte
// string out; 21 ResolveEx: a 0x100-byte Fqdn in, a 0x100-byte Fqdn out and a u32 result); no code copied.
#include <string.h>

#include "base/log.h"
#include "base/result.h"
#include "memory/mem.h"
#include "services.h"

#define ENV_SIZE 8       // nn::nsd::EnvironmentIdentifier
#define FQDN_SIZE 0x100  // nn::nsd::Fqdn
// A retail console is in the "lp1" environment (the string switchbrew shows in NIM's user agent and in the
// Nintendo domain names); the development ones are "dd1", "sd1" and the like. doc: services.md#nsdu
#define ENVIRONMENT "lp1"

// 11 GetEnvironmentIdentifier() with one output buffer of 8 bytes: "lp1" and NULs.
static void get_environment_identifier(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    IpcBuf b = ipc_out_buffer(rq, 0);
    if (b.size != ENV_SIZE || !mem_guest_ok(b.addr, b.size, 1)) {
        rs->result = R_INVALID_SIZE;
        return;
    }
    char id[ENV_SIZE] = ENVIRONMENT;
    memcpy((void *)(uintptr_t)b.addr, id, sizeof id);
}

// 21 ResolveEx(Fqdn in) -> Fqdn out, u32 inner result: every "%" of the name is replaced by the environment's
// identifier, and nothing else changes. The console also maps names through a settings file of its own (the
// "nsd" save), which this host does not have: a name with no "%" comes back as it was (a difference: docs
// services.md#nsdu). The inner result is 0 (success).
static void resolve_ex(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    IpcBuf in = ipc_in_buffer(rq, 0), out = ipc_out_buffer(rq, 0);
    if (in.size != FQDN_SIZE || out.size != FQDN_SIZE || !mem_guest_ok(in.addr, in.size, 0) ||
        !mem_guest_ok(out.addr, out.size, 1)) {
        rs->result = R_INVALID_SIZE;
        return;
    }
    const char *src = (const char *)(uintptr_t)in.addr;
    char name[FQDN_SIZE] = {0};
    size_t n = 0;
    int terminated = 0;
    for (size_t i = 0; i < FQDN_SIZE; i++) {
        if (!src[i]) {
            terminated = 1;
            break;
        }
        if (src[i] == '%') {
            if (n + strlen(ENVIRONMENT) >= FQDN_SIZE) break;
            memcpy(name + n, ENVIRONMENT, strlen(ENVIRONMENT));
            n += strlen(ENVIRONMENT);
        } else {
            if (n + 1 >= FQDN_SIZE) break;
            name[n++] = src[i];
        }
    }
    if (!terminated) {   // the name does not fit with its NUL: the console's code for it is not known here
        rs->result = R_INVALID_SIZE;
        return;
    }
    memcpy((void *)(uintptr_t)out.addr, name, FQDN_SIZE);
    uint32_t inner = 0;
    IPC_OUT(rs, inner);
}

static const IpcCommand CMDS[] = {
    {11, "GetEnvironmentIdentifier", get_environment_identifier},
    {21, "ResolveEx", resolve_ex},
};
static const IpcInterface SERVICE = {"nsd:u (nn::nsd::detail::IManager)", CMDS, COUNT(CMDS), 0, 0, NULL};

IpcObject *nsd_u_new(void) { return ipc_object_new(&SERVICE, NULL); }
