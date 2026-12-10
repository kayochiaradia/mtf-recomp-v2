// HIPC messages, CMIF and TIPC framing, sessions and domains, control requests, the service registry and the report
// of every service and command reached. doc: docs/dev/reference/services.md
//
// Written for mtf-recomp-v2 from the message formats switchbrew documents (IPC Marshalling) and libnx's hipc.h /
// cmif.h / tipc.h (ISC licence; read for the layouts, no code copied). mkw-recomp and nxnative replace the SDK's
// service calls by function name instead (docs/decisions/0004-services-at-the-ipc-boundary.md says why not here).
#include "ipc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "base/log.h"
#include "base/result.h"
#include "memory/mem.h"
#include "platform/platform.h"

#define SFCI 0x49434653u
#define SFCO 0x4f434653u
#define MAX_DOMAIN 64
#define R_CMIF_UNKNOWN_COMMAND 0x10f   // sf::cmif::ResultUnknownCommandId (module 10, description 0x8...)

// ---- objects
IpcObject *ipc_object_new(const IpcInterface *iface, void *state) {
    IpcObject *o = calloc(1, sizeof *o);
    if (!o) {
        rt_say("ipc: no host memory for an object");
        plat_exit(70);
    }
    o->iface = iface;
    o->refs = 1;
    o->state = state;
    return o;
}

void ipc_object_unref(IpcObject *o) {
    if (!o || __atomic_sub_fetch(&o->refs, 1, __ATOMIC_ACQ_REL)) return;
    if (o->iface->destroy) o->iface->destroy(o);
    free(o);
}

static void obj_ref(IpcObject *o) { __atomic_add_fetch(&o->refs, 1, __ATOMIC_ACQ_REL); }

IpcObject *ipc_object_ref(IpcObject *o) {
    obj_ref(o);
    return o;
}

// ---- the report: each interface and command, in first-reached order, with counts
typedef struct { const char *iface, *name; uint32_t cmd; uint64_t count; } Seen;
static PlatMutex g_seen_lock = PLAT_MUTEX_INIT;
static Seen g_seen[1024];
static int g_nseen;
static int g_trace = -1;

static void count(const char *iface, uint32_t cmd, const char *name) {
    plat_mutex_lock(&g_seen_lock);
    int i;
    for (i = 0; i < g_nseen; i++)
        if (g_seen[i].cmd == cmd && !strcmp(g_seen[i].iface, iface)) break;
    if (i == g_nseen && g_nseen < 1024) {
        g_seen[g_nseen++] = (Seen){iface, name, cmd, 0};
        if (cmd == 0xffffffffu) rt_log("ipc: first %s %s", iface, name);   // a domain close has no command id
        else rt_log("ipc: first %s cmd %u %s", iface, cmd, name);
    }
    if (i < g_nseen) g_seen[i].count++;
    plat_mutex_unlock(&g_seen_lock);
}

void ipc_report(void) {
    plat_mutex_lock(&g_seen_lock);
    rt_log("ipc report: %d distinct commands reached, in first-reached order:", g_nseen);
    for (int i = 0; i < g_nseen; i++) {
        char id[12];   // a domain close has no command id
        if (g_seen[i].cmd == 0xffffffffu) snprintf(id, sizeof id, "-");
        else snprintf(id, sizeof id, "%u", g_seen[i].cmd);
        rt_log("ipc report: %-44s %5s %-34s %llu", g_seen[i].iface, id, g_seen[i].name,
               (unsigned long long)g_seen[i].count);
    }
    plat_mutex_unlock(&g_seen_lock);
}

// ---- service registry
#define MAX_SERVICES 64
static struct { char name[9]; IpcServiceCreate create; const IpcInterface *iface; } g_services[MAX_SERVICES];
static int g_nservices;

static void add_service(const char *name, IpcServiceCreate create, const IpcInterface *iface) {
    if (g_nservices == MAX_SERVICES || strlen(name) > 8) {
        rt_say("ipc: cannot register service %s", name);
        plat_exit(70);
    }
    snprintf(g_services[g_nservices].name, 9, "%s", name);
    g_services[g_nservices].create = create;
    g_services[g_nservices++].iface = iface;
}

void ipc_service_register(const char *name, IpcServiceCreate create) { add_service(name, create, NULL); }
void ipc_service_register_iface(const char *name, const IpcInterface *iface) { add_service(name, NULL, iface); }

IpcObject *ipc_service_open(const char *name) {
    for (int i = 0; i < g_nservices; i++)
        if (!strcmp(g_services[i].name, name))
            return g_services[i].create ? g_services[i].create() : ipc_object_new(g_services[i].iface, NULL);
    return NULL;
}

// ---- helpers for handlers
void ipc_out(IpcResponse *rs, const void *data, uint32_t n) {
    if (rs->out_size + n > sizeof rs->out) {
        rt_say("ipc: a command's output exceeds %u bytes", (unsigned)sizeof rs->out);
        plat_exit(70);
    }
    memcpy(rs->out + rs->out_size, data, n);
    rs->out_size += n;
}

int ipc_in(const IpcRequest *rq, void *dst, uint32_t off, uint32_t n) {
    if (off + n > rq->in_size) return 0;
    memcpy(dst, rq->in + off, n);
    return 1;
}

IpcBuf ipc_in_buffer(const IpcRequest *rq, int k) {
    if (k < rq->na && rq->a[k].size) return rq->a[k];
    for (int i = 0; i < rq->nx; i++)
        if ((int)rq->x_index[i] == k) return rq->x[i];
    return k < rq->na ? rq->a[k] : (IpcBuf){0, 0};
}

IpcBuf ipc_out_buffer(const IpcRequest *rq, int k) {
    if (k < rq->nb && rq->b[k].size) return rq->b[k];
    if (k < rq->nc) return rq->c[k];
    return k < rq->nb ? rq->b[k] : (IpcBuf){0, 0};
}

uint64_t ipc_write_out(const IpcRequest *rq, IpcResponse *rs, int k, const void *data, uint64_t n) {
    IpcBuf b = ipc_out_buffer(rq, k);
    if (n > b.size) n = b.size;
    if (!n || !mem_guest_ok(b.addr, n, 1)) return 0;
    memcpy((void *)(uintptr_t)b.addr, data, n);
    if (!(k < rq->nb && rq->b[k].size) && k < rq->nc) rs->c_written[k] = n;
    return n;
}

void ipc_object_return(IpcResponse *rs, IpcObject *o) {
    if (rs->nobjects == IPC_MAX_DESC) {
        rt_say("ipc: a command returns more than %d objects", IPC_MAX_DESC);
        plat_exit(70);
    }
    rs->objects[rs->nobjects++] = o;
}

// ---- message parsing. doc: docs/dev/reference/services.md#messages
typedef struct {
    uint32_t *w;          // the message, as words
    uint64_t size;
    uint32_t raw_off;     // byte offset of the raw data words
    uint32_t raw_words;
    uint32_t c_flags, c_off;
} Frame;

static uint64_t desc_addr(uint32_t lo, uint32_t mid, uint32_t hi) {
    return (uint64_t)lo | (uint64_t)mid << 32 | (uint64_t)hi << 36;
}

static int parse(uint64_t msg, uint64_t size, Frame *f, IpcRequest *rq) {
    memset(rq, 0, sizeof *rq);
    f->w = (uint32_t *)(uintptr_t)msg;
    f->size = size;
    uint32_t w0 = f->w[0], w1 = f->w[1];
    rq->type = w0 & 0xffff;
    rq->nx = w0 >> 16 & 15;
    rq->na = w0 >> 20 & 15;
    rq->nb = w0 >> 24 & 15;
    rq->nw = w0 >> 28 & 15;
    f->raw_words = w1 & 0x3ff;
    f->c_flags = w1 >> 10 & 15;
    f->c_off = w1 >> 20 & 0x7ff;
    uint32_t i = 2;
    if (w1 >> 31) {
        uint32_t sh = f->w[i++];
        rq->send_pid = sh & 1;
        rq->ncopy = sh >> 1 & 15;
        rq->nmove = sh >> 5 & 15;
        if (rq->send_pid) {
            rq->pid = kern_process_id();   // the kernel writes the sender's process id over the placeholder
            i += 2;
        }
        if (rq->ncopy > IPC_MAX_DESC || rq->nmove > IPC_MAX_DESC) return 0;
        for (int k = 0; k < rq->ncopy; k++) rq->copy[k] = f->w[i++];
        for (int k = 0; k < rq->nmove; k++) rq->move[k] = f->w[i++];
    }
    if (rq->nx > IPC_MAX_DESC || rq->na > IPC_MAX_DESC || rq->nb > IPC_MAX_DESC || rq->nw > IPC_MAX_DESC) return 0;
    for (int k = 0; k < rq->nx; k++, i += 2) {
        uint32_t a = f->w[i], lo = f->w[i + 1];
        rq->x_index[k] = (a & 0x3f) | (a >> 3 & 0x1c0);
        rq->x[k] = (IpcBuf){desc_addr(lo, a >> 12 & 15, a >> 6 & 63), a >> 16};
    }
    IpcBuf *maps[3] = {rq->a, rq->b, rq->w};
    int counts[3] = {rq->na, rq->nb, rq->nw};
    for (int t = 0; t < 3; t++)
        for (int k = 0; k < counts[t]; k++, i += 3) {
            uint32_t sz = f->w[i], lo = f->w[i + 1], x = f->w[i + 2];
            maps[t][k] = (IpcBuf){desc_addr(lo, x >> 28 & 15, x >> 2 & 0x3fffff), (uint64_t)sz | (uint64_t)(x >> 24 & 15) << 32};
        }
    f->raw_off = i * 4;
    uint32_t c_at = f->c_off ? f->c_off : i + f->raw_words;
    rq->nc = f->c_flags > 2 ? (int)f->c_flags - 2 : f->c_flags == 2 ? 1 : 0;
    if (rq->nc > IPC_MAX_DESC) return 0;
    for (int k = 0; k < rq->nc; k++) {
        uint32_t lo = f->w[c_at + 2 * k], hi = f->w[c_at + 2 * k + 1];
        rq->c[k] = (IpcBuf){(uint64_t)lo | (uint64_t)(hi & 0xffff) << 32, hi >> 16};
    }
    return (uint64_t)(c_at + 2 * rq->nc) * 4 <= size;
}

// ---- response writing
static void respond(Frame *f, const IpcRequest *rq, IpcResponse *rs, int tipc, int domain, const uint32_t *ids, int nids) {
    uint32_t *w = f->w;
    int nxw = 0;
    for (int k = 0; k < rq->nc; k++) nxw += rs->c_written[k] != 0;
    int special = rs->ncopy || rs->nmove;
    uint32_t i = 2;
    if (special) {
        w[i++] = (uint32_t)rs->ncopy << 1 | (uint32_t)rs->nmove << 5;
        for (int k = 0; k < rs->ncopy; k++) w[i++] = rs->copy[k];
        for (int k = 0; k < rs->nmove; k++) w[i++] = rs->move[k];
    }
    for (int k = 0, n = 0; k < rq->nc; k++) {
        if (!rs->c_written[k]) continue;
        uint64_t a = rq->c[k].addr, s = rs->c_written[k];
        w[i++] = (uint32_t)(n++ & 0x3f) | (uint32_t)(a >> 36 & 63) << 6 | (uint32_t)(a >> 32 & 15) << 12 | (uint32_t)s << 16;
        w[i++] = (uint32_t)a;
    }
    uint32_t raw = i * 4, start = raw;
    uint8_t *p = (uint8_t *)w;
    if (tipc) {
        memcpy(p + raw, &rs->result, 4);
        memcpy(p + raw + 4, rs->out, rs->out_size);
        raw += 4 + rs->out_size;
    } else {
        raw = (raw + 15) & ~15u;
        if (domain) {
            uint32_t dh[4] = {(uint32_t)nids, 0, 0, 0};
            memcpy(p + raw, dh, 16);
            raw += 16;
        }
        uint32_t h[4] = {SFCO, 0, rs->result, 0};
        memcpy(p + raw, h, 16);
        raw += 16;
        memcpy(p + raw, rs->out, rs->out_size);
        raw += rs->out_size;
        if (domain) {
            memcpy(p + raw, ids, (size_t)nids * 4);
            raw += (uint32_t)nids * 4;
        }
    }
    uint32_t words = (raw - start + 3) / 4;
    w[0] = (rq->type & 0xffff) | (uint32_t)nxw << 16;
    w[1] = words | (special ? 1u << 31 : 0);
}

// ---- sessions
// A domain's object table belongs to the domain, not to one session: CloneCurrentObject on a domain session gives a
// second session to the same domain (Atmosphère's sf::hipc server clones the session's object holder, which is the
// domain), and the SDK's session pool sends the same object ids through either. g_domain_lock guards every table.
typedef struct {
    int refs;
    IpcObject *objs[MAX_DOMAIN];   // domain object id k+1
} Domain;
static PlatMutex g_domain_lock = PLAT_MUTEX_INIT;

typedef struct {
    PlatMutex lock;                // one request at a time per session
    IpcObject *root;
    Domain *dom;                   // NULL until ConvertCurrentObjectToDomain
} Session;

static uint32_t session_request(void *obj, uint64_t msg, uint64_t size);
static void session_close(void *obj) {
    Session *s = obj;
    ipc_object_unref(s->root);
    if (s->dom) {
        plat_mutex_lock(&g_domain_lock);
        int last = --s->dom->refs == 0;
        plat_mutex_unlock(&g_domain_lock);
        if (last) {
            for (int i = 0; i < MAX_DOMAIN; i++) ipc_object_unref(s->dom->objs[i]);
            free(s->dom);
        }
    }
    free(s);
}
static const KSessionOps OPS = {"ipc", session_request, session_close};

static KObject *session_new(IpcObject *o, Domain *dom) {
    Session *s = calloc(1, sizeof *s);
    if (!s) {
        rt_say("ipc: no host memory for a session");
        plat_exit(70);
    }
    obj_ref(o);
    s->root = o;
    if (dom) {
        plat_mutex_lock(&g_domain_lock);
        dom->refs++;
        plat_mutex_unlock(&g_domain_lock);
        s->dom = dom;
    }
    return kern_session_new(&OPS, s);
}

KObject *ipc_session_new(IpcObject *o) { return session_new(o, NULL); }

static int domain_add(Domain *d, IpcObject *o, uint32_t *id) {
    plat_mutex_lock(&g_domain_lock);
    for (int i = 0; i < MAX_DOMAIN; i++)
        if (!d->objs[i]) {
            d->objs[i] = o;
            *id = (uint32_t)i + 1;
            plat_mutex_unlock(&g_domain_lock);
            return 1;
        }
    plat_mutex_unlock(&g_domain_lock);
    return 0;
}

// The object with domain id `id`, with a new reference; NULL when there is none. take: also removes it (a close).
static IpcObject *domain_get(Domain *d, uint32_t id, int take) {
    if (!id || id > MAX_DOMAIN) return NULL;
    plat_mutex_lock(&g_domain_lock);
    IpcObject *o = d->objs[id - 1];
    if (o && take) d->objs[id - 1] = NULL;
    else if (o) obj_ref(o);
    plat_mutex_unlock(&g_domain_lock);
    return o;
}

IpcObject *ipc_in_object(const IpcRequest *rq, int k) {
    if (!rq->domain || k < 0 || k >= rq->nin_objects) return NULL;
    return domain_get(rq->domain, rq->in_objects[k], 0);
}

// The objects a command returned become sessions (move handles) or, answering a domain message, new object ids of
// the domain. A control request is never a domain message: CloneCurrentObject answers with a handle.
static uint32_t hand_out(Session *s, int domain_msg, IpcResponse *rs, uint32_t *ids, int *nids) {
    *nids = 0;
    for (int k = 0; k < rs->nobjects; k++) {
        IpcObject *o = rs->objects[k];
        if (domain_msg) {
            if (!domain_add(s->dom, o, &ids[(*nids)++])) return R_OUT_OF_RESOURCE;
            continue;
        }
        KObject *ks = ipc_session_new(o);
        ipc_object_unref(o);
        uint32_t h, r = kern_handle_add(ks, &h);
        kern_obj_unref(ks);
        if (r) return r;
        rs->move[rs->nmove++] = h;
    }
    return R_OK;
}

static void dispatch(IpcObject *o, uint32_t cmd, const IpcRequest *rq, IpcResponse *rs) {
    const IpcInterface *it = o->iface;
    for (int i = 0; i < it->ncmds; i++) {
        if (it->cmds[i].id != cmd) continue;
        count(it->name, cmd, it->cmds[i].name);
        if (g_trace) rt_log("ipc: %s cmd %u %s (in %u bytes)", it->name, cmd, it->cmds[i].name, rq->in_size);
        it->cmds[i].fn(o, rq, rs);
        if (g_trace) rt_log("ipc: %s cmd %u -> %#x", it->name, cmd, rs->result);
        return;
    }
    count(it->name, cmd, "(not implemented)");
    char hex[3 * 32 + 1] = "";
    for (uint32_t i = 0; i < rq->in_size && i < 32; i++) snprintf(hex + 3 * i, 4, " %02x", rq->in[i]);
    rt_say("ipc: %s command %u is not implemented here (the console's service has it): add it to the service's "
           "table (in %u bytes:%s; pid %d, copy %d, move %d, objects %d; buffers A %d B %d X %d C %d)",
           it->name, cmd, rq->in_size, hex, rq->send_pid, rq->ncopy, rq->nmove, rq->nin_objects, rq->na, rq->nb,
           rq->nx, rq->nc);
    kern_backtrace("ipc: caller");
    kern_exit_process(79, "an unimplemented service command was reached");
}

static void control(Session *s, uint32_t cmd, const IpcRequest *rq, IpcResponse *rs) {
    static const char *names[] = {"ConvertCurrentObjectToDomain", "CopyFromCurrentDomain", "CloneCurrentObject",
                                  "QueryPointerBufferSize", "CloneCurrentObjectEx"};
    count("(control)", cmd, cmd < 5 ? names[cmd] : "(unknown)");
    if (cmd == 0) {             // the session becomes a domain whose object 1 is the current object
        uint32_t id = 1;
        if (!s->dom) {
            s->dom = calloc(1, sizeof *s->dom);
            if (!s->dom) {
                rt_say("ipc: no host memory for a domain");
                plat_exit(70);
            }
            s->dom->refs = 1;
            s->dom->objs[0] = s->root;
            obj_ref(s->root);
        }
        IPC_OUT(rs, id);
    } else if (cmd == 2 || cmd == 4) {   // a new session to the same object (or the same domain), moved back
        KObject *ks = session_new(s->root, s->dom);
        uint32_t h;
        rs->result = kern_handle_add(ks, &h);
        kern_obj_unref(ks);
        if (!rs->result) rs->move[rs->nmove++] = h;
    } else if (cmd == 3) {
        uint16_t n = s->root->iface->pointer_buffer_size;
        IPC_OUT(rs, n);
    } else {
        (void)rq;
        rt_say("ipc: control request %u is not implemented here", cmd);
        kern_exit_process(79, "an unimplemented control request was reached");
    }
}

static uint32_t session_request(void *obj, uint64_t msg, uint64_t size) {
    Session *s = obj;
    if (g_trace < 0) g_trace = cfg_bool("trace-ipc");
    Frame f;
    IpcRequest rq;
    if (!parse(msg, size, &f, &rq)) {
        rt_say("ipc: a malformed message to %s", s->root->iface->name);
        kern_exit_process(79, "malformed IPC message");
    }
    if (rq.nmove) {
        rt_say("ipc: a request to %s moves handles to the service; not implemented", s->root->iface->name);
        kern_exit_process(79, "IPC request with move handles");
    }
    static IpcResponse zero;
    IpcResponse rs = zero;
    uint32_t ids[IPC_MAX_DESC];
    int nids = 0;
    plat_mutex_lock(&s->lock);
    const uint8_t *raw = (const uint8_t *)f.w + f.raw_off;
    if (rq.type == 2 || rq.type == 15) {   // close (CMIF / TIPC): the server ends the session
        count(s->root->iface->name, rq.type, "(close)");
        plat_mutex_unlock(&s->lock);
        return R_OK;
    }
    if (s->root->iface->tipc || rq.type >= 16) {
        rq.cmd = rq.type - 16;
        rq.in = raw;
        rq.in_size = f.raw_words * 4;
        dispatch(s->root, rq.cmd, &rq, &rs);
        uint32_t r = hand_out(s, 0, &rs, ids, &nids);
        if (r) rs.result = r;
        respond(&f, &rq, &rs, 1, 0, NULL, 0);
        plat_mutex_unlock(&s->lock);
        return R_OK;
    }
    const uint8_t *d = (const uint8_t *)(((uintptr_t)raw + 15) & ~(uintptr_t)15);
    const uint8_t *end = raw + f.raw_words * 4;
    IpcObject *target = s->root;
    obj_ref(target);
    int domain_msg = s->dom && (rq.type == 4 || rq.type == 6);
    if (domain_msg) {
        uint8_t dtype = d[0], nobj = d[1];
        uint16_t dsize = (uint16_t)(d[2] | d[3] << 8);
        uint32_t id;
        memcpy(&id, d + 4, 4);
        ipc_object_unref(target);
        target = domain_get(s->dom, id, dtype == 2);
        if (!target) {
            rt_say("ipc: domain message to unknown object %u of %s", id, s->root->iface->name);
            kern_exit_process(79, "IPC domain object not found");
        }
        if (dtype == 2) {   // close one object of the domain
            count(target->iface->name, 0xffffffffu, "(domain close)");
            ipc_object_unref(target);
            respond(&f, &rq, &rs, 0, 1, NULL, 0);
            plat_mutex_unlock(&s->lock);
            return R_OK;
        }
        d += 16;
        rq.nin_objects = nobj > IPC_MAX_DESC ? IPC_MAX_DESC : nobj;
        memcpy(rq.in_objects, d + dsize, (size_t)rq.nin_objects * 4);
        rq.domain = s->dom;
        end = d + dsize;
    }
    uint32_t magic, cmd;
    memcpy(&magic, d, 4);
    memcpy(&cmd, d + 8, 4);
    if (magic != SFCI) {
        rt_say("ipc: a request to %s without the SFCI header", target->iface->name);
        kern_exit_process(79, "malformed CMIF request");
    }
    rq.cmd = cmd;
    rq.in = d + 16;
    rq.in_size = end > d + 16 ? (uint32_t)(end - d - 16) : 0;
    if (rq.type == 5 || rq.type == 7) control(s, cmd, &rq, &rs);
    else dispatch(target, cmd, &rq, &rs);
    ipc_object_unref(target);
    uint32_t r = hand_out(s, domain_msg, &rs, ids, &nids);
    if (r) rs.result = r;
    respond(&f, &rq, &rs, 0, domain_msg, ids, nids);
    plat_mutex_unlock(&s->lock);
    return R_OK;
}

// ---- the "sm:" port. doc: docs/dev/reference/services.md#sm
static uint32_t sm_connect(KObject **out);
extern IpcObject *sm_root(void);
static uint32_t sm_connect(KObject **out) {
    IpcObject *o = sm_root();
    *out = ipc_session_new(o);
    ipc_object_unref(o);
    return R_OK;
}

void services_register_all(void);

void ipc_init(void) {
    kern_port_register("sm:", sm_connect);
    services_register_all();
}
