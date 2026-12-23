// Self-tests of IPC: the "sm:" port over TIPC, a service session over CMIF, control requests, a domain.
// doc: docs/dev/reference/services.md#how-to-test-it
#include <string.h>

#include "base/result.h"
#include "ipc/ipc.h"
#include "kernel/kernel.h"
#include "memory/mem.h"
#include "selftest.h"

#define SFCI 0x49434653u
#define SFCO 0x4f434653u

// a test service: command 1 adds two words, command 2 returns a new object of the same interface
static void cmd_add(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    uint32_t a = 0, b = 0;
    ipc_in(rq, &a, 0, 4);
    ipc_in(rq, &b, 4, 4);
    uint32_t s = a + b;
    IPC_OUT(rs, s);
}
static void cmd_open(IpcObject *self, const IpcRequest *rq, IpcResponse *rs);
static const IpcCommand CMDS[] = {{1, "Add", cmd_add}, {2, "Open", cmd_open}};
static const IpcInterface TEST = {"selftest", CMDS, 2, 0, 0, NULL};
static void cmd_open(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    (void)rq;
    ipc_object_return(rs, ipc_object_new(&TEST, NULL));
}
static IpcObject *create(void) { return ipc_object_new(&TEST, NULL); }

static uint32_t *msg(Cpu *c) {
    memset((void *)(uintptr_t)c->tpidrro, 0, 0x100);
    return (uint32_t *)(uintptr_t)c->tpidrro;
}

static void t_ipc(Cpu *c) {
    uint64_t name = st_alloc(0x1000);
    memcpy((void *)(uintptr_t)name, "sm:", 4);
    CHECK_EQ(st_svc(c, 0x1F, 2, (uint64_t)0, name), 0);   // ConnectToNamedPort
    uint32_t sm = (uint32_t)c->x[1];
    int configured = kern_ipc_yield_on();
    uint64_t n, before, after;
    kern_ipc_counts(&n, &before);
    kern_ipc_unpacking(1);
    // TIPC RegisterClient (type 16 + 0), with the process id
    uint32_t *w = msg(c);
    w[0] = 16;
    w[1] = 2 | 1u << 31;
    w[2] = 1;   // send pid
    CHECK_EQ(st_svc(c, 0x21, 1, (uint64_t)sm), 0);
    kern_ipc_unpacking(0);
    kern_ipc_counts(&n, &after);
    CHECK_EQ(after - before, 1);
    CHECK_EQ(kern_ipc_yield_on(), configured);
    CHECK_EQ(w[2], 0);   // the result: the first raw word (the reply has no special header)
    // TIPC GetServiceHandle (type 16 + 1): the name as a u64
    w = msg(c);
    w[0] = 17;
    w[1] = 2;
    memcpy(&w[2], "selftest", 8);
    CHECK_EQ(st_svc(c, 0x21, 1, (uint64_t)sm), 0);
    kern_ipc_counts(&n, &before);
    CHECK_EQ(before - after, (uint64_t)configured);
    CHECK_EQ(w[1] >> 31, 1);           // a special header: one move handle
    CHECK_EQ((w[2] >> 5) & 15, 1);
    uint32_t svc = w[3];
    CHECK_EQ(w[4], 0);                  // the result
    // An invalid name still gets the fixed move slot. The SDK reads the error after that slot.
    w = msg(c);
    w[0] = 17;
    w[1] = 2;
    w[2] = w[3] = 0;
    CHECK_EQ(st_svc(c, 0x21, 1, (uint64_t)sm), 0);
    CHECK_EQ(w[2], 0x20);
    CHECK_EQ(w[3], 0);
    CHECK_EQ(w[4], 0x15 | 6 << 9);
    // CMIF request (type 4): Add(2, 3)
    w = msg(c);
    w[0] = 4;
    w[1] = 8;   // 16 bytes of padding room + SFCI header + 2 words, in words
    uint32_t *d = (uint32_t *)(((uintptr_t)&w[2] + 15) & ~(uintptr_t)15);
    d[0] = SFCI;
    d[2] = 1;
    d[4] = 2;
    d[5] = 3;
    CHECK_EQ(st_svc(c, 0x21, 1, (uint64_t)svc), 0);
    d = (uint32_t *)(((uintptr_t)&w[2] + 15) & ~(uintptr_t)15);
    CHECK_EQ(d[0], SFCO);
    CHECK_EQ(d[2], 0);
    CHECK_EQ(d[4], 5);
    // control: QueryPointerBufferSize (type 5, command 3)
    w = msg(c);
    w[0] = 5;
    w[1] = 8;
    d = (uint32_t *)(((uintptr_t)&w[2] + 15) & ~(uintptr_t)15);
    d[0] = SFCI;
    d[2] = 3;
    CHECK_EQ(st_svc(c, 0x21, 1, (uint64_t)svc), 0);
    CHECK_EQ(d[0], SFCO);
    CHECK_EQ(d[2], 0);
    // Open (command 2) outside a domain: the new object comes back as a move handle
    w = msg(c);
    w[0] = 4;
    w[1] = 8;
    d = (uint32_t *)(((uintptr_t)&w[2] + 15) & ~(uintptr_t)15);
    d[0] = SFCI;
    d[2] = 2;
    CHECK_EQ(st_svc(c, 0x21, 1, (uint64_t)svc), 0);
    CHECK_EQ(w[1] >> 31, 1);
    uint32_t sub = w[3];
    CHECK(sub != 0 && sub != svc);
    // ConvertCurrentObjectToDomain (control 0): the session's object becomes domain object 1
    w = msg(c);
    w[0] = 5;
    w[1] = 8;
    d = (uint32_t *)(((uintptr_t)&w[2] + 15) & ~(uintptr_t)15);
    d[0] = SFCI;
    d[2] = 0;
    CHECK_EQ(st_svc(c, 0x21, 1, (uint64_t)sub), 0);
    CHECK_EQ(d[4], 1);
    // a domain request to object 1: Add(40, 2)
    w = msg(c);
    w[0] = 4;
    w[1] = 12;
    d = (uint32_t *)(((uintptr_t)&w[2] + 15) & ~(uintptr_t)15);
    d[0] = 1 | 0 << 8 | 24u << 16;   // type 1 (request), no objects, 24 bytes of data
    d[1] = 1;                        // object id
    d[4] = SFCI;
    d[6] = 1;
    d[8] = 40;
    d[9] = 2;
    CHECK_EQ(st_svc(c, 0x21, 1, (uint64_t)sub), 0);
    d = (uint32_t *)(((uintptr_t)&w[2] + 15) & ~(uintptr_t)15);
    CHECK_EQ(d[0], 0);         // no objects out
    CHECK_EQ(d[4], SFCO);
    CHECK_EQ(d[6], 0);
    CHECK_EQ(d[8], 42);
    // a domain Open: the new object is a domain id after the output
    w = msg(c);
    w[0] = 4;
    w[1] = 12;
    d = (uint32_t *)(((uintptr_t)&w[2] + 15) & ~(uintptr_t)15);
    d[0] = 1 | 16u << 16;
    d[1] = 1;
    d[4] = SFCI;
    d[6] = 2;
    CHECK_EQ(st_svc(c, 0x21, 1, (uint64_t)sub), 0);
    d = (uint32_t *)(((uintptr_t)&w[2] + 15) & ~(uintptr_t)15);
    CHECK_EQ(d[0], 1);         // one object out
    CHECK_EQ(d[6], 0);
    CHECK_EQ(d[8], 2);         // its id, right after the (empty) output
    // CloneCurrentObject (control 2) on the domain session: a new session, as a move handle (never a domain id),
    // that shares the domain: object 2, made through `sub`, answers through the clone
    w = msg(c);
    w[0] = 5;
    w[1] = 8;
    d = (uint32_t *)(((uintptr_t)&w[2] + 15) & ~(uintptr_t)15);
    d[0] = SFCI;
    d[2] = 2;
    CHECK_EQ(st_svc(c, 0x21, 1, (uint64_t)sub), 0);
    CHECK_EQ(w[1] >> 31, 1);
    CHECK_EQ((w[2] >> 5) & 15, 1);   // one move handle
    uint32_t clone = w[3];
    CHECK(clone != 0 && clone != sub);
    w = msg(c);
    w[0] = 4;
    w[1] = 12;
    d = (uint32_t *)(((uintptr_t)&w[2] + 15) & ~(uintptr_t)15);
    d[0] = 1 | 24u << 16;
    d[1] = 2;
    d[4] = SFCI;
    d[6] = 1;
    d[8] = 7;
    d[9] = 8;
    CHECK_EQ(st_svc(c, 0x21, 1, (uint64_t)clone), 0);
    d = (uint32_t *)(((uintptr_t)&w[2] + 15) & ~(uintptr_t)15);
    CHECK_EQ(d[4], SFCO);
    CHECK_EQ(d[6], 0);
    CHECK_EQ(d[8], 15);
    CHECK_EQ(st_svc(c, 0x16, 1, (uint64_t)clone), 0);
    // the domain outlives the clone
    w = msg(c);
    w[0] = 4;
    w[1] = 12;
    d = (uint32_t *)(((uintptr_t)&w[2] + 15) & ~(uintptr_t)15);
    d[0] = 1 | 24u << 16;
    d[1] = 1;
    d[4] = SFCI;
    d[6] = 1;
    d[8] = 1;
    d[9] = 1;
    CHECK_EQ(st_svc(c, 0x21, 1, (uint64_t)sub), 0);
    d = (uint32_t *)(((uintptr_t)&w[2] + 15) & ~(uintptr_t)15);
    CHECK_EQ(d[8], 2);
    CHECK_EQ(st_svc(c, 0x16, 1, (uint64_t)sub), 0);
    // SendSyncRequestWithUserBuffer: the same Add, from a page of the caller's instead of the TLS
    uint32_t *u = (uint32_t *)(uintptr_t)st_alloc(0x1000);
    u[0] = 4;
    u[1] = 8 + 2;
    d = (uint32_t *)(((uintptr_t)&u[2] + 15) & ~(uintptr_t)15);
    d[0] = SFCI;
    d[2] = 1;
    d[4] = 20;
    d[5] = 22;
    CHECK_EQ(st_svc(c, 0x22, 3, (uint64_t)(uintptr_t)u, (uint64_t)0x1000, (uint64_t)svc), 0);
    CHECK_EQ(d[0], SFCO);
    CHECK_EQ(d[4], 42);
    CHECK_EQ(st_svc(c, 0x22, 3, (uint64_t)(uintptr_t)u + 0x10, (uint64_t)0x1000, (uint64_t)svc), R_INVALID_ADDRESS);
    CHECK_EQ(st_svc(c, 0x22, 3, (uint64_t)(uintptr_t)u, (uint64_t)0x100, (uint64_t)svc), R_INVALID_SIZE);
    CHECK_EQ(st_svc(c, 0x16, 1, (uint64_t)svc), 0);
    CHECK_EQ(st_svc(c, 0x16, 1, (uint64_t)sm), 0);
}

// ---- the services the boot reaches, through sm as the SDK calls them

// The raw data of a message (after the special header, its process id and handles, and the buffer descriptors).
static uint32_t *raw_of(uint32_t *w) {
    unsigned i = 2;
    if (w[1] >> 31) {
        uint32_t s = w[2];
        i = 3 + (s & 1 ? 2 : 0) + ((s >> 1) & 15) + ((s >> 5) & 15);
    }
    i += 2 * ((w[0] >> 16) & 15) + 3 * (((w[0] >> 20) & 15) + ((w[0] >> 24) & 15) + ((w[0] >> 28) & 15));
    return (uint32_t *)(((uintptr_t)&w[i] + 15) & ~(uintptr_t)15);
}

static uint32_t service(Cpu *c, const char *name) {
    uint64_t port = st_alloc(0x1000);
    memcpy((void *)(uintptr_t)port, "sm:", 4);
    CHECK_EQ(st_svc(c, 0x1F, 2, (uint64_t)0, port), 0);
    uint32_t sm = (uint32_t)c->x[1];
    uint32_t *w = msg(c);
    w[0] = 17;
    w[1] = 2;
    strncpy((char *)&w[2], name, 8);
    CHECK_EQ(st_svc(c, 0x21, 1, (uint64_t)sm), 0);
    uint32_t h = w[1] >> 31 ? w[3] : 0;
    CHECK_EQ(st_svc(c, 0x16, 1, (uint64_t)sm), 0);
    return h;
}

// A CMIF request: command cmd with n words of input, the process id when send_pid; returns its raw reply.
static uint32_t *request(Cpu *c, uint32_t h, uint32_t cmd, const uint32_t *in, int n, int send_pid) {
    uint32_t *w = msg(c);
    w[0] = 4;
    w[1] = 8 + (uint32_t)n;
    if (send_pid) {
        w[1] |= 1u << 31;
        w[2] = 1;
    }
    uint32_t *d = raw_of(w);
    d[0] = SFCI;
    d[2] = cmd;
    for (int i = 0; i < n; i++) d[4 + i] = in[i];
    CHECK_EQ(st_svc(c, 0x21, 1, (uint64_t)h), 0);
    return raw_of(w);
}

// time:u: GetSharedMemoryNativeHandle and the clocks in the page, read where this SDK reads them
static void t_time(Cpu *c) {
    uint32_t h = service(c, "time:u");
    CHECK(h != 0);
    uint32_t *d = request(c, h, 20, NULL, 0, 0);
    uint32_t *w = (uint32_t *)(uintptr_t)c->tpidrro;
    CHECK_EQ(d[0], SFCO);
    CHECK_EQ(d[2], 0);
    CHECK_EQ((w[2] >> 1) & 15, 1);   // one copy handle
    uint32_t shm = w[3];
    uint64_t a = mem_region("stack").base + 0x800000;
    CHECK_EQ(st_svc(c, 0x13, 4, (uint64_t)shm, a, (uint64_t)0x1000, (uint64_t)MEM_PERM_R), 0);
    const uint8_t *p = (const uint8_t *)(uintptr_t)a;
    int64_t offset;
    memcpy(&offset, p + 0x40, 8);   // user system clock, copy 0: its offset (s since 1970 at steady time 0)
    CHECK(offset > 1700000000ll);
    CHECK(!memcmp(p + 0x40 + 0x10, p + 0xD8 + 0x28, 16));   // the user clock's time point is on the steady clock
    uint8_t zero_ctx[0x20] = {0};
    CHECK(!memcmp(p + 0x88, zero_ctx, 0x20));                // the network clock was never set: a zero context
    CHECK_EQ(p[0xCC], 1);                                     // automatic correction on
    uint8_t zero[16] = {0};
    CHECK(memcmp(p + 0xD8 + 0x28, zero, 16) != 0);           // the steady clock's source id is set
    CHECK_EQ(st_svc(c, 0x14, 3, (uint64_t)shm, a, (uint64_t)0x1000), 0);
    CHECK_EQ(st_svc(c, 0x16, 1, (uint64_t)shm), 0);
    CHECK_EQ(st_svc(c, 0x16, 1, (uint64_t)h), 0);
}

// pctl: the factory wants the caller's process id; the service it hands out initializes
static void t_pctl(Cpu *c) {
    uint32_t h = service(c, "pctl");
    CHECK(h != 0);
    uint32_t in[2] = {0, 0};
    uint32_t *d = request(c, h, 1, in, 2, 1);   // CreateServiceWithoutInitialize(u64 reserved, pid)
    uint32_t *w = (uint32_t *)(uintptr_t)c->tpidrro;
    CHECK_EQ(d[2], 0);
    CHECK_EQ((w[2] >> 5) & 15, 1);   // the service, as a move handle
    uint32_t s = w[3];
    d = request(c, s, 1, NULL, 0, 0);   // Initialize
    CHECK_EQ(d[2], 0);
    d = request(c, h, 1, in, 2, 0);     // without the process id: refused
    CHECK(d[2] != 0);
    CHECK_EQ(st_svc(c, 0x16, 1, (uint64_t)s), 0);
    CHECK_EQ(st_svc(c, 0x16, 1, (uint64_t)h), 0);
}

static void setup(void) { ipc_service_register("selftest", create); }

const SelfTest st_ipc[] = {
    {"ipc", setup, t_ipc},
    {"ipc-time", NULL, t_time},
    {"ipc-pctl", NULL, t_pctl},
    {NULL, NULL, NULL},
};
