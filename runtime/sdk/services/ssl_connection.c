// SSL connection configuration and replies before a TLS session has been established.
#include <stdlib.h>
#include <string.h>
#include "bsd_fd.h"
#include "memory/mem.h"
#include "ssl_internal.h"

typedef struct {
    IpcObject *ctx;
    PlatMutex lock;
    BsdFd *socket;
    int fd;
    uint32_t verify, io, cache, renegotiate;
    uint8_t options[4];
    char hostname[256];
    uint8_t *alpn;
} Connection;

static void destroy(IpcObject *o) {
    Connection *c = o->state;
    SslContext *parent = c->ctx->state;
    atomic_fetch_sub(&parent->connections, 1);
    ipc_object_unref(c->ctx);
    bsd_release(c->socket);
    free(c->alpn);
    free(c);
}

static void socket_descriptor(Connection *c, const IpcRequest *q, IpcResponse *s) {
    if (q->cmd == 4) {
        if (!c->socket) s->result = SSL_INVALID_SOCKET;
        else IPC_OUT(s, c->fd);
        return;
    }
    int fd;
    if (!ipc_in(q, &fd, 0, 4)) { s->result = R_INVALID_SIZE; return; }
    if (c->socket) { s->result = SSL_INVALID_SOCKET; return; }
    BsdFd *d = bsd_acquire(fd);
    if (!d || d->type != 1) {
        bsd_release(d);
        s->result = SSL_INVALID_SOCKET;
        return;
    }
    c->socket = d;
    c->fd = fd;
    int close_fd = c->options[0] ? -1 : fd;
    IPC_OUT(s, close_fd);
}

static void hostname(Connection *c, const IpcRequest *q, IpcResponse *s) {
    if (q->cmd == 5) {
        uint32_t n = (uint32_t)strlen(c->hostname) + 1;
        if (ipc_out_buffer(q, 0).size < n || ipc_write_out(q, s, 0, c->hostname, n) != n)
            s->result = R_INVALID_SIZE;
        else IPC_OUT(s, n);
        return;
    }
    IpcBuf b = ipc_in_buffer(q, 0);
    if (!b.size || b.size > sizeof c->hostname || !mem_guest_ok(b.addr, b.size, 0)) {
        s->result = R_INVALID_SIZE;
        return;
    }
    char name[sizeof c->hostname];
    memcpy(name, (void *)(uintptr_t)b.addr, b.size);
    if (!memchr(name, 0, b.size)) { s->result = R_INVALID_ARGUMENT; return; }
    memcpy(c->hostname, name, b.size);
}

static void option(Connection *c, const IpcRequest *q, IpcResponse *s) {
    unsigned opt;
    uint8_t value;
    int set = q->cmd == 22;
    if (!ipc_in(q, &opt, set ? 4 : 0, 4) || (set && !ipc_in(q, &value, 0, 1))) {
        s->result = R_INVALID_SIZE;
        return;
    }
    if (opt >= sizeof c->options || (set && !opt && c->socket) || (!set && opt == 3)) {
        s->result = SSL_INVALID_OPTION;
        return;
    }
    if (set) c->options[opt] = value & 1;
    else IPC_OUT(s, c->options[opt]);
}

static void mode(Connection *c, const IpcRequest *q, IpcResponse *s) {
    uint32_t *field = &c->verify;
    if (q->cmd == 3 || q->cmd == 7) field = &c->io;
    if (q->cmd == 17 || q->cmd == 18) field = &c->cache;
    if (q->cmd == 20 || q->cmd == 21) field = &c->renegotiate;
    if (q->cmd == 2 || q->cmd == 3 || q->cmd == 17 || q->cmd == 20) {
        uint32_t v;
        if (!ipc_in(q, &v, 0, 4)) s->result = R_INVALID_SIZE;
        else if ((q->cmd == 2 && !c->options[2] && (v & 3) != 3) ||
                 (q->cmd == 3 && v != 1 && v != 2) || (q->cmd == 17 && v > 2) || (q->cmd == 20 && v > 1))
            s->result = SSL_INVALID_OPTION;
        else *field = v;
    } else IPC_OUT(s, *field);
}

static void protocols(Connection *c, const IpcRequest *q, IpcResponse *s) {
    IpcBuf b = ipc_in_buffer(q, 0);
    if (!b.size || b.size > UINT16_MAX || !mem_guest_ok(b.addr, b.size, 0)) { s->result = R_INVALID_SIZE; return; }
    uint8_t *list = malloc(b.size);
    if (!list) { s->result = R_OUT_OF_MEMORY; return; }
    memcpy(list, (void *)(uintptr_t)b.addr, b.size);
    size_t i = 0;
    while (i < b.size && list[i]) i += 1u + list[i];
    if (i != b.size) { free(list); s->result = SSL_INVALID_OPTION; return; }
    free(c->alpn);
    c->alpn = list;
}

// doc: docs/dev/reference/network.md#ssl
static void command(IpcObject *o, const IpcRequest *q, IpcResponse *s) {
    Connection *c = o->state;
    uint32_t zero[2] = {0};
    plat_mutex_lock(&c->lock);
    switch (q->cmd) {
    case 0: case 4: socket_descriptor(c, q, s); break;
    case 1: case 5: hostname(c, q, s); break;
    case 2: case 3: case 6: case 7: case 17: case 18: case 20: case 21: mode(c, q, s); break;
    case 22: case 23: option(c, q, s); break;
    case 26: protocols(c, q, s); break;
    case 12: case 16: IPC_OUT(s, zero[0]); break; // no pending plaintext or server certificate
    case 15: case 19: break; // no certificate verification error or session cache entry
    case 24: case 27: IPC_OUT(s, zero); break; // no verification errors or negotiated protocol
    default:
        s->result = !c->socket ? SSL_INVALID_SOCKET : atomic_load(&c->socket->closed) ? SSL_INVALID_SOCKET : SSL_INVALID_SOCKET;
        break;
    }
    plat_mutex_unlock(&c->lock);
}

static const IpcCommand CMDS[] = {
    {0,"SetSocketDescriptor",command}, {1,"SetHostName",command}, {2,"SetVerifyOption",command},
    {3,"SetIoMode",command}, {4,"GetSocketDescriptor",command}, {5,"GetHostName",command},
    {6,"GetVerifyOption",command}, {7,"GetIoMode",command}, {8,"DoHandshake",command},
    {9,"DoHandshakeGetServerCert",command}, {10,"Read",command}, {11,"Write",command}, {12,"Pending",command},
    {13,"Peek",command}, {14,"Poll",command}, {15,"GetVerifyCertError",command},
    {16,"GetNeededServerCertBufferSize",command}, {17,"SetSessionCacheMode",command}, {18,"GetSessionCacheMode",command},
    {19,"FlushSessionCache",command}, {20,"SetRenegotiationMode",command}, {21,"GetRenegotiationMode",command},
    {22,"SetOption",command}, {23,"GetOption",command}, {24,"GetVerifyCertErrors",command},
    {25,"GetCipherInfo",command}, {26,"SetNextAlpnProto",command}, {27,"GetNextAlpnProto",command},
};
static const IpcInterface CONNECTION = {"nn::ssl::sf::ISslConnection", CMDS, COUNT(CMDS), 0, 0, destroy};

void ssl_create_connection(IpcObject *ctx, const IpcRequest *q, IpcResponse *s) {
    Connection *c = calloc(1, sizeof *c);
    if (!c) { s->result = R_OUT_OF_MEMORY; return; }
    c->ctx = ipc_object_ref(ctx);
    c->fd = -1;
    c->verify = 3;
    c->io = 1;
    atomic_fetch_add(&((SslContext *)ctx->state)->connections, 1);
    ipc_object_return(s, ipc_object_new(&CONNECTION, c));
}
