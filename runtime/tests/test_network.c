// Network IPC tests use a synthetic process and ephemeral loopback ports.
#include <string.h>
#include "selftest.h"
#include "base/cfg.h"
#include "base/log.h"
#include "base/step_settings.h"
#include "platform/plat_socket.h"
#include "services/services.h"

static IpcObject *child(IpcObject *parent, int cmd, IpcRequest *q) {
    IpcResponse s;
    CHECK_EQ(st_call(parent, cmd, q, &s), 0);
    CHECK_EQ(s.nobjects, 1);
    return s.nobjects == 1 ? s.objects[0] : NULL;
}
static uint32_t word(const IpcResponse *s, int i) {
    uint32_t value;
    memcpy(&value, s->out + 4*i, 4);
    return value;
}
static uint32_t wait_event(Cpu *c, uint32_t h) {
    uint64_t ptr = st_alloc(4);
    memcpy((void *)(uintptr_t)ptr, &h, 4);
    return (uint32_t)st_svc(c, 0x18, 4, 0, ptr, 1, 0);
}
static void nifm(Cpu *c) {
    IpcObject *root = ipc_service_open("nifm:u");
    CHECK(root != NULL);
    if (!root) return;
    uint32_t args[4] = {0};
    IpcRequest q = {.in = (uint8_t *)args, .in_size = sizeof args, .send_pid = 1};
    IpcResponse s;
    IpcObject *general = child(root, 5, &q);
    if (!general) return;
    uint64_t ptr = st_alloc(0x1000);
    q.c[0] = (IpcBuf){ptr, 4}; q.nc = 1;
    CHECK_EQ(st_call(general, 1, &q, &s), 0);
    CHECK(*(uint32_t *)(uintptr_t)ptr != 0);
    CHECK_EQ(st_call(general, 21, &q, &s), 0);
    CHECK_EQ(s.out_size, 1);
    CHECK_EQ(s.out[0], 0);
    CHECK_EQ(st_call(general, 22, &q, &s), 0);
    CHECK_EQ(s.out[0], 0);
    for (int i = 0; i < 4; i++) {
        const int cmd[] = {5,12,15,101};
        CHECK_EQ(st_call(general, cmd[i], &q, &s), R_MODULE(110,300));
        CHECK_EQ(s.out_size, 0);
    }
    args[0] = 2;
    IpcObject *req = child(general, 4, &q);
    if (!req) return;
    CHECK_EQ(st_call(req, 9, &q, &s), 0);
    CHECK_EQ(st_call(req, 11, &q, &s), 0);
    CHECK_EQ(st_call(req, 14, &q, &s), 0);
    CHECK_EQ(st_call(req, 2, &q, &s), 0);
    CHECK_EQ(s.ncopy, 2);
    uint32_t a = s.copy[0], b = s.copy[1];
    CHECK_EQ(wait_event(c,a), R_TIMED_OUT);
    CHECK_EQ(st_call(req, 4, &q, &s), 0);
    CHECK_EQ(wait_event(c,a), 0);
    CHECK_EQ(st_call(req, 0, &q, &s), 0);
    CHECK_EQ(word(&s,0), 1);
    CHECK_EQ(st_call(req, 1, &q, &s), R_MODULE(110,300));
    q.b[0] = (IpcBuf){ptr,0x1000}; q.nb = 1;
    CHECK_EQ(st_call(req, 21, &q, &s), 0);
    CHECK_EQ(word(&s,0), 0xe);
    CHECK_EQ(word(&s,2), 64);
    uint32_t *storage = (void *)(uintptr_t)ptr;
    CHECK_EQ(storage[14], R_MODULE(110,300));
    CHECK_EQ(storage[15], UINT32_MAX);
    CHECK_EQ(st_call(req, 3, &q, &s), 0);
    CHECK_EQ(st_call(req, 1, &q, &s), 0);
    ipc_object_unref(req);
    CHECK_EQ(wait_event(c,b), 0); // client still owns a readable handle
    st_svc(c,0x16,1,a); st_svc(c,0x16,1,b);
    IpcObject *scan = child(general, 2, &q);
    if (scan) {
        CHECK_EQ(st_call(scan,3,&q,&s),0);
        uint32_t h = s.copy[0];
        CHECK_EQ(st_call(scan,0,&q,&s),0);
        CHECK_EQ(wait_event(c,h),0);
        CHECK_EQ(st_call(scan,1,&q,&s),0);
        CHECK_EQ(s.out[0],0);
        st_svc(c,0x16,1,h);
        ipc_object_unref(scan);
    }
    ipc_object_unref(general);
    ipc_object_unref(root);
}
static void ntc(Cpu *c) {
    IpcObject *root = ipc_service_open("ntc");
    CHECK(root != NULL);
    if (!root) return;
    uint64_t reserved = 0;
    IpcRequest q = {.in = (uint8_t *)&reserved,.in_size = 8};
    IpcResponse s;
    CHECK_EQ(st_call(root,100,&q,&s),0);
    CHECK_EQ(st_call(root,101,&q,&s),0);
    IpcObject *task = child(root,0,&q);
    if (!task) return;
    CHECK_EQ(st_call(task,1,&q,&s),0);
    uint32_t h = s.copy[0];
    CHECK_EQ(wait_event(c,h),R_TIMED_OUT);
    CHECK_EQ(st_call(task,0,&q,&s),0);
    CHECK_EQ(wait_event(c,h),0);
    CHECK_EQ(st_call(task,2,&q,&s),R_MODULE(116,1000));
    CHECK_EQ(st_call(task,3,&q,&s),0);
    CHECK_EQ(st_call(task,2,&q,&s),R_MODULE(116,1003));
    st_svc(c,0x16,1,h);
    ipc_object_unref(task);
    ipc_object_unref(root);
}
static int bsd_call(IpcObject *b, int cmd, IpcRequest *q) {
    IpcResponse s;
    CHECK_EQ(st_call(b,cmd,q,&s),0);
    CHECK(s.out_size >= 8);
    return word(&s,0) == UINT32_MAX ? -(int)word(&s,1) : (int)word(&s,0);
}
static void sockets(Cpu *c) {
    IpcObject *b = ipc_service_open("bsd:u");
    CHECK(b != NULL);
    if (!b) return;
    int a[4] = {2, 2 | 0x20000000, 17, 0};
    IpcRequest q = {.in = (uint8_t *)a,.in_size = sizeof a,.send_pid = 1};
    IpcResponse s;
    CHECK_EQ(st_call(b,36,&q,&s),0);
    CHECK_EQ(s.out_size,4);
    CHECK_EQ(st_call(b,1,&q,&s),0);
    int rx = bsd_call(b,2,&q), tx = bsd_call(b,2,&q);
    CHECK(rx >= 0 && tx >= 0 && tx != rx);
    if (rx < 0 || tx < 0) return;
    uint64_t address = st_alloc(16), msg = st_alloc(64);
    uint8_t *sa = (void *)(uintptr_t)address;
    memcpy(sa, (uint8_t[]){16,2,0,0,127,0,0,1}, 8);
    q.a[0] = (IpcBuf){address,16}; q.na = 1;
    a[0] = rx; a[1] = 0;
    CHECK_EQ(bsd_call(b,13,&q),0);
    q.b[0] = (IpcBuf){address,16}; q.nb = 1;
    CHECK_EQ(bsd_call(b,16,&q),0);
    CHECK(sa[2] || sa[3]);
    q.b[0] = (IpcBuf){msg,64};
    CHECK_EQ(bsd_call(b,8,&q),-11);
    q.a[1] = q.a[0]; q.na = 2;
    q.a[0] = (IpcBuf){msg,4};
    memcpy((void *)(uintptr_t)msg,"LAN!",4);
    a[0] = tx;
    CHECK_EQ(bsd_call(b,11,&q),4);
    memset((void *)(uintptr_t)msg,0,4);
    a[0] = rx;
    CHECK_EQ(bsd_call(b,9,&q),4);
    CHECK(!memcmp((void *)(uintptr_t)msg,"LAN!",4));
    a[0] = tx;
    memcpy(sa+4,(uint8_t[]){203,0,113,1},4);
    CHECK_EQ(bsd_call(b,11,&q),-101);
    CHECK_EQ(bsd_call(b,26,&q),0);
    CHECK_EQ(bsd_call(b,26,&q),-9);
    a[0] = rx;
    CHECK_EQ(bsd_call(b,26,&q),0);
    // The same socket namespace contains the application's poll wakeup counter.
    memset(a,0,sizeof a); a[0] = 0x800;
    int ev = bsd_call(b,31,&q);
    CHECK(ev >= 0);
    a[0] = ev; q.a[0] = (IpcBuf){msg,8}; q.b[0] = q.a[0];
    uint64_t *value = (void *)(uintptr_t)msg;
    *value = 7;
    CHECK_EQ(bsd_call(b,24,&q),8);
    uint64_t poll = st_alloc(8);
    int32_t p[2] = {ev,1};
    memcpy((void *)(uintptr_t)poll,p,8);
    q.a[0] = (IpcBuf){poll,8}; q.b[0] = q.a[0]; a[0] = 1; a[1] = 0;
    CHECK_EQ(bsd_call(b,6,&q),1);
    CHECK_EQ(((uint16_t *)(uintptr_t)poll)[3],1);
    a[0] = ev; q.b[0] = (IpcBuf){msg,8};
    *value = 0;
    CHECK_EQ(bsd_call(b,25,&q),8);
    CHECK_EQ(*value,7);
    CHECK_EQ(bsd_call(b,25,&q),-11);
    CHECK_EQ(bsd_call(b,26,&q),0);
    ipc_object_unref(b);
}

// One call on an open bsd:u client; the reply is a descriptor or length, or the console's -errno.
static int bsd_do(IpcObject *b, int cmd, const int *args, size_t nargs, IpcBuf in0, IpcBuf in1, IpcBuf out0) {
    int words[8] = {0};
    memcpy(words, args, nargs * sizeof *args);
    IpcRequest q = {.in = (uint8_t *)words, .in_size = 32, .send_pid = 1};
    if (in0.size) q.a[q.na++] = in0;
    if (in1.size) q.a[q.na++] = in1;
    if (out0.size) q.b[q.nb++] = out0;
    return bsd_call(b, cmd, &q);
}
static int tcp_open(IpcObject *b, int nonblock) {
    int a[3] = {2, 1 | (nonblock ? 0x20000000 : 0), 6};
    return bsd_do(b, 2, a, 3, (IpcBuf){0}, (IpcBuf){0}, (IpcBuf){0});
}
static int udp_open(IpcObject *b) {
    int a[3] = {2, 2 | 0x20000000, 17};
    return bsd_do(b, 2, a, 3, (IpcBuf){0}, (IpcBuf){0}, (IpcBuf){0});
}
static int close_fd(IpcObject *b, int fd) { return bsd_do(b, 26, &fd, 1, (IpcBuf){0}, (IpcBuf){0}, (IpcBuf){0}); }
static int bind_lo(IpcObject *b, int fd, uint64_t addr, int port_be_hi, int port_be_lo) {
    uint8_t *sa = (void *)(uintptr_t)addr;
    memcpy(sa, (uint8_t[]){16, 2, (uint8_t)port_be_hi, (uint8_t)port_be_lo, 127, 0, 0, 1}, 8);
    return bsd_do(b, 13, &fd, 1, (IpcBuf){addr, 16}, (IpcBuf){0}, (IpcBuf){0});
}
static int port_of(IpcObject *b, int fd, uint64_t addr) {
    uint8_t *sa = (void *)(uintptr_t)addr;
    int r = bsd_do(b, 16, &fd, 1, (IpcBuf){0}, (IpcBuf){0}, (IpcBuf){addr, 16});
    return r < 0 ? r : sa[2] << 8 | sa[3];
}
// poll one descriptor for the console's event bits (1 in, 4 out); the number of descriptors ready, or -errno
static int poll_one(IpcObject *b, int fd, int events, int ms, uint64_t scratch, int *returned) {
    int32_t entry[2] = {fd, events};
    memcpy((void *)(uintptr_t)scratch, entry, 8);
    int args[2] = {1, ms};
    int r = bsd_do(b, 6, args, 2, (IpcBuf){scratch, 8}, (IpcBuf){0}, (IpcBuf){scratch, 8});
    *returned = ((uint16_t *)(uintptr_t)scratch)[3];
    return r;
}

// The descriptor table, TCP over loopback, poll and select on the same descriptors, and errno translation.
// doc: docs/dev/reference/network.md#local-sockets
static void descriptors(Cpu *c) {
    IpcObject *b = ipc_service_open("bsd:u");
    CHECK(b != NULL);
    if (!b) return;
    int reg[4] = {0};
    IpcRequest rq = {.in = (uint8_t *)reg, .in_size = 16, .send_pid = 1};
    IpcResponse rs;
    CHECK_EQ(st_call(b, 1, &rq, &rs), 0);
    uint64_t addr = st_alloc(16), data = st_alloc(64), scratch = st_alloc(32);
    int ready;

    // a bad descriptor and a closed one answer EBADF; the lowest free number is reused
    CHECK_EQ(close_fd(b, 900), -9);
    int first = udp_open(b), second = udp_open(b);
    CHECK(first >= 0 && second == first + 1);
    CHECK_EQ(close_fd(b, first), 0);
    CHECK_EQ(close_fd(b, first), -9);
    CHECK_EQ(udp_open(b), first);

    // errno translation: an address in use, an unsupported option, an off-link connect
    CHECK_EQ(bind_lo(b, first, addr, 0, 0), 0);
    int port = port_of(b, first, addr);
    CHECK(port > 0);
    CHECK_EQ(bind_lo(b, second, addr, port >> 8, port & 255), -98);
    int opt[3] = {second, 0xffff, 0x7777};
    CHECK_EQ(bsd_do(b, 17, opt, 3, (IpcBuf){0}, (IpcBuf){0}, (IpcBuf){data, 4}), -92);
    int tcp = tcp_open(b, 0);
    memcpy((void *)(uintptr_t)addr, (uint8_t[]){16, 2, 0, 80, 203, 0, 113, 7}, 8);
    CHECK_EQ(bsd_do(b, 14, &tcp, 1, (IpcBuf){addr, 16}, (IpcBuf){0}, (IpcBuf){0}), -101);
    CHECK_EQ(close_fd(b, tcp), 0);
    CHECK_EQ(close_fd(b, second), 0);

    // a refused loopback connect: nothing listens on a port that was just freed
    int dead = tcp_open(b, 0);
    CHECK_EQ(bind_lo(b, dead, addr, 0, 0), 0);
    int dead_port = port_of(b, dead, addr);
    CHECK_EQ(close_fd(b, dead), 0);
    int client = tcp_open(b, 0);
    memcpy((void *)(uintptr_t)addr, (uint8_t[]){16, 2, (uint8_t)(dead_port >> 8), (uint8_t)dead_port, 127, 0, 0, 1}, 8);
    CHECK_EQ(bsd_do(b, 14, &client, 1, (IpcBuf){addr, 16}, (IpcBuf){0}, (IpcBuf){0}), -111);
    CHECK_EQ(close_fd(b, client), 0);

    // TCP: listen, connect without blocking, accept, send, select and poll for the data
    int server = tcp_open(b, 1);
    CHECK_EQ(bind_lo(b, server, addr, 0, 0), 0);
    int listen_args[2] = {server, 4};
    CHECK_EQ(bsd_do(b, 18, listen_args, 2, (IpcBuf){0}, (IpcBuf){0}, (IpcBuf){0}), 0);
    int server_port = port_of(b, server, addr);
    client = tcp_open(b, 1);
    memcpy((void *)(uintptr_t)addr, (uint8_t[]){16, 2, (uint8_t)(server_port >> 8), (uint8_t)server_port, 127, 0, 0, 1}, 8);
    int connected = bsd_do(b, 14, &client, 1, (IpcBuf){addr, 16}, (IpcBuf){0}, (IpcBuf){0});
    CHECK(connected == 0 || connected == -115);
    CHECK_EQ(poll_one(b, server, 1, 5000, scratch, &ready), 1);
    CHECK_EQ(ready & 1, 1);
    int accepted = bsd_do(b, 12, &server, 1, (IpcBuf){0}, (IpcBuf){0}, (IpcBuf){addr, 16});
    CHECK(accepted >= 0);
    CHECK_EQ(poll_one(b, client, 4, 5000, scratch, &ready), 1);
    memcpy((void *)(uintptr_t)data, "ping", 4);
    int send_args[2] = {client, 0};
    CHECK_EQ(bsd_do(b, 10, send_args, 2, (IpcBuf){data, 4}, (IpcBuf){0}, (IpcBuf){0}), 4);
    // select on the accepted descriptor: bit `accepted` of the read set, a 5 s timeout
    int words[8] = {accepted + 1, 0};
    int64_t timeout[2] = {5, 0};
    memcpy(words + 2, timeout, 16);
    uint8_t infinite = 0;
    memcpy((uint8_t *)words + 24, &infinite, 1);
    uint64_t set = st_alloc(256), out = st_alloc(256);
    memset((void *)(uintptr_t)set, 0, 256);
    ((uint8_t *)(uintptr_t)set)[accepted / 8] = (uint8_t)(1u << (accepted % 8));
    IpcRequest sq = {.in = (uint8_t *)words, .in_size = 32, .send_pid = 1};
    sq.a[0] = (IpcBuf){set, 256}; sq.na = 1;
    sq.b[0] = (IpcBuf){out, 256}; sq.nb = 1;
    CHECK_EQ(bsd_call(b, 5, &sq), 1);
    CHECK(((uint8_t *)(uintptr_t)out)[accepted / 8] & (1u << (accepted % 8)));
    memset((void *)(uintptr_t)data, 0, 8);
    int recv_args[2] = {accepted, 0};
    CHECK_EQ(bsd_do(b, 8, recv_args, 2, (IpcBuf){0}, (IpcBuf){0}, (IpcBuf){data, 16}), 4);
    CHECK(!memcmp((void *)(uintptr_t)data, "ping", 4));
    // nothing more to read on a non-blocking descriptor: EAGAIN; poll with no wait returns 0 ready
    CHECK_EQ(bsd_do(b, 8, recv_args, 2, (IpcBuf){0}, (IpcBuf){0}, (IpcBuf){data, 16}), -11);
    CHECK_EQ(poll_one(b, accepted, 1, 0, scratch, &ready), 0);
    // the peer shuts down: the accepted descriptor reads end of stream (0) and polls readable
    int shut[2] = {client, 1};
    CHECK_EQ(bsd_do(b, 22, shut, 2, (IpcBuf){0}, (IpcBuf){0}, (IpcBuf){0}), 0);
    CHECK_EQ(poll_one(b, accepted, 1, 5000, scratch, &ready), 1);
    CHECK_EQ(bsd_do(b, 8, recv_args, 2, (IpcBuf){0}, (IpcBuf){0}, (IpcBuf){data, 16}), 0);
    CHECK_EQ(close_fd(b, accepted), 0);
    CHECK_EQ(close_fd(b, client), 0);
    CHECK_EQ(close_fd(b, server), 0);
    CHECK_EQ(close_fd(b, first), 0);
    // everything closed: a poll of a closed descriptor reports POLLNVAL (32)
    CHECK_EQ(poll_one(b, accepted, 1, 0, scratch, &ready), 1);
    CHECK_EQ(ready, 32);
    ipc_object_unref(b);
}

static void resolver(Cpu *c) {
    IpcObject *r = ipc_service_open("sfdnsres");
    CHECK(r != NULL);
    if (!r) return;
    uint64_t name = st_alloc(24), port = st_alloc(4), buf = st_alloc(128);
    strcpy((char *)(uintptr_t)name,"localhost");
    strcpy((char *)(uintptr_t)port,"443");
    IpcRequest q = {.a = {{name,10},{port,4}},.na = 2,.b = {{buf,128}},.nb = 1,.send_pid = 1};
    IpcResponse s;
    for (int cmd = 6; cmd <= 12; cmd += 6) {
        CHECK_EQ(st_call(r,cmd,&q,&s),0);
        CHECK_EQ(word(&s,cmd == 6 ? 2 : 0),86);
        CHECK_EQ(word(&s,1),0);
        uint8_t *p = (void *)(uintptr_t)buf;
        CHECK(!memcmp(p,(uint8_t[]){0xbe,0xef,0xca,0xfe},4));
        CHECK(!memcmp(p+24,(uint8_t[]){16,2,187,1,1,0,0,127},8));
        CHECK(!memcmp(p+82,(uint8_t[]){0,0,0,0},4));
    }
    strcpy((char *)(uintptr_t)name,"x.invalid");
    CHECK_EQ(st_call(r,6,&q,&s),0);
    CHECK_EQ(word(&s,1),8);
    CHECK_EQ(word(&s,2),0);
    ipc_object_unref(r);
}

static void ssl(Cpu *c) {
    IpcObject *root = ipc_service_open("ssl");
    CHECK(root != NULL);
    if (!root) return;
    uint32_t args[4] = {1};
    IpcRequest q = {.in = (uint8_t *)args,.in_size = sizeof args,.send_pid = 1};
    IpcResponse s;
    CHECK_EQ(st_call(root,5,&q,&s),0);
    IpcObject *ctx = child(root,0,&q);
    if (!ctx) return;
    CHECK_EQ(st_call(ctx,1,&q,&s),0);
    CHECK_EQ(word(&s,0),1);
    IpcObject *conn = child(ctx,2,&q);
    if (!conn) return;
    CHECK_EQ(st_call(ctx,3,&q,&s),0);
    CHECK_EQ(word(&s,0),1);
    CHECK_EQ(st_call(conn,8,&q,&s),R_MODULE(123,106));
    CHECK_EQ(st_call(conn,9,&q,&s),R_MODULE(123,106));
    CHECK_EQ(st_call(conn,3,&q,&s),0);
    CHECK_EQ(st_call(conn,7,&q,&s),0);
    CHECK_EQ(word(&s,0),1);
    // certificates and CRLs are kept by id: the server list is limited, a client certificate is taken once
    uint64_t pki = st_alloc(16);
    q.a[0] = (IpcBuf){pki,16}; q.na = 1;
    uint32_t format[4] = {1};
    q.in = (uint8_t *)format;
    CHECK_EQ(st_call(ctx,4,&q,&s),0);
    uint64_t id;
    memcpy(&id,s.out,8);
    CHECK(id != 0);
    CHECK_EQ(st_call(ctx,5,&q,&s),0);
    CHECK_EQ(st_call(ctx,5,&q,&s),R_MODULE(123,126));
    CHECK_EQ(st_call(ctx,10,&q,&s),0);
    q.in = (uint8_t *)&id; q.in_size = 8;
    CHECK_EQ(st_call(ctx,6,&q,&s),0);
    CHECK_EQ(st_call(ctx,6,&q,&s),R_MODULE(123,126));
    q.in = (uint8_t *)args; q.in_size = sizeof args;
    ipc_object_unref(conn);
    CHECK_EQ(st_call(ctx,3,&q,&s),0);
    CHECK_EQ(word(&s,0),0);
    ipc_object_unref(ctx);
    CHECK_EQ(st_call(root,1,&q,&s),0);
    CHECK_EQ(word(&s,0),0);
    ipc_object_unref(root);
}
// Exercise both ends through IPC, using two loopback addresses and no external interfaces.
static void private_room(IpcObject *host, IpcObject *guest, uint64_t ptr) {
    uint8_t args[192] = {0};
    IpcRequest q = {.in = args, .in_size = sizeof args, .nx = 1, .nb = 1};
    IpcResponse s;
    CHECK_EQ(st_call(host, 200, &q, &s), 0);
    CHECK_EQ(st_call(guest, 300, &q, &s), 0);
    q.x[0] = (IpcBuf){ptr, 97};
    args[84] = 77;
    args[170] = 3;
    CHECK_EQ(st_call(host, 203, &q, &s), R_MODULE(203, 96));
    q.x[0].size = 12;
    const uint8_t entry[12] = {2, 0, 0, 127, 2, 1, 127, 0, 0, 2};
    memcpy((void *)(uintptr_t)ptr, entry, sizeof entry);
    CHECK_EQ(st_call(host, 203, &q, &s), 0);
    q.b[0] = (IpcBuf){ptr, 0x480};
    CHECK_EQ(st_call(guest, 102, &q, &s), 0);
    CHECK_EQ(s.out[0], 0);
    args[24] = 77;
    args[100] = 2;
    CHECK_EQ(st_call(guest, 103, &q, &s), 0);
    CHECK_EQ(s.out[0], 1);
    args[100] = 0;
    args[170] = 0; // ConnectPrivate places the config eight bytes later than CreateNetworkPrivate.
    args[178] = 3;
    CHECK_EQ(st_call(guest, 303, &q, &s), 0);
    memcpy(args, entry + 4, 6);
    CHECK_EQ(st_call(host, 208, &q, &s), 0);
    CHECK_EQ(st_call(host, 209, &q, &s), 0);
    memcpy(args, entry, 4);
    CHECK_EQ(st_call(host, 205, &q, &s), 0);
    for (int i = 0; i < 100; i++) {
        plat_sleep_ns(10000000);
        st_call(guest, 0, &q, &s);
        if (word(&s, 0) == 4) break;
    }
    CHECK_EQ(word(&s, 0), 4);
    CHECK_EQ(st_call(guest, 3, &q, &s), 0);
    CHECK_EQ(word(&s, 0), 5);
    CHECK_EQ(st_call(host, 201, &q, &s), 0);
    CHECK_EQ(st_call(guest, 301, &q, &s), 0);
}

static void local_play(Cpu *c) {
    cfg_set("frame-rate-cap", "165", "selftest");
    step_settings_watch();
    const char *ip = cfg_str("lan-ip"), *peer = cfg_str("lan-peer");
    uint64_t ptr = st_alloc(0x2000);
    uint8_t *data = (void *)(uintptr_t)ptr;
    uint8_t args[192] = {0};
    IpcRequest q = {.in = args, .in_size = sizeof args, .send_pid = 1};
    IpcResponse s;
    IpcObject *root = ipc_service_open("ldn:u");
    CHECK(root != NULL);
    if (!root) return;
    IpcObject *monitor = child(root, 1, &q);
    CHECK_EQ(st_call(monitor, 0, &q, &s), 0);
    ipc_object_unref(monitor);
    IpcObject *host = child(root, 0, &q), *guest = child(root, 0, &q);
    ipc_object_unref(root);
    cfg_set("lan-ip", "127.0.0.1", "selftest");
    cfg_set("lan-peer", "127.0.0.2", "selftest");
    CHECK_EQ(st_call(host, 402, &q, &s), 0);
    CHECK_EQ(st_call(host, 106, &q, &s), 0);
    CHECK_EQ(st_call(host, 100, &q, &s), 0);
    CHECK_EQ(s.ncopy, 1);
    uint32_t h = s.copy[0];
    CHECK_EQ(st_call(host, 200, &q, &s), 0);
    CHECK_EQ(wait_event(c, h), 0);
    st_svc(c, 0x16, 1, h);
    CHECK_EQ(st_call(host, 202, &q, &s), R_MODULE(203, 96));
    q.nx = 1;
    q.x[0] = (IpcBuf){ptr, 385};
    CHECK_EQ(st_call(host, 206, &q, &s), R_MODULE(203, 96));
    memcpy(data, "room", 4);
    q.x[0].size = 4;
    CHECK_EQ(st_call(host, 206, &q, &s), 0);
    args[138] = 4;
    args[120] = 42;
    args[140] = 9;
    memcpy(args + 68, "player", 6);
    CHECK_EQ(st_call(host, 202, &q, &s), 0);
    CHECK(services_net_session_active());
    CHECK_EQ(step_settings_cap(), 60);   // the match's protocol counts 60 steps a second
    CHECK_EQ(st_call(host, 2, &q, &s), 0);
    CHECK_EQ(word(&s, 0), 0x7f000001);
    CHECK_EQ(st_call(host, 5, &q, &s), 0);
    CHECK_EQ(s.out[18], 4);
    CHECK_EQ(st_call(host, 4, &q, &s), 0);
    CHECK_EQ(s.out_size, 32);
    cfg_set("lan-ip", "127.0.0.2", "selftest");
    cfg_set("lan-peer", "127.0.0.1", "selftest");
    CHECK_EQ(st_call(guest, 400, &q, &s), 0);
    CHECK_EQ(st_call(guest, 300, &q, &s), 0);
    memset(args, 0, sizeof args);
    args[100] = 1;
    args[8] = 41;
    q.nb = 1;
    q.b[0] = (IpcBuf){ptr, 0x480};
    CHECK_EQ(st_call(guest, 102, &q, &s), 0);
    CHECK_EQ(s.out[0], 0);
    args[8] = 42;
    CHECK_EQ(st_call(guest, 102, &q, &s), 0);
    CHECK_EQ(s.out[0], 1);
    CHECK_EQ(data[103], 1);
    CHECK(!memcmp(data + 620, "room", 4));
    memset(args, 0, sizeof args);
    q.x[0].size = 0x480;
    CHECK_EQ(st_call(guest, 302, &q, &s), R_MODULE(203, 113));
    args[116] = 9;
    args[0] = 1;
    CHECK_EQ(st_call(host, 207, &q, &s), 0);
    CHECK_EQ(st_call(guest, 302, &q, &s), R_MODULE(203, 67));
    args[0] = 0;
    CHECK_EQ(st_call(host, 207, &q, &s), 0);
    CHECK_EQ(st_call(guest, 302, &q, &s), 0);
    CHECK_EQ(st_call(guest, 0, &q, &s), 0);
    CHECK_EQ(word(&s, 0), 5);
    q.nb = 2;
    q.b[1] = (IpcBuf){ptr + 0x480, 64};
    CHECK_EQ(st_call(host, 101, &q, &s), 0);
    CHECK_EQ(data[103], 2);
    CHECK_EQ(data[0x488], 1);
    CHECK_EQ(st_call(host, 101, &q, &s), 0);
    CHECK_EQ(data[0x488], 0);
    CHECK_EQ(st_call(guest, 304, &q, &s), 0);
    for (int i = 0; i < 100 && data[103] != 1; i++) {
        plat_sleep_ns(10000000);
        st_call(host, 1, &q, &s);
    }
    CHECK_EQ(data[103], 1);
    CHECK_EQ(st_call(host, 204, &q, &s), 0);
    CHECK_EQ(st_call(host, 201, &q, &s), 0);
    CHECK_EQ(st_call(guest, 301, &q, &s), 0);
    private_room(host, guest, ptr);
    CHECK_EQ(st_call(guest, 401, &q, &s), 0);
    ipc_object_unref(guest);
    ipc_object_unref(host);
    CHECK(!services_net_session_active());
    CHECK_EQ(step_settings_cap(), 165);
    cfg_set("frame-rate-cap", "60", "selftest");
    step_settings_watch();
    cfg_set("lan-ip", ip, "selftest");
    cfg_set("lan-peer", peer, "selftest");
}

static void adapter(void) {
    // the adapter chosen is one of this PC's, and asking for it by address gives the same network
    uint32_t ip, mask, same, same_mask;
    if (plat_socket_interface(0, &ip, &mask)) {
        CHECK(ip >> 24 != 127 && mask);
        CHECK(plat_socket_interface(ip, &same, &same_mask));
        CHECK_EQ(same, ip);
        CHECK_EQ(same_mask, mask);
        rt_log("network: adapter %u.%u.%u.%u", ip >> 24, ip >> 16 & 255, ip >> 8 & 255, ip & 255);
    }
}

static void lan_request(Cpu *c) {
    adapter();
    const char *ip = cfg_str("lan-ip"), *peer = cfg_str("lan-peer");
    cfg_set("lan-ip", "127.0.0.1", "selftest");
    cfg_set("lan-peer", "127.0.0.2", "selftest");
    IpcObject *root = ipc_service_open("nifm:u");
    uint32_t args[6] = {2};
    IpcRequest q = {.in = (uint8_t *)args, .in_size = sizeof args, .send_pid = 1};
    IpcResponse s;
    IpcObject *general = child(root, 5, &q);
    IpcObject *req = child(general, 4, &q);
    args[0] = 1;
    CHECK_EQ(st_call(req, 11, &q, &s), 0);
    CHECK_EQ(st_call(req, 4, &q, &s), 0);
    CHECK_EQ(st_call(req, 4, &q, &s), 0);
    CHECK_EQ(st_call(req, 0, &q, &s), 0);
    CHECK_EQ(word(&s, 0), 3);
    CHECK_EQ(st_call(general, 22, &q, &s), 0);
    CHECK_EQ(s.out[0], 1);
    CHECK_EQ(st_call(general, 12, &q, &s), 0);
    CHECK_EQ(word(&s, 0), 0x0100007f);
    CHECK_EQ(st_call(general, 15, &q, &s), 0);
    CHECK_EQ(s.out_size, 22);
    CHECK_EQ(s.out[1], 127);
    CHECK_EQ(s.out[5], 255);
    CHECK_EQ(st_call(req, 3, &q, &s), 0);
    CHECK(!services_net_session_active());
    cfg_set("lan-peer", "192.0.2.1", "selftest");
    CHECK_EQ(st_call(req, 4, &q, &s), 0);
    CHECK_EQ(st_call(req, 1, &q, &s), R_MODULE(110, 300));
    ipc_object_unref(req);
    ipc_object_unref(general);
    ipc_object_unref(root);
    cfg_set("lan-ip", ip, "selftest");
    cfg_set("lan-peer", peer, "selftest");

    IpcObject *ngc = ipc_service_open("ngc:u");
    CHECK_EQ(st_call(ngc, 0, &q, &s), 0);
    CHECK_EQ(word(&s, 0), 0);
    uint64_t addr = st_alloc(32);
    memcpy((void *)(uintptr_t)addr, "Guest", 6);
    q.a[0] = (IpcBuf){addr, 6};
    q.b[0] = (IpcBuf){addr+16, 6};
    q.na = q.nb = 1;
    CHECK_EQ(st_call(ngc, 1, &q, &s), 0);
    CHECK_EQ(st_call(ngc, 2, &q, &s), 0);
    CHECK(!memcmp((void *)(uintptr_t)(addr+16), "Guest", 6));
    ipc_object_unref(ngc);
}

// The kept on-link answers: young ones only, one row an address, the oldest replaced.
static void links(Cpu *c) {
    (void)c;
    PlatLinks l = {0};
    const uint64_t T = 5 * PLAT_LINK_AGE_NS;
    CHECK_EQ(plat_links_find(&l, 0, T), -1);
    plat_links_keep(&l, 0xc0a80002, 1, T), plat_links_keep(&l, 0x08080808, 0, T);
    CHECK_EQ(plat_links_find(&l, 0xc0a80002, T + PLAT_LINK_AGE_NS - 1), 1);
    CHECK_EQ(plat_links_find(&l, 0x08080808, T), 0);
    CHECK_EQ(plat_links_find(&l, 0xc0a80003, T), -1);
    CHECK_EQ(plat_links_find(&l, 0xc0a80002, T + PLAT_LINK_AGE_NS), -1);
    plat_links_keep(&l, 0xc0a80002, 0, T + PLAT_LINK_AGE_NS);   // the network went away
    CHECK_EQ(plat_links_find(&l, 0xc0a80002, T + PLAT_LINK_AGE_NS), 0);
    for (uint32_t i = 0; i < 15; i++) plat_links_keep(&l, 0xc0a80100 + i, 1, T + PLAT_LINK_AGE_NS);
    CHECK_EQ(plat_links_find(&l, 0x08080808, T + 1), -1);       // the oldest made room
    CHECK_EQ(plat_links_find(&l, 0xc0a80002, T + PLAT_LINK_AGE_NS), 0);
    CHECK_EQ(plat_links_find(&l, 0xc0a8010e, T + PLAT_LINK_AGE_NS), 1);
}

const SelfTest st_network[] = {
    {"network-ldn", NULL, local_play}, {"network-lan", NULL, lan_request},
    {"network-nifm",NULL,nifm}, {"network-ntc",NULL,ntc}, {"network-sockets",NULL,sockets}, {"network-descriptors",NULL,descriptors},
    {"network-links",NULL,links}, {"network-resolver",NULL,resolver}, {"network-ssl",NULL,ssl}, {NULL,NULL,NULL},
};
