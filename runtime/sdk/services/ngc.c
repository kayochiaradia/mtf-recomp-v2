// Name checking for local rooms. No system dictionary is installed on this PC.
// doc: docs/dev/reference/network.md#local-sockets
#include <string.h>
#include "memory/mem.h"
#include "services.h"

static void name_filter(IpcObject *o, const IpcRequest *q, IpcResponse *s) {
    uint32_t matches = 0;
    if (q->cmd) {
        IpcBuf input = ipc_in_buffer(q, 0);
        if (q->in_size < 24 || input.size > 0x10000) { s->result = R_INVALID_SIZE; return; }
        if (input.size && !mem_guest_ok(input.addr, input.size, 0)) { s->result = R_INVALID_ADDRESS; return; }
        if (q->cmd == 2 && input.size) {
            const void *src = (const void *)(uintptr_t)input.addr;
            if (ipc_out_buffer(q, 0).size < input.size ||
                ipc_write_out(q, s, 0, src, input.size) != input.size) {
                s->result = R_INVALID_SIZE;
                return;
            }
        }
    }
    IPC_OUT(s, matches);
}

static const IpcCommand COMMANDS[] = {
    {0, "GetContentVersion", name_filter}, {1, "Check", name_filter}, {2, "Mask", name_filter},
};
static const IpcInterface SERVICE = {"nn::ngc::detail::IService", COMMANDS, COUNT(COMMANDS), 0, 0, NULL};
IpcObject *ngc_u_new(void) { return ipc_object_new(&SERVICE, NULL); }
