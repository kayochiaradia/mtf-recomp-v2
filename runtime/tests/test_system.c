// Self-test of the small system services (batches of docs/dev/reference/services.md): prepo:u, and the ones that
// follow in this file. Each is driven through its IPC interface as the SDK's client drives it.
// doc: docs/dev/reference/services.md#prepou
#include <stdio.h>
#include <string.h>

#include "base/result.h"
#include "selftest.h"
#include "services/services.h"

#define R_PREPO_INVALID_ARGUMENT R_MODULE(129, 1)

// ---- prepo:u
static IpcRequest report_request(const uint8_t uid[16], uint64_t id, uint64_t id_size, uint64_t rep, uint64_t rep_size,
                                 uint8_t *args) {
    memset(args, 0, 0x18);
    memcpy(args, uid, 16);
    IpcRequest rq = {.in = args, .in_size = 0x18, .send_pid = 1};
    rq.x[0] = (IpcBuf){id, id_size};
    rq.nx = 1;
    rq.a[0] = (IpcBuf){rep, rep_size};
    rq.na = 1;
    return rq;
}

static void t_prepo(Cpu *c) {
    (void)c;
    IpcObject *p = ipc_service_open("prepo:u");
    CHECK(p != NULL);
    if (!p) return;
    const uint8_t *uid = account_user()->uid;
    uint8_t other[16] = {1, 2, 3};
    uint8_t zero[16] = {0};
    uint8_t args[0x18];
    uint64_t id = st_alloc(0x40), rep = st_alloc(0x5000);
    memset((void *)(uintptr_t)rep, 0x81, 0x5000);
    snprintf((char *)(uintptr_t)id, 0x20, "match_end");
    IpcResponse rs;
    uint64_t before = prepo_saved_count();

    IpcRequest rq = report_request(uid, id, 0x20, rep, 0x100, args);
    CHECK_EQ(st_call(p, 10105, &rq, &rs), 0);            // a valid report is accepted ...
    CHECK_EQ(prepo_saved_count(), before + 1);
    CHECK(!strcmp(prepo_last_event(), "match_end"));
    CHECK_EQ(rs.out_size, 0);                            // ... with nothing in the reply
    rq = report_request(uid, id, 0x20, rep, 0x4000, args);
    CHECK_EQ(st_call(p, 10105, &rq, &rs), 0);            // the largest report

    rq = report_request(uid, id, 0x20, rep, 0x4001, args);
    CHECK_EQ(st_call(p, 10105, &rq, &rs), R_PREPO_INVALID_ARGUMENT);   // one byte too many
    rq = report_request(uid, id, 0x20, rep, 0, args);
    CHECK_EQ(st_call(p, 10105, &rq, &rs), R_PREPO_INVALID_ARGUMENT);   // an empty report
    rq = report_request(uid, id, 0x21, rep, 0x10, args);
    CHECK_EQ(st_call(p, 10105, &rq, &rs), R_PREPO_INVALID_ARGUMENT);   // an event id buffer too large
    rq = report_request(uid, id, 0, rep, 0x10, args);
    CHECK_EQ(st_call(p, 10105, &rq, &rs), R_PREPO_INVALID_ARGUMENT);
    memset((void *)(uintptr_t)id, 'e', 0x20);            // no NUL inside the buffer
    rq = report_request(uid, id, 0x20, rep, 0x10, args);
    CHECK_EQ(st_call(p, 10105, &rq, &rs), R_PREPO_INVALID_ARGUMENT);
    memset((void *)(uintptr_t)id, 0, 0x20);              // an empty event id
    rq = report_request(uid, id, 0x20, rep, 0x10, args);
    CHECK_EQ(st_call(p, 10105, &rq, &rs), R_PREPO_INVALID_ARGUMENT);
    snprintf((char *)(uintptr_t)id, 0x20, "x");
    rq = report_request(other, id, 0x20, rep, 0x10, args);
    CHECK_EQ(st_call(p, 10105, &rq, &rs), R_PREPO_INVALID_ARGUMENT);   // a user the console does not have
    rq = report_request(zero, id, 0x20, rep, 0x10, args);
    CHECK_EQ(st_call(p, 10105, &rq, &rs), R_PREPO_INVALID_ARGUMENT);
    rq = report_request(uid, id, 0x20, rep, 0x10, args);
    rq.nx = 0;                                           // a request without the event id buffer
    CHECK_EQ(st_call(p, 10105, &rq, &rs), R_PREPO_INVALID_ARGUMENT);
    rq = report_request(uid, id, 0x20, rep, 0x10, args);
    rq.send_pid = 0;
    CHECK_EQ(st_call(p, 10105, &rq, &rs), R_INVALID_HANDLE);           // the process id travels with it
    rq = report_request(uid, id, 0x20, rep, 0x10, args);
    rq.in_size = 8;
    CHECK_EQ(st_call(p, 10105, &rq, &rs), R_INVALID_SIZE);
    rq = report_request(uid, id, 0x20, 0x10, 0x10, args);              // a report that is not guest memory
    CHECK_EQ(st_call(p, 10105, &rq, &rs), R_PREPO_INVALID_ARGUMENT);
    CHECK_EQ(prepo_saved_count(), before + 2);           // only the two valid ones were counted
}

const SelfTest st_system[] = {
    {"services-prepo", NULL, t_prepo},
    {NULL, NULL, NULL},
};
