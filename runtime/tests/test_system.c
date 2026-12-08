// Self-test of the small system services (batches of docs/dev/reference/services.md): prepo:u, and the ones that
// follow in this file. Each is driven through its IPC interface as the SDK's client drives it.
// doc: docs/dev/reference/services.md#prepou
#include <stdio.h>
#include <string.h>

#include "base/result.h"
#include "memory/mem.h"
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


// ---- csrng
static void t_csrng(Cpu *c) {
    (void)c;
    IpcObject *r = ipc_service_open("csrng");
    CHECK(r != NULL);
    if (!r) return;
    uint64_t a = st_alloc(0x4000), b = st_alloc(0x4000);
    IpcResponse rs;
    IpcRequest rq = {.b = {{a, 0x3000}}, .nb = 1};   // larger than one chunk of the platform call
    CHECK_EQ(st_call(r, 0, &rq, &rs), 0);
    rq.b[0] = (IpcBuf){b, 0x3000};
    CHECK_EQ(st_call(r, 0, &rq, &rs), 0);
    const uint8_t *pa = (const uint8_t *)(uintptr_t)a, *pb = (const uint8_t *)(uintptr_t)b;
    CHECK(memcmp(pa, pb, 0x3000) != 0);              // two requests give different bytes
    int zeros = 0;
    for (int i = 0; i < 0x3000; i++) zeros += pa[i] == 0;
    CHECK(zeros < 0x3000 / 16);                       // about 1/256 of them are zero in random data
    CHECK_EQ(pa[0x3000], 0);                          // nothing past the buffer's size is written
    rq.b[0] = (IpcBuf){a, 0};
    CHECK_EQ(st_call(r, 0, &rq, &rs), 0);             // an empty buffer: success, nothing to do
    rq.b[0] = (IpcBuf){a, 5};
    memset((void *)(uintptr_t)a, 0, 16);
    CHECK_EQ(st_call(r, 0, &rq, &rs), 0);             // a size that is not a multiple of anything
    CHECK_EQ(pa[5], 0);
    rq.b[0] = (IpcBuf){0x10, 16};
    CHECK_EQ(st_call(r, 0, &rq, &rs), R_INVALID_ADDRESS);   // not guest memory
    ipc_object_unref(r);
}

// ---- ectx:aw
static void t_ectx(Cpu *c) {
    (void)c;
    IpcObject *w = ipc_service_open("ectx:aw");
    CHECK(w != NULL);
    if (!w) return;
    IpcRequest rq = {0};
    IpcResponse rs;
    CHECK_EQ(st_call(w, 0, &rq, &rs), 0);             // CreateContextRegistrar
    CHECK_EQ(rs.nobjects, 1);
    IpcObject *reg = rs.nobjects ? rs.objects[0] : NULL;
    if (reg) {
        uint32_t result = 0x1a0b;
        uint64_t ctx = st_alloc(0x2000);
        uint64_t before = ectx_completed_count();
        IpcRequest cq = {.in = (const uint8_t *)&result, .in_size = 4, .a = {{ctx, 0x1800}}, .na = 1};
        CHECK_EQ(st_call(reg, 0, &cq, &rs), 0);       // Complete with a context of N bytes
        CHECK_EQ(rs.out_size, 0);
        cq.a[0].size = 0;
        CHECK_EQ(st_call(reg, 0, &cq, &rs), 0);       // and with none
        cq.na = 0;
        CHECK_EQ(st_call(reg, 0, &cq, &rs), 0);
        CHECK_EQ(ectx_completed_count(), before + 3);
        ipc_object_unref(reg);
    }
    ipc_object_unref(w);
}

// ---- nsd:u
static void t_nsd(Cpu *c) {
    (void)c;
    IpcObject *n = ipc_service_open("nsd:u");
    CHECK(n != NULL);
    if (!n) return;
    IpcResponse rs;
    uint64_t env = st_alloc(0x10), in = st_alloc(0x200), out = st_alloc(0x200);
    IpcRequest rq = {.b = {{env, 8}}, .nb = 1};
    CHECK_EQ(st_call(n, 11, &rq, &rs), 0);            // GetEnvironmentIdentifier
    static const char lp1[8] = {'l', 'p', '1'};
    CHECK(!memcmp((void *)(uintptr_t)env, lp1, 8));
    rq.b[0].size = 4;
    CHECK_EQ(st_call(n, 11, &rq, &rs), R_INVALID_SIZE);   // the identifier is 8 bytes

    char *src = (char *)(uintptr_t)in;
    const char *dst = (const char *)(uintptr_t)out;
    IpcRequest rr = {.a = {{in, 0x100}}, .na = 1, .b = {{out, 0x100}}, .nb = 1};
    snprintf(src, 0x100, "api.%%.example.com");
    CHECK_EQ(st_call(n, 21, &rr, &rs), 0);            // ResolveEx: "%" becomes the environment
    CHECK(!strcmp(dst, "api.lp1.example.com"));
    CHECK_EQ(rs.out_size, 4);
    CHECK_EQ(rs.out[0] | rs.out[1] | rs.out[2] | rs.out[3], 0);   // inner result 0
    snprintf(src, 0x100, "%%-%%");
    CHECK_EQ(st_call(n, 21, &rr, &rs), 0);            // every "%"
    CHECK(!strcmp(dst, "lp1-lp1"));
    snprintf(src, 0x100, "plain.example.com");
    CHECK_EQ(st_call(n, 21, &rr, &rs), 0);            // no "%": unchanged
    CHECK(!strcmp(dst, "plain.example.com"));
    CHECK_EQ(dst[0x80], 0);                           // the rest of the output is zero
    src[0] = 0;
    CHECK_EQ(st_call(n, 21, &rr, &rs), 0);            // an empty name
    CHECK_EQ(dst[0], 0);
    memset(src, 'a', 0x100);                          // no NUL inside the 0x100 bytes
    CHECK_EQ(st_call(n, 21, &rr, &rs), R_INVALID_SIZE);
    memset(src, '%', 0xfe);                          // expands past the end
    src[0xfe] = 0;
    CHECK_EQ(st_call(n, 21, &rr, &rs), R_INVALID_SIZE);
    snprintf(src, 0x100, "a.%%");
    rr.b[0].size = 0x80;                              // a buffer of the wrong size
    CHECK_EQ(st_call(n, 21, &rr, &rs), R_INVALID_SIZE);
    rr.b[0].size = 0x100;
    rr.na = 0;
    CHECK_EQ(st_call(n, 21, &rr, &rs), R_INVALID_SIZE);
    ipc_object_unref(n);
}

// ---- time:u: the user and network system clocks
static void t_time_clocks(Cpu *c) {
    (void)c;
    IpcObject *t = ipc_service_open("time:u");
    CHECK(t != NULL);
    if (!t) return;
    IpcRequest rq = {0};
    IpcResponse rs;
    CHECK_EQ(st_call(t, 200, &rq, &rs), 0);           // the network clock is not accurate: never set
    CHECK_EQ(rs.out_size, 1);
    CHECK_EQ(rs.out[0], 0);

    CHECK_EQ(st_call(t, 0, &rq, &rs), 0);             // GetStandardUserSystemClock
    IpcObject *user = rs.nobjects ? rs.objects[0] : NULL;
    CHECK_EQ(st_call(t, 1, &rq, &rs), 0);             // GetStandardNetworkSystemClock
    IpcObject *net = rs.nobjects ? rs.objects[0] : NULL;
    CHECK(user && net);
    if (user && net) {
        CHECK_EQ(st_call(user, 0, &rq, &rs), 0);      // the user clock runs on the computer's wall clock
        int64_t now = 0;
        memcpy(&now, rs.out, 8);
        CHECK_EQ(rs.out_size, 8);
        CHECK(now > 1700000000ll && now < 4000000000ll);
        CHECK_EQ(st_call(net, 0, &rq, &rs), R_MODULE(116, 103));   // the network clock was never set
        CHECK_EQ(rs.out_size, 0);
        CHECK_EQ(st_call(user, 2, &rq, &rs), 0);      // the contexts: the user's names the steady clock, ...
        static const uint8_t zero[0x20] = {0};
        CHECK_EQ(rs.out_size, 0x20);
        CHECK(memcmp(rs.out, zero, 0x20) != 0);
        CHECK_EQ(st_call(net, 2, &rq, &rs), 0);       // ... the network's is empty
        CHECK(!memcmp(rs.out, zero, 0x20));
    }
    if (user) ipc_object_unref(user);
    if (net) ipc_object_unref(net);
    ipc_object_unref(t);
}

const SelfTest st_system[] = {
    {"services-prepo", NULL, t_prepo},
    {"services-csrng", NULL, t_csrng},
    {"services-ectx", NULL, t_ectx},
    {"services-nsd", NULL, t_nsd},
    {"services-time-clocks", NULL, t_time_clocks},
    {NULL, NULL, NULL},
};
