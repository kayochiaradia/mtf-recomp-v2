// IPC to system services: named ports, client sessions and svcSendSyncRequest. doc: docs/dev/reference/kernel.md#ipc
//
// On the console a request blocks the client thread while another process (the service) answers it. Here the
// service is host code (sdk/ipc registers the ports and serves the sessions): the request is served on the client's
// own host thread, outside the kernel lock. With ipc-yield (the default) the client gives its virtual core up while
// it is served, as a client blocked in IPC does on the console. New in mtf-recomp-v2: mkw-recomp made these SVCs a
// fatal error and replaced every SDK function that reaches them by name.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "base/cfg_hooks.h"
#include "base/log.h"
#include "base/result.h"
#include "kern_int.h"
#include "memory/mem.h"

typedef struct { KObject obj; const KSessionOps *ops; void *svc; } Session;

static void session_destroy(KObject *o) {
    Session *s = (Session *)o;
    if (s->ops->close) s->ops->close(s->svc);
    free(s);
}

KObject *kern_session_new(const KSessionOps *ops, void *obj) {
    Session *s = calloc(1, sizeof *s);
    if (!s) {
        rt_say("kernel: no host memory for a session");
        plat_exit(70);
    }
    obj_init(&s->obj, KO_SESSION, session_destroy, NULL);
    s->ops = ops;
    s->svc = obj;
    return &s->obj;
}

void *kern_session_obj(KObject *session, const KSessionOps **ops) {
    Session *s = (Session *)session;
    if (ops) *ops = s->ops;
    return s->svc;
}

#define MAX_PORTS 16
static struct { char name[16]; KPortConnect connect; } ports[MAX_PORTS];
static int nports;

void kern_port_register(const char *name, KPortConnect connect) {
    if (nports == MAX_PORTS || strlen(name) > 11) {
        rt_say("kernel: cannot register port \"%s\" (table full or name longer than 11 characters)", name);
        plat_exit(70);
    }
    snprintf(ports[nports].name, sizeof ports[nports].name, "%s", name);
    ports[nports++].connect = connect;
}

// svcConnectToNamedPort: the name is at most 11 characters plus its terminator in guest memory.
uint32_t ipc_connect_named(uint64_t name_addr, uint32_t *out) {
    char name[13] = {0};
    for (int i = 0; i < 12; i++) {
        if (!mem_guest_ok(name_addr + (uint64_t)i, 1, 0)) return R_INVALID_POINTER;
        name[i] = *(const char *)(uintptr_t)(name_addr + (uint64_t)i);
        if (!name[i]) break;
        if (i == 11) return R_OUT_OF_RANGE;
    }
    for (int i = 0; i < nports; i++) {
        if (strcmp(ports[i].name, name)) continue;
        KObject *s;
        uint32_t r = ports[i].connect(&s);
        if (r) return r;
        r = kern_handle_add(s, out);
        kern_obj_unref(s);
        rt_log("ipc: ConnectToNamedPort \"%s\" -> handle %#x (%#x)", name, r ? 0 : *out, r);
        return r;
    }
    // Horizon answers NotFound for a port nobody registered; reaching one means a service the host lacks
    rt_say("ipc: ConnectToNamedPort \"%s\": no such port on this host (the console has it): add its service", name);
    kern_exit_process(72, "an unimplemented named port was reached");
}

static int g_yield = -1;            // atomic: the kernel's copy of ipc-yield; -1 before kern_ipc_settings
static int g_unpacking;
static uint64_t g_requests, g_yields;   // atomic: requests sent, and those whose thread gave its core up meanwhile

static void on_yield(void *ctx, const char *key, const char *value) {
    (void)ctx, (void)key;
    int on = strtoll(value, NULL, 0) != 0;
    if (__atomic_exchange_n(&g_yield, on, __ATOMIC_RELAXED) == on) return;
    uint64_t n, y;
    kern_ipc_counts(&n, &y);
    rt_log("ipc: a request's thread gives its core up %s (ipc-yield); so far %llu of %llu requests did",
           on ? "on" : "off", (unsigned long long)y, (unsigned long long)n);
}

void kern_ipc_counts(uint64_t *requests, uint64_t *yielded) {
    *requests = __atomic_load_n(&g_requests, __ATOMIC_RELAXED);
    *yielded = __atomic_load_n(&g_yields, __ATOMIC_RELAXED);
}

void kern_ipc_settings(void) {
    cfg_watch("ipc-yield", on_yield, NULL);
    __atomic_store_n(&g_yield, cfg_bool("ipc-yield"), __ATOMIC_RELAXED);
}

// One unpacker shares the main thread's virtual core. It needs a chance to read the boot arguments
// before the creator reuses its stack. Keep the player's setting intact for the game itself.
// doc: docs/dev/reference/threads.md#creating-and-starting
void kern_ipc_unpacking(int active) {
    __atomic_store_n(&g_unpacking, active, __ATOMIC_RELEASE);
}

int kern_ipc_yield_on(void) {
    if (__atomic_load_n(&g_unpacking, __ATOMIC_ACQUIRE)) return 1;
    int on = __atomic_load_n(&g_yield, __ATOMIC_RELAXED);
    return on < 0 ? cfg_bool("ipc-yield") : on;
}

uint32_t ipc_send_sync(RtThread *t, uint32_t h, uint64_t msg, uint64_t size) {
    KObject *o = kern_handle_get(h, KO_SESSION);
    if (!o) return R_INVALID_HANDLE;
    if (!mem_guest_ok(msg, size, 1)) {
        kern_obj_unref(o);
        return R_INVALID_CURRENT_MEMORY;
    }
    Session *s = (Session *)o;
    int yield = kern_ipc_yield_on() && t;   // once per request: a change waits for the next one
    __atomic_add_fetch(&g_requests, 1, __ATOMIC_RELAXED);
    if (yield) __atomic_add_fetch(&g_yields, 1, __ATOMIC_RELAXED);
    if (yield) {
        kern_lock();
        t->wait_kind = WK_IPC;
        core_put_locked(t);
        kern_unlock();
    }
    uint32_t r = s->ops->request(s->svc, msg, size);
    if (yield) {
        kern_lock();
        t->wait_kind = WK_NONE;
        core_take_locked(t);
        kern_unlock();
    }
    kern_obj_unref(o);
    return r;
}
