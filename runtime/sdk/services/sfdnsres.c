// Offline resolver. Localhost and numeric IPv4 never require a DNS packet.
#include <stdio.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include "memory/mem.h"
#include "services.h"

static int read_text(IpcBuf b, char *text, size_t cap) {
    text[0] = 0;
    if (!b.size) return 1;
    size_t n = b.size < cap ? (size_t)b.size : cap;
    if (!mem_guest_ok(b.addr, n, 0)) return 0;
    memcpy(text, (void *)(uintptr_t)b.addr, n);
    return memchr(text, 0, n) != NULL;
}
static int put(const IpcRequest *q, IpcResponse *s, int k, const void *p, size_t n) {
    return ipc_out_buffer(q, k).size >= n && ipc_write_out(q, s, k, p, n) == n;
}
static int local_name(const char *name) {
    static const char local[] = "localhost";
    for (size_t i = 0; i < sizeof local - 1; i++)
        if ((name[i] | 32) != local[i]) return 0;
    return !name[9] || (name[9] == '.' && !name[10]);
}
static int ipv4(const char *s, uint8_t ip[4]) {
    for (int i = 0; i < 4; i++) {
        if (*s < '0' || *s > '9') return 0;
        unsigned n = 0;
        do {
            n = n*10 + (unsigned)(*s++ - '0');
            if (n > 255) return 0;
        } while (*s >= '0' && *s <= '9');
        ip[i] = (uint8_t)n;
        if (i != 3 && *s++ != '.') return 0;
    }
    return !*s;
}
static uint32_t be32(const uint8_t *p) {
    return (uint32_t)p[0]<<24 | (uint32_t)p[1]<<16 | (uint32_t)p[2]<<8 | p[3];
}
static void word(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v>>24); p[1] = (uint8_t)(v>>16); p[2] = (uint8_t)(v>>8); p[3] = (uint8_t)v;
}

static int service_port(const char *s, int *port) {
    if (!strcmp(s, "http")) { *port = 80; return 1; }
    if (!strcmp(s, "https")) { *port = 443; return 1; }
    *port = 0;
    while (*s) {
        if (*s < '0' || *s > '9' || (*port = *port * 10 + (*s++ - '0')) > 65535) return 0;
    }
    return 1;
}

// doc: docs/dev/reference/network.md#name-resolution
static int addresses(const IpcRequest *q, IpcResponse *s, uint32_t *written) {
    char host[256], service[64];
    if (!read_text(ipc_in_buffer(q, 0), host, sizeof host) ||
        !read_text(ipc_in_buffer(q, 1), service, sizeof service)) return 4;
    int family = 0, type = 0, proto = 0, flags = 0, port;
    IpcBuf h = ipc_in_buffer(q, 2);
    if (h.size) {
        if (h.size < 4 || !mem_guest_ok(h.addr, 4, 0)) return 4;
        const uint8_t *p = (void *)(uintptr_t)h.addr;
        if (be32(p)) {
            if (be32(p) != 0xbeefcafe || h.size < 24 || !mem_guest_ok(h.addr, 24, 0)) return 4;
            flags = be32(p+4); family = be32(p+8); type = be32(p+12); proto = be32(p+16);
        }
    }
    if (family && family != 2) return 5;
    if (type && type != 1 && type != 2) return 10;
    if ((proto && proto != 17 && proto != 6) || (type == 1 && proto == 17) || (type == 2 && proto == 6)) return 13;
    if (!host[0] && !service[0]) return 8;
    if (!service_port(service, &port)) return 9;
    if ((flags & 8) && (*service < '0' || *service > '9') && *service) return 8;
    uint8_t ip[4] = {127,0,0,1};
    if (!host[0] && (flags & 1)) memset(ip, 0, 4);
    if (host[0] && !ipv4(host, ip)) {
        if ((flags & 4) || !local_name(host)) return 8;
        memcpy(ip, (uint8_t[]){127,0,0,1}, 4);
    }
    uint8_t buf[640] = {0};
    size_t n = 0;
    for (int t = 1; t <= 2; t++) {
        int protocol = t == 1 ? 6 : 17;
        if ((type && t != type) || (proto && proto != protocol)) continue;
        uint8_t *p = buf + n;
        word(p, 0xbeefcafe); word(p+4, flags); word(p+8, 2); word(p+12, t); word(p+16, protocol); word(p+20, 16);
        p[24] = 16; p[25] = 2;
        p[26] = (uint8_t)port; p[27] = (uint8_t)(port>>8);
        for (int j = 0; j < 4; j++) p[28+j] = ip[3-j];
        n += 40;
        if ((flags & 2) && n == 40) { size_t len = strlen(host); memcpy(buf+n, host, len); n += len; }
        n++;
    }
    n += 4; // list terminator
    if (!put(q, s, 0, buf, n)) return 14; // EAI_OVERFLOW
    *written = (uint32_t)n;
    return 0;
}
static void addr_info(IpcObject *o, const IpcRequest *q, IpcResponse *s) {
    uint32_t size = 0;
    int err = addresses(q, s, &size);
    uint32_t legacy[] = {0, err, size}, options[] = {size, err, 0, 0};
    if (q->cmd == 6) IPC_OUT(s, legacy);
    else IPC_OUT(s, options);
}
static void host_info(IpcObject *o, const IpcRequest *q, IpcResponse *s) {
    char host[256] = "";
    uint8_t ip[4] = {127,0,0,1};
    IpcBuf b = ipc_in_buffer(q, 0);
    int found = 0;
    if (q->cmd == 2 || q->cmd == 10) {
        found = read_text(b, host, sizeof host) && (local_name(host) || ipv4(host, ip));
    } else if (b.size == 4 && mem_guest_ok(b.addr, 4, 0) && !memcmp((void *)(uintptr_t)b.addr, ip, 4)) {
        strcpy(host, "localhost");
        found = 1;
    }
    uint32_t size = 0;
    if (found) {
        uint8_t out[280] = {0};
        size_t n = strlen(host)+1;
        memcpy(out, host, n);
        out[n+5] = 2; out[n+7] = 4; out[n+11] = 1;
        for (int j = 0; j < 4; j++) out[n+12+j] = ip[3-j];
        if (put(q, s, 0, out, n+16)) size = (uint32_t)n+16;
    }
    int err = !found ? 1 : size ? 0 : -1;
    int sys = found && !size ? 28 : 0;
    int legacy[] = {err,sys,(int)size}, opts[] = {(int)size,err,sys};
    if (q->cmd < 10) IPC_OUT(s, legacy);
    else IPC_OUT(s, opts);
}
static void reverse(IpcObject *o, const IpcRequest *q, IpcResponse *s) {
    IpcBuf b = ipc_in_buffer(q, 0);
    int flags, err = 5;
    if (ipc_in(q, &flags, 0, 4) && b.size >= 16 && mem_guest_ok(b.addr, 16, 0)) {
        uint8_t a[16];
        memcpy(a, (void *)(uintptr_t)b.addr, 16);
        if (a[1] == 2) {
            char host[24], port[8];
            int local = !memcmp(a+4, (uint8_t[]){127,0,0,1}, 4);
            if (local && !(flags & 2)) strcpy(host, "localhost");
            else snprintf(host, sizeof host, "%u.%u.%u.%u", a[4],a[5],a[6],a[7]);
            snprintf(port, sizeof port, "%u", (unsigned)a[2]*256+a[3]);
            err = !local && (flags & 4) ? 8 : 0;
            if (!err && ((ipc_out_buffer(q,0).size && !put(q,s,0,host,strlen(host)+1)) ||
                         (ipc_out_buffer(q,1).size && !put(q,s,1,port,strlen(port)+1)))) err = 14;
        }
    }
    int legacy[] = {0,err}, opts[] = {err,0,0};
    if (q->cmd == 7) IPC_OUT(s, legacy);
    else IPC_OUT(s, opts);
}

static void error_string(IpcObject *o, const IpcRequest *q, IpcResponse *s) {
    static const char *const gai[] = {"Success","Address family for hostname not supported","Temporary failure in name resolution",
        "Invalid value for ai_flags","Non-recoverable failure in name resolution","ai_family not supported",
        "Memory allocation failure","No address associated with hostname","hostname nor servname provided, or not known",
        "servname not supported for ai_socktype","ai_socktype not supported","System error","Invalid hints","Unknown protocol",
        "Argument buffer overflow"};
    static const char *const errors[] = {"Resolver Error 0","Unknown host","Host name lookup failure",
                                         "Unknown server error","No address associated with name"};
    unsigned e;
    if (!ipc_in(q, &e, 0, 4)) { s->result = R_INVALID_SIZE; return; }
    const char *msg = "Unknown error";
    if (q->cmd == 5 && e < (unsigned)COUNT(gai)) msg = gai[e];
    if (q->cmd == 4 && e < (unsigned)COUNT(errors)) msg = errors[e];
    if (!put(q,s,0,msg,strlen(msg)+1)) s->result = R_INVALID_SIZE;
}
static void cancel(IpcObject *o, const IpcRequest *q, IpcResponse *s) {
    static atomic_uint next = 1;
    if (!q->send_pid) { s->result = R_INVALID_HANDLE; return; }
    if (q->cmd == 8) {
        uint32_t id = atomic_fetch_add(&next, 1);
        IPC_OUT(s, id);
    } // Local lookups complete inside the request. Nothing remains queued to cancel.
}

static const IpcCommand CMDS[] = {
    {2,"GetHostByNameRequest",host_info}, {3,"GetHostByAddrRequest",host_info},
    {4,"GetHostStringErrorRequest",error_string}, {5,"GetGaiStringErrorRequest",error_string},
    {6,"GetAddrInfoRequest",addr_info}, {7,"GetNameInfoRequest",reverse},
    {8,"GetCancelHandleRequest",cancel}, {9,"CancelRequest",cancel},
    {10,"GetHostByNameRequestWithOptions",host_info}, {11,"GetHostByAddrRequestWithOptions",host_info},
    {12,"GetAddrInfoRequestWithOptions",addr_info}, {13,"GetNameInfoRequestWithOptions",reverse},
};
static const IpcInterface RESOLVER = {"sfdnsres (nn::socket::resolver::IResolver)", CMDS, COUNT(CMDS), 0, 0, NULL};
IpcObject *sfdnsres_new(void) { return ipc_object_new(&RESOLVER,NULL); }
