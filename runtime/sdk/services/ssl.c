// Offline SSL service and context lifetime. Closing a domain object or a session follows the same destructor.
#include <stdlib.h>
#include "ssl_internal.h"

static atomic_uint contexts;

static void free_context(IpcObject *o) {
    atomic_fetch_sub(&contexts, 1);
    free(o->state);
}
static void count(IpcObject *o, const IpcRequest *q, IpcResponse *s) {
    unsigned n = q->cmd == 1 ? atomic_load(&contexts) : atomic_load(&((SslContext *)o->state)->connections);
    IPC_OUT(s, n);
}
static void option(IpcObject *o, const IpcRequest *q, IpcResponse *s) {
    uint32_t key, value;
    if (!ipc_in(q, &key, 0, 4) || (!q->cmd && !ipc_in(q, &value, 4, 4))) { s->result = R_INVALID_SIZE; return; }
    if (key != 1 || (!q->cmd && value > 1)) { s->result = SSL_INVALID_OPTION; return; }
    SslContext *c = o->state;
    if (!q->cmd) atomic_store(&c->crl_date_check, value);
    else {
        value = atomic_load(&c->crl_date_check);
        IPC_OUT(s, value);
    }
}
// Certificates and CRLs are accepted without being parsed (a session that would use them never starts) and are
// given back by id. ImportClientPki can be used once per context (switchbrew). doc: docs/dev/reference/network.md#ssl
static uint64_t *pki_list(SslContext *c, int cmd, unsigned *cap) {   // cmd: 4 server, 5 client, 10 CRL
    *cap = cmd == 5 ? 1 : cmd == 10 ? (unsigned)(sizeof c->crl / sizeof *c->crl) : SSL_MAX_SERVER_PKI;
    return cmd == 5 ? &c->client : cmd == 10 ? c->crl : c->server;
}
static uint64_t *free_slot(SslContext *c, int cmd) {
    unsigned cap;
    uint64_t *list = pki_list(c, cmd, &cap);
    for (unsigned i = 0; i < cap; i++)
        if (!list[i]) return &list[i];
    return NULL;
}
static void import_pki(IpcObject *o, const IpcRequest *q, IpcResponse *s) {
    SslContext *c = o->state;
    IpcBuf data = ipc_in_buffer(q, 0);
    uint32_t format = 0;
    if (!data.size || (q->cmd == 4 && !ipc_in(q, &format, 0, 4))) {
        s->result = R_INVALID_SIZE;
        return;
    }
    plat_mutex_lock(&c->lock);
    uint64_t *slot = free_slot(c, q->cmd);
    if (!slot) s->result = q->cmd == 5 ? SSL_INVALID_OPTION : R_OUT_OF_MEMORY;
    else {
        *slot = ++c->next_id;
        IPC_OUT(s, *slot);
    }
    plat_mutex_unlock(&c->lock);
}
static void remove_pki(IpcObject *o, const IpcRequest *q, IpcResponse *s) {
    SslContext *c = o->state;
    uint64_t id;
    if (!ipc_in(q, &id, 0, 8)) { s->result = R_INVALID_SIZE; return; }
    int cmd = q->cmd == 7 ? 5 : q->cmd == 11 ? 10 : 4;
    plat_mutex_lock(&c->lock);
    unsigned cap;
    uint64_t *list = pki_list(c, cmd, &cap);
    int found = 0;
    for (unsigned i = 0; id && i < cap; i++)
        if (list[i] == id) { list[i] = 0; found = 1; }
    if (!found) s->result = SSL_INVALID_OPTION;
    plat_mutex_unlock(&c->lock);
}
static const IpcCommand CONTEXT_CMDS[] = {
    {0,"SetOption",option}, {1,"GetOption",option}, {2,"CreateConnection",ssl_create_connection},
    {3,"GetConnectionCount",count}, {4,"ImportServerPki",import_pki}, {5,"ImportClientPki",import_pki},
    {6,"RemoveServerPki",remove_pki}, {7,"RemoveClientPki",remove_pki}, {10,"ImportCrl",import_pki},
    {11,"RemoveCrl",remove_pki},
};
static const IpcInterface CONTEXT = {"nn::ssl::sf::ISslContext",CONTEXT_CMDS,COUNT(CONTEXT_CMDS),0,0,free_context};

static void create_context(IpcObject *o, const IpcRequest *q, IpcResponse *s) {
    if (!q->send_pid) { s->result = R_INVALID_HANDLE; return; }
    if (q->in_size < 16) { s->result = R_INVALID_SIZE; return; }
    SslContext *ctx = calloc(1, sizeof *ctx);
    if (!ctx) { s->result = R_OUT_OF_MEMORY; return; }
    atomic_init(&ctx->crl_date_check, 1);
    atomic_fetch_add(&contexts, 1);
    ipc_object_return(s, ipc_object_new(&CONTEXT, ctx));
}
static void service_version(IpcObject *o, const IpcRequest *q, IpcResponse *s) {
    uint32_t v;
    if (!ipc_in(q, &v, 0, 4)) { s->result = R_INVALID_SIZE; return; }
    atomic_store((atomic_uint *)o->state, v);
}
static void debug_ioctl(IpcObject *o, const IpcRequest *q, IpcResponse *s) {
    s->result = SSL_INVALID_OPTION; // retail interface rejects debug operations
}
static void free_service(IpcObject *o) { free(o->state); }
static const IpcCommand CMDS[] = {
    {0,"CreateContext",create_context}, {1,"GetContextCount",count},
    {4,"DebugIoctl",debug_ioctl}, {5,"SetInterfaceVersion",service_version},
};
static const IpcInterface SSL = {"ssl (nn::ssl::sf::ISslService)",CMDS,COUNT(CMDS),0,0,free_service};
IpcObject *ssl_new(void) {
    atomic_uint *version = calloc(1, sizeof *version);
    if (!version) return NULL;
    return ipc_object_new(&SSL, version);
}
