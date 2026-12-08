// prepo:u: play reports (nn::prepo::detail::ipc::IPrepoService). The game's PlayReport::Save sends one report per
// call (command 10105, SaveReportWithUser). The console keeps it locally until it can send it to Nintendo with the
// player's consent. This host has no such upload: a report is checked as the console checks it, counted, and then
// dropped. Nothing is written to disk, nothing leaves the process (decision 0004's rule for telemetry: the answer is
// the console's, without the side that talks to a server).
// doc: docs/dev/reference/services.md#prepou
// Written for mtf-recomp-v2 from switchbrew's "BCAT / prepo" page (command id, arguments) and the SDK client's own
// code (which buffers PlayReport::Save sends); no code copied.
#include <string.h>

#include "base/log.h"
#include "base/result.h"
#include "dispatch.h"
#include "memory/mem.h"
#include "services.h"

#define R_PREPO_INVALID_ARGUMENT R_MODULE(129, 1)   // an assumption: docs/dev/reference/services.md#prepou

#define EVENT_ID_BUFFER 0x20         // the event id, a NUL-terminated string in a pointer (X) buffer
#define REPORT_MAX 0x4000            // the report, in a map alias (A) buffer (PlayReport::BufferSizeMax, assumed)

static uint64_t g_saved;               // reports accepted since the process started
static char g_last_event[EVENT_ID_BUFFER];

uint64_t prepo_saved_count(void) { return g_saved; }
const char *prepo_last_event(void) { return g_last_event; }

// 10105 SaveReportWithUser(Uid, u64 reserved) with the event id (X) and the report (A); the client's process id goes
// with it. doc: docs/dev/reference/services.md#prepou
static void save_report_with_user(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    uint8_t uid[16];
    if (!rq->send_pid) {
        rs->result = R_INVALID_HANDLE;
        return;
    }
    if (!ipc_in(rq, uid, 0, 16) || rq->in_size < 0x18) {
        rs->result = R_INVALID_SIZE;
        return;
    }
    if (rq->nx < 1 || rq->na < 1) {
        rs->result = R_PREPO_INVALID_ARGUMENT;
        return;
    }
    IpcBuf id = rq->x[0], rep = rq->a[0];
    // The event id is a string of 1 to 31 characters; the report is 1 to REPORT_MAX bytes. Both are the client's own
    // memory: reading is the only thing done with them.
    if (!id.size || id.size > EVENT_ID_BUFFER || !rep.size || rep.size > REPORT_MAX ||
        !mem_guest_ok(id.addr, id.size, 0) || !mem_guest_ok(rep.addr, rep.size, 0)) {
        rs->result = R_PREPO_INVALID_ARGUMENT;
        return;
    }
    char ev[EVENT_ID_BUFFER + 1];
    memcpy(ev, (const void *)(uintptr_t)id.addr, id.size);
    ev[id.size] = 0;
    if (!ev[0] || strlen(ev) == id.size) {   // empty, or no NUL inside the buffer
        rs->result = R_PREPO_INVALID_ARGUMENT;
        return;
    }
    if (!account_is_user(uid)) {   // the console files a report under a user it knows
        rs->result = R_PREPO_INVALID_ARGUMENT;
        return;
    }
    g_saved++;
    memcpy(g_last_event, ev, sizeof g_last_event);
    rt_log("prepo: report %s (%llu bytes) accepted and dropped", ev, (unsigned long long)rep.size);
}

static const IpcCommand SERVICE_CMDS[] = {
    {10105, "SaveReportWithUser", save_report_with_user},
};
static const IpcInterface SERVICE = {"prepo:u (nn::prepo::detail::ipc::IPrepoService)", SERVICE_CMDS,
                                     COUNT(SERVICE_CMDS), 0, 0, NULL};

IpcObject *prepo_u_new(void) { return ipc_object_new(&SERVICE, NULL); }
