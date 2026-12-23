// bsd:u IPC adapter. Guest descriptors and errno never expose native socket handles or Winsock error numbers.
#include <limits.h>
#include <string.h>
#include "bsd_io.h"
#include "lan.h"
#include "memory/mem.h"

void bsd_reply(IpcResponse *s, int ret) {
    int reply[] = {ret < 0 ? -1 : ret, ret < 0 ? -ret : 0};
    IPC_OUT(s, reply);
}

static void initialize(IpcObject *o, const IpcRequest *q, IpcResponse *s) {
    if (!q->send_pid) { s->result = R_INVALID_HANDLE; return; }
    if (q->in_size < (q->cmd == 1 ? 8u : 16u)) { s->result = R_INVALID_SIZE; return; }
    if (q->cmd == 36) {
        uint32_t client = 0; // one process served by this runtime
        IPC_OUT(s, client);
    }
}

static void create(IpcObject *o, const IpcRequest *q, IpcResponse *s) {
    if (q->cmd == 31) {
        // CMIF orders the u32 flags before the aligned u64 initial value.
        int flags;
        uint64_t count;
        if (!ipc_in(q, &flags, 0, 4) || !ipc_in(q, &count, 8, 8)) { s->result = R_INVALID_SIZE; return; }
        bsd_reply(s, bsd_new_event(count, flags));
        return;
    }
    int a[3];
    if (!ipc_in(q, a, 0, sizeof a)) { s->result = R_INVALID_SIZE; return; }
    int type = a[1] & ~0x20000000;
    int r;
    if (a[0] != 2) r = -97;
    else if (type != 1 && type != 2) r = -94;
    else if (a[2] && a[2] != (type == 1 ? 6 : 17)) r = -93;
    else {
        PlatSocket sock;
        r = plat_socket_open(type, a[2], &sock);
        if (!r) r = bsd_new_socket(sock, type, type != a[1]);
    }
    bsd_reply(s, r);
}

// doc: docs/dev/reference/network.md#local-sockets
int bsd_transfer(BsdFd *d, int send, void *data, int size, int flags, PlatEndpoint *peer) {
    if (send && peer) lan_route(peer, 0);
    if (flags & ~(1 | 2 | 0x80 | 0x20000)) return -95; // OOB, PEEK, DONTWAIT, NOSIGNAL
    for (;;) {
        if (atomic_load(&d->closed)) return -9;
        int r;
        if (!d->type) r = bsd_counter_io(d, send, data, size);
        else if (send) r = plat_socket_send(d->socket, data, size, flags, peer);
        else r = plat_socket_recv(d->socket, data, size, flags, peer);
        if (r != -11 || atomic_load(&d->nonblock) || (flags & 0x80)) return r;
        r = bsd_wait(d, send ? 4 : 1);
        if (r) return r;
    }
}

static int read_address(IpcBuf buf, BsdAddress *addr) {
    if (buf.size < sizeof *addr) return -22;
    if (!mem_guest_ok(buf.addr, sizeof *addr, 0)) return -14;
    memcpy(addr, (const void *)(uintptr_t)buf.addr, sizeof *addr);
    return addr->family == 2 ? 0 : -97;
}
static int output_valid(IpcBuf b) { return !b.size || mem_guest_ok(b.addr, b.size, 1); }

static int transfer(BsdFd *d, const IpcRequest *q, IpcResponse *s, unsigned *addrlen) {
    int send = q->cmd == 10 || q->cmd == 11 || q->cmd == 24;
    int flags = 0;
    if (q->cmd <= 11 && !ipc_in(q, &flags, 4, 4)) return -22;
    IpcBuf b = send ? ipc_in_buffer(q, 0) : ipc_out_buffer(q, 0);
    if (b.size > INT_MAX) return -22;
    if (b.size && !mem_guest_ok(b.addr, b.size, !send)) return -14;
    BsdAddress addr = {.family = 2, .length = 16};
    PlatEndpoint *peer = NULL;
    if (q->cmd == 11 && ipc_in_buffer(q, 1).size) {
        int r = read_address(ipc_in_buffer(q, 1), &addr);
        if (r) return r;
        peer = &addr.address;
    } else if (q->cmd == 9 && d->type == 2) {
        if (!output_valid(ipc_out_buffer(q, 1))) return -14;
        peer = &addr.address;
    }
    char empty;
    int r = bsd_transfer(d, send, b.size ? (void *)(uintptr_t)b.addr : &empty, (int)b.size, flags, peer);
    if (r >= 0 && !send && !(q->nb && q->b[0].size)) s->c_written[0] = r;
    if (r >= 0 && !send && peer) {
        ipc_write_out(q, s, 1, &addr, sizeof addr);
        *addrlen = sizeof addr;
    }
    return r;
}

static int address_command(BsdFd *d, const IpcRequest *q, IpcResponse *s, unsigned *len) {
    BsdAddress addr = {.family = 2, .length = 16};
    if (q->cmd == 13 || q->cmd == 14) {
        int r = read_address(ipc_in_buffer(q, 0), &addr);
        if (r) return r;
        if (q->cmd == 13) {
            lan_route(&addr.address, 1);
            return plat_socket_bind(d->socket, &addr.address);
        }
        r = plat_socket_connect(d->socket, &addr.address);
        if (r != -115 || atomic_load(&d->nonblock)) return r;
        r = bsd_wait(d, 4);
        int err = 0;
        if (!r) r = plat_socket_option(d->socket, 0, 0xffff, 0x1007, &err);
        return r ? r : -err;
    }
    if (!output_valid(ipc_out_buffer(q, 0))) return -14;
    int r;
    if (q->cmd == 12) {
        PlatSocket child;
        while ((r = plat_socket_accept(d->socket, &child, &addr.address)) == -11 && !atomic_load(&d->nonblock)) {
            r = bsd_wait(d, 1);
            if (r) break;
        }
        if (!r) r = bsd_new_socket(child, d->type, atomic_load(&d->nonblock));
    } else r = plat_socket_name(d->socket, q->cmd == 15, &addr.address);
    if (r >= 0) {
        ipc_write_out(q, s, 0, &addr, sizeof addr);
        *len = sizeof addr;
    }
    return r;
}

static int control(BsdFd *d, const IpcRequest *q, IpcResponse *s, unsigned *len) {
    int arg, name, value = 0;
    if (!ipc_in(q, &arg, 4, 4)) return -22;
    if (q->cmd == 18) return plat_socket_listen(d->socket, arg);
    if (q->cmd == 22) return plat_socket_shutdown(d->socket, arg);
    if (!ipc_in(q, &name, 8, 4)) return -22;
    if (q->cmd == 20) {
        if (arg == 3) return atomic_load(&d->nonblock) ? 0x800 : 0;
        if (arg != 4) return -22;
        atomic_store(&d->nonblock, !!(name & 0x800));
        return 0;
    }
    int set = q->cmd == 21;
    IpcBuf b = set ? ipc_in_buffer(q, 0) : ipc_out_buffer(q, 0);
    if (b.size < 4 || !mem_guest_ok(b.addr, 4, !set)) return -14;
    if (set) memcpy(&value, (void *)(uintptr_t)b.addr, 4);
    int r = plat_socket_option(d->socket, set, arg, name, &value);
    if (!r && !set) *len = (unsigned)ipc_write_out(q, s, 0, &value, sizeof value);
    return r;
}

static void descriptor(IpcObject *o, const IpcRequest *q, IpcResponse *s) {
    int fd;
    if (!ipc_in(q, &fd, 0, 4)) { s->result = R_INVALID_SIZE; return; }
    BsdFd *d = bsd_acquire(fd);
    unsigned len = 0;
    int r;
    if (!d) r = -9;
    else if (q->cmd <= 11 || q->cmd == 24 || q->cmd == 25) r = transfer(d, q, s, &len);
    else if (!d->type && q->cmd != 20) r = -88;
    else if (q->cmd <= 16) r = address_command(d, q, s, &len);
    else r = control(d, q, s, &len);
    bsd_release(d);
    bsd_reply(s, r);
    if (q->cmd == 9 || q->cmd == 12 || (q->cmd >= 15 && q->cmd <= 17)) IPC_OUT(s, len);
}

static void close_fd(IpcObject *o, const IpcRequest *q, IpcResponse *s) {
    int fd;
    if (!ipc_in(q, &fd, 0, 4)) { s->result = R_INVALID_SIZE; return; }
    bsd_reply(s, bsd_close(fd));
}

static const IpcCommand CMDS[] = {
    {1,"StartMonitoring",initialize}, {2,"Socket",create}, {5,"Select",bsd_poll_command}, {6,"Poll",bsd_poll_command},
    {8,"Recv",descriptor}, {9,"RecvFrom",descriptor}, {10,"Send",descriptor}, {11,"SendTo",descriptor},
    {12,"Accept",descriptor}, {13,"Bind",descriptor}, {14,"Connect",descriptor}, {15,"GetPeerName",descriptor},
    {16,"GetSockName",descriptor}, {17,"GetSockOpt",descriptor}, {18,"Listen",descriptor}, {20,"Fcntl",descriptor},
    {21,"SetSockOpt",descriptor}, {22,"Shutdown",descriptor}, {24,"Write",descriptor}, {25,"Read",descriptor},
    {26,"Close",close_fd}, {29,"RecvMMsg",bsd_mmsg}, {30,"SendMMsg",bsd_mmsg}, {31,"EventFd",create},
    {36,"RegisterClient",initialize},
};
static const IpcInterface CLIENT = {"bsd:u (nn::socket::sf::IClient)", CMDS, COUNT(CMDS), 0, 0, NULL};
IpcObject *bsd_u_new(void) { return ipc_object_new(&CLIENT, NULL); }
