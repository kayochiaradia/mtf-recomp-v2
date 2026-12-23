// Bluetooth LE on Linux (see plat_ble.h): BlueZ over the system D-Bus. doc: docs/dev/reference/switch2-bluetooth.md#the-transport
//
// Ported from mkw-recomp's runtime/input/linux_switch2.c @ d44ba714 (MIT, Copyright (c) 2026 Adrià: THIRD_PARTY_NOTICES.md):
// which of BlueZ's interfaces are used and how, and libdbus-1 loaded at run time, its few types and calls declared here
// (dbus 1.12's dbus-message.h and dbus-errors.h). Ours: a transport that knows no controller, and three connections to
// the bus: "events" for signals, "calls" for what waits for an answer, "writes" for what does not. A thread that waits
// on a connection keeps the others from sending on it: on one connection a command took seconds to leave.
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "platform/plat_ble.h"
#include "platform/platform.h"

typedef struct DBusConnection DBusConnection;
typedef struct DBusMessage DBusMessage;
typedef struct DBusPendingCall DBusPendingCall;
typedef struct { void *a, *b; uint32_t c; int d[8], e; void *f, *g; } Iter;            // DBusMessageIter
typedef struct { const char *name, *message; unsigned bits; void *padding; } BusError;   // DBusError

#define DBUS_FNS(X)                                                                                                    \
    X(int, threads_init_default, (void))                                                                               \
    X(DBusConnection *, bus_get_private, (int, BusError *))                                                            \
    X(void, connection_set_exit_on_disconnect, (DBusConnection *, unsigned))                                           \
    X(void, connection_close, (DBusConnection *))                                                                      \
    X(void, connection_unref, (DBusConnection *))                                                                      \
    X(void, error_init, (BusError *))                                                                                  \
    X(void, error_free, (BusError *))                                                                                  \
    X(void, bus_add_match, (DBusConnection *, const char *, BusError *))                                               \
    X(unsigned, connection_send, (DBusConnection *, DBusMessage *, uint32_t *))                                        \
    X(unsigned, connection_send_with_reply, (DBusConnection *, DBusMessage *, DBusPendingCall **, int))                \
    X(void, connection_flush, (DBusConnection *))                                                                      \
    X(unsigned, connection_read_write, (DBusConnection *, int))                                                        \
    X(unsigned, connection_read_write_dispatch, (DBusConnection *, int))                                               \
    X(DBusMessage *, connection_pop_message, (DBusConnection *))                                                       \
    X(unsigned, pending_call_get_completed, (DBusPendingCall *))                                                       \
    X(DBusMessage *, pending_call_steal_reply, (DBusPendingCall *))                                                    \
    X(void, pending_call_cancel, (DBusPendingCall *))                                                                  \
    X(void, pending_call_unref, (DBusPendingCall *))                                                                   \
    X(DBusMessage *, message_new_method_call, (const char *, const char *, const char *, const char *))                \
    X(void, message_set_no_reply, (DBusMessage *, unsigned))                                                           \
    X(void, message_unref, (DBusMessage *))                                                                            \
    X(int, message_get_type, (DBusMessage *))                                                                          \
    X(unsigned, message_is_signal, (DBusMessage *, const char *, const char *))                                        \
    X(const char *, message_get_path, (DBusMessage *))                                                                 \
    X(void, message_iter_init_append, (DBusMessage *, Iter *))                                                         \
    X(unsigned, message_iter_append_basic, (Iter *, int, const void *))                                                \
    X(unsigned, message_iter_append_fixed_array, (Iter *, int, const void *, int))                                     \
    X(unsigned, message_iter_open_container, (Iter *, int, const char *, Iter *))                                      \
    X(unsigned, message_iter_close_container, (Iter *, Iter *))                                                        \
    X(unsigned, message_iter_init, (DBusMessage *, Iter *))                                                            \
    X(int, message_iter_get_arg_type, (Iter *))                                                                        \
    X(void, message_iter_get_basic, (Iter *, void *))                                                                  \
    X(void, message_iter_recurse, (Iter *, Iter *))                                                                    \
    X(unsigned, message_iter_next, (Iter *))                                                                           \
    X(void, message_iter_get_fixed_array, (Iter *, void *, int *))
static struct {
#define X(ret, name, args) ret (*name) args;
    DBUS_FNS(X)
#undef X
} D;
enum { SYSTEM_BUS = 1, METHOD_RETURN = 2 };

enum { MAX_LINKS = 8, MAX_CHARS = 8, PATH = 200, QUEUE = 64 };
typedef struct {
    uint64_t address;                  // 0: free
    char dev[PATH], ch[MAX_CHARS][PATH];
    int n, gone;                       // gone: BlueZ said so
    const char *const *uuid;           // while plat_ble_connect looks for them
} Link;
static struct {
    PlatMutex lock;                    // the links
    DBusConnection *events, *calls, *writes;
    char adapter[PATH];
    uint8_t own[6];
    uint16_t company;
    Link link[MAX_LINKS];
    PlatBleEvent q[QUEUE];             // plat_ble_next's thread's own: one message may hold several
    int head, count;
    int cancel;                        // atomic
} g;
#define DEVICE "org.bluez.Device1"
#define CHARACTERISTIC "org.bluez.GattCharacteristic1"
#define DESCRIPTOR "org.bluez.GattDescriptor1"
#define ADAPTER "org.bluez.Adapter1"
#define PROPERTIES "org.freedesktop.DBus.Properties"
#define OBJECTS "org.freedesktop.DBus.ObjectManager"

static int load(void) {
    static void *lib;
    if (lib) return 1;
    void *h = dlopen("libdbus-1.so.3", RTLD_NOW | RTLD_LOCAL);
    if (!h) return 0;
#define X(ret, name, args)                                                                                             \
    if (!(*(void **)&D.name = dlsym(h, "dbus_" #name))) return dlclose(h), 0;
    DBUS_FNS(X)
#undef X
    D.threads_init_default();
    lib = h;
    return 1;
}

// ---- messages
static DBusMessage *method(const char *path, const char *iface, const char *name) {
    return D.message_new_method_call("org.bluez", path, iface, name);
}

// Sends m on "calls" and waits for its answer (released: m). NULL: an error, no answer in time, or cancelled.
static DBusMessage *ask(DBusMessage *m, int ms) {
    DBusPendingCall *p = NULL;
    if (!m) return NULL;
    unsigned sent = D.connection_send_with_reply(g.calls, m, &p, ms);
    D.message_unref(m);
    if (!sent || !p) return NULL;
    while (!D.pending_call_get_completed(p) && !__atomic_load_n(&g.cancel, __ATOMIC_RELAXED))
        if (!D.connection_read_write_dispatch(g.calls, 20)) break;
    DBusMessage *r = D.pending_call_get_completed(p) ? D.pending_call_steal_reply(p) : NULL;
    if (!r) D.pending_call_cancel(p);
    D.pending_call_unref(p);
    if (r && D.message_get_type(r) != METHOD_RETURN) D.message_unref(r), r = NULL;
    return r;
}
static int done(DBusMessage *m, int ms) {
    DBusMessage *r = ask(m, ms);
    if (r) D.message_unref(r);
    return r != NULL;
}
static void tell(DBusMessage *m) {   // without waiting for an answer
    if (!m) return;
    D.message_set_no_reply(m, 1);
    D.connection_send(g.writes, m, NULL);
    D.connection_flush(g.writes);
    D.message_unref(m);
}

static void append_option(Iter *dict, const char *key, int type, const void *v) {   // an entry of an a{sv}
    Iter e, var;
    const char sig[2] = {(char)type, 0};
    D.message_iter_open_container(dict, 'e', NULL, &e);
    D.message_iter_append_basic(&e, 's', &key);
    D.message_iter_open_container(&e, 'v', sig, &var);
    D.message_iter_append_basic(&var, type, v);
    D.message_iter_close_container(&e, &var);
    D.message_iter_close_container(dict, &e);
}

// WriteValue(ay, a{sv}) of a characteristic or a descriptor
static DBusMessage *write_message(const char *path, const char *iface, const uint8_t *d, size_t n, int command) {
    DBusMessage *m = method(path, iface, "WriteValue");
    Iter it, sub;
    const char *type = "command";   // without response
    if (!m) return NULL;
    D.message_iter_init_append(m, &it);
    D.message_iter_open_container(&it, 'a', "y", &sub);
    D.message_iter_append_fixed_array(&sub, 'y', &d, (int)n);
    D.message_iter_close_container(&it, &sub);
    D.message_iter_open_container(&it, 'a', "{sv}", &sub);
    if (command) append_option(&sub, "type", 's', &type);
    D.message_iter_close_container(&it, &sub);
    return m;
}

// The value of a dict entry whose key is a string: the key, and in *v the variant's content. 0: not one.
static int entry(Iter *dict, const char **key, Iter *v) {
    Iter e, var;
    D.message_iter_recurse(dict, &e);
    if (D.message_iter_get_arg_type(&e) != 's') return 0;
    D.message_iter_get_basic(&e, key);
    D.message_iter_next(&e);
    if (D.message_iter_get_arg_type(&e) != 'v') return 0;
    var = e;
    D.message_iter_recurse(&var, v);
    return 1;
}
static int bytes(Iter *v, PlatBleEvent *e) {
    Iter a;
    const uint8_t *d = NULL;
    int n = 0;
    if (D.message_iter_get_arg_type(v) != 'a') return 0;
    D.message_iter_recurse(v, &a);
    if (D.message_iter_get_arg_type(&a) != 'y') return 0;
    D.message_iter_get_fixed_array(&a, &d, &n);
    e->n = n < (int)sizeof e->data ? n : (int)sizeof e->data;
    if (e->n > 0) memcpy(e->data, d, (size_t)e->n);
    return 1;
}

// A device's address from its object path (".../dev_AA_BB_CC_DD_EE_FF"), or from its text with ':'; 0: neither
static uint64_t parse_address(const char *s) {
    const char *at = strstr(s, "/dev_");
    unsigned b[6];
    if (sscanf(at ? at + 5 : s, "%2x%*[_:]%2x%*[_:]%2x%*[_:]%2x%*[_:]%2x%*[_:]%2x", &b[0], &b[1], &b[2], &b[3], &b[4],
               &b[5]) != 6) return 0;
    uint64_t a = 0;
    for (int i = 0; i < 6; i++) a = a << 8 | b[i];
    return a;
}

// ---- events
static void queue(const PlatBleEvent *e) {
    if (g.count < QUEUE) g.q[(g.head + g.count++) % QUEUE] = *e;
}

static void mark_gone(uint64_t address) {
    plat_mutex_lock(&g.lock);
    for (int i = 0; i < MAX_LINKS; i++)
        if (g.link[i].address == address) g.link[i].gone = 1;
    plat_mutex_unlock(&g.lock);
}

static void device_changed(const char *path, Iter *props) {   // Device1's properties: a{sv}
    PlatBleEvent e = {.address = parse_address(path), .at = plat_now_ns()};
    for (; e.address && D.message_iter_get_arg_type(props) == 'e'; D.message_iter_next(props)) {
        const char *key;
        Iter v, m;
        if (!entry(props, &key, &v)) continue;
        if (!strcmp(key, "Connected") && D.message_iter_get_arg_type(&v) == 'b') {
            unsigned on = 1;
            D.message_iter_get_basic(&v, &on);
            e.kind = PLAT_BLE_GONE;
            if (!on) mark_gone(e.address), queue(&e);
        }
        if (strcmp(key, "ManufacturerData") || D.message_iter_get_arg_type(&v) != 'a') continue;
        for (D.message_iter_recurse(&v, &m); D.message_iter_get_arg_type(&m) == 'e'; D.message_iter_next(&m)) {   // a{qv}
            Iter pair, data;
            uint16_t company = 0;
            D.message_iter_recurse(&m, &pair);
            if (D.message_iter_get_arg_type(&pair) != 'q') continue;
            D.message_iter_get_basic(&pair, &company);
            D.message_iter_next(&pair);
            if (company != g.company || D.message_iter_get_arg_type(&pair) != 'v') continue;
            D.message_iter_recurse(&pair, &data);
            e.kind = PLAT_BLE_ADVERT;
            if (bytes(&data, &e)) queue(&e);
        }
    }
}

static void value_changed(const char *path, Iter *props) {
    PlatBleEvent e = {.kind = PLAT_BLE_VALUE, .characteristic = -1, .at = plat_now_ns()};
    plat_mutex_lock(&g.lock);
    for (int i = 0; i < MAX_LINKS; i++)
        for (int k = 0; g.link[i].address && k < g.link[i].n; k++)
            if (!strcmp(g.link[i].ch[k], path)) e.address = g.link[i].address, e.characteristic = k;
    plat_mutex_unlock(&g.lock);
    for (; e.characteristic >= 0 && D.message_iter_get_arg_type(props) == 'e'; D.message_iter_next(props)) {
        const char *key;
        Iter v;
        if (entry(props, &key, &v) && !strcmp(key, "Value") && bytes(&v, &e)) queue(&e);
    }
}

static void on_message(DBusMessage *m) {
    const char *path = D.message_get_path(m), *iface = "", *object = "";
    Iter it, sub;
    if (!path || !D.message_iter_init(m, &it)) return;
    if (D.message_is_signal(m, PROPERTIES, "PropertiesChanged") && D.message_iter_get_arg_type(&it) == 's') {
        D.message_iter_get_basic(&it, &iface);
        D.message_iter_next(&it);
        if (D.message_iter_get_arg_type(&it) != 'a') return;
        D.message_iter_recurse(&it, &sub);
        if (!strcmp(iface, DEVICE)) device_changed(path, &sub);
        if (!strcmp(iface, CHARACTERISTIC)) value_changed(path, &sub);
    } else if (D.message_is_signal(m, OBJECTS, "InterfacesAdded") && D.message_iter_get_arg_type(&it) == 'o') {
        D.message_iter_get_basic(&it, &object);
        D.message_iter_next(&it);
        if (D.message_iter_get_arg_type(&it) != 'a') return;
        for (D.message_iter_recurse(&it, &sub); D.message_iter_get_arg_type(&sub) == 'e'; D.message_iter_next(&sub)) {
            Iter e, props;
            D.message_iter_recurse(&sub, &e);
            D.message_iter_get_basic(&e, &iface);
            D.message_iter_next(&e);
            if (strcmp(iface, DEVICE) || D.message_iter_get_arg_type(&e) != 'a') continue;
            D.message_iter_recurse(&e, &props);
            device_changed(object, &props);
        }
    }
}

int plat_ble_next(PlatBleEvent *e, uint64_t ns) {
    for (int tried = 0; !g.count && tried < 2; tried++) {   // what has come already, else after one wait
        D.connection_read_write(g.events, tried ? (int)((ns + 999999) / 1000000) : 0);
        for (DBusMessage *m; g.count < QUEUE / 2 && (m = D.connection_pop_message(g.events)); D.message_unref(m))
            on_message(m);
    }
    if (!g.count) return 0;
    *e = g.q[g.head], g.head = (g.head + 1) % QUEUE, g.count--;
    return 1;
}

// ---- BlueZ's objects: fn for every interface of every one of them, with its properties
typedef void (*ObjectFn)(const char *path, const char *iface, Iter *props, void *ctx);
static void each_object(ObjectFn fn, void *ctx) {
    DBusMessage *r = ask(method("/", OBJECTS, "GetManagedObjects"), 5000);   // a{oa{sa{sv}}}
    Iter it, objs, obj, ifaces, iface, props;
    if (r && D.message_iter_init(r, &it) && D.message_iter_get_arg_type(&it) == 'a')
        for (D.message_iter_recurse(&it, &objs); D.message_iter_get_arg_type(&objs) == 'e'; D.message_iter_next(&objs)) {
            const char *path, *name;
            D.message_iter_recurse(&objs, &obj);
            D.message_iter_get_basic(&obj, &path);
            D.message_iter_next(&obj);
            for (D.message_iter_recurse(&obj, &ifaces); D.message_iter_get_arg_type(&ifaces) == 'e';
                 D.message_iter_next(&ifaces)) {
                D.message_iter_recurse(&ifaces, &iface);
                D.message_iter_get_basic(&iface, &name);
                D.message_iter_next(&iface);
                D.message_iter_recurse(&iface, &props);
                fn(path, name, &props, ctx);
            }
        }
    if (r) D.message_unref(r);
}
static const char *text_property(Iter props, const char *want) {
    for (; D.message_iter_get_arg_type(&props) == 'e'; D.message_iter_next(&props)) {
        const char *key, *s;
        Iter v;
        if (!entry(&props, &key, &v) || strcmp(key, want) || D.message_iter_get_arg_type(&v) != 's') continue;
        D.message_iter_get_basic(&v, &s);
        return s;
    }
    return "";
}

static void find_adapter(const char *path, const char *iface, Iter *props, void *ctx) {
    (void)ctx;
    if (g.adapter[0] || strcmp(iface, ADAPTER)) return;
    uint64_t a = parse_address(text_property(*props, "Address"));
    for (int i = 0; i < 6; i++) g.own[i] = (uint8_t)(a >> 8 * i);
    if (a) snprintf(g.adapter, sizeof g.adapter, "%s", path);
}

static void find_characteristic(const char *path, const char *iface, Iter *props, void *ctx) {
    Link *l = ctx;
    size_t n = strlen(l->dev);
    if (strncmp(path, l->dev, n) || path[n] != '/' || strcmp(iface, CHARACTERISTIC)) return;
    const char *uuid = text_property(*props, "UUID");
    for (int k = 0; k < l->n; k++)
        if (!l->ch[k][0] && !strcasecmp(uuid, l->uuid[k])) snprintf(l->ch[k], PATH, "%s", path);
}

typedef struct { const char *under, *uuid; char path[PATH + 40]; } Wanted;
static void find_descriptor(const char *path, const char *iface, Iter *props, void *ctx) {
    Wanted *w = ctx;
    size_t n = strlen(w->under);
    if (strncmp(path, w->under, n) || path[n] != '/' || strcmp(iface, DESCRIPTOR)) return;
    if (!strcasecmp(text_property(*props, "UUID"), w->uuid)) snprintf(w->path, sizeof w->path, "%s", path);
}

// ---- open and close
static DBusConnection *bus(char *why, size_t cap) {
    BusError e;
    D.error_init(&e);
    DBusConnection *c = D.bus_get_private(SYSTEM_BUS, &e);
    if (!c) snprintf(why, cap, "no system bus (%s)", e.message ? e.message : "no reason given");
    else D.connection_set_exit_on_disconnect(c, 0);
    D.error_free(&e);
    return c;
}

int plat_ble_open(uint16_t company, uint8_t own[6], char *why, size_t cap) {
    if (!load()) return snprintf(why, cap, "libdbus-1.so.3 is not there"), 0;
    if (!(g.events = bus(why, cap)) || !(g.calls = bus(why, cap)) || !(g.writes = bus(why, cap))) return 0;
    g.company = company;
    each_object(find_adapter, NULL);
    if (!g.adapter[0]) return snprintf(why, cap, "BlueZ has no Bluetooth adapter"), 0;
    memcpy(own, g.own, 6);
    D.bus_add_match(g.events, "type='signal',sender='org.bluez',interface='" PROPERTIES "',member='PropertiesChanged'", NULL);
    D.bus_add_match(g.events, "type='signal',sender='org.bluez',interface='" OBJECTS "',member='InterfacesAdded'", NULL);
    D.connection_flush(g.events);
    // low energy only, and every advertisement: a controller that calls again repeats one BlueZ has seen
    DBusMessage *m = method(g.adapter, ADAPTER, "SetDiscoveryFilter");
    const char *le = "le";
    const unsigned yes = 1;
    Iter it, f;
    if (!m) return snprintf(why, cap, "out of memory"), 0;
    D.message_iter_init_append(m, &it);
    D.message_iter_open_container(&it, 'a', "{sv}", &f);
    append_option(&f, "Transport", 's', &le);
    append_option(&f, "DuplicateData", 'b', &yes);
    D.message_iter_close_container(&it, &f);
    done(m, 5000);
    if (done(method(g.adapter, ADAPTER, "StartDiscovery"), 5000)) return 1;
    return snprintf(why, cap, "BlueZ refused to look for controllers (is Bluetooth on?)"), 0;
}

void plat_ble_cancel(void) { __atomic_store_n(&g.cancel, 1, __ATOMIC_RELAXED); }

static void end_bus(DBusConnection **c) {   // BlueZ ends what this connection asked for: the discovery, notifications
    if (!*c) return;
    D.connection_flush(*c);
    D.connection_close(*c);
    D.connection_unref(*c);
    *c = NULL;
}
void plat_ble_close(void) {
    for (int i = 0; i < MAX_LINKS; i++)
        if (g.link[i].address) plat_ble_disconnect(g.link[i].address);
    end_bus(&g.writes);
    end_bus(&g.calls);
    end_bus(&g.events);
    g.head = g.count = 0, g.adapter[0] = 0;
    __atomic_store_n(&g.cancel, 0, __ATOMIC_RELAXED);
}

// ---- a connection
static int link_index(uint64_t address) {   // address 0: a free one; under g.lock
    for (int i = 0; i < MAX_LINKS; i++)
        if (g.link[i].address == address) return i;
    return -1;
}

static int services_read(const char *dev) {   // BlueZ reads the device's services after connecting
    const char *iface = DEVICE, *name = "ServicesResolved";
    for (int i = 0; i < 100 && !__atomic_load_n(&g.cancel, __ATOMIC_RELAXED); i++, plat_sleep_ns(100000000)) {
        DBusMessage *m = method(dev, PROPERTIES, "Get");
        Iter it, v;
        unsigned on = 0;
        if (!m) return 0;
        D.message_iter_init_append(m, &it);
        D.message_iter_append_basic(&it, 's', &iface);
        D.message_iter_append_basic(&it, 's', &name);
        DBusMessage *r = ask(m, 2000);
        if (!r) return 0;
        if (D.message_iter_init(r, &it) && D.message_iter_get_arg_type(&it) == 'v') {
            D.message_iter_recurse(&it, &v);
            if (D.message_iter_get_arg_type(&v) == 'b') D.message_iter_get_basic(&v, &on);
        }
        D.message_unref(r);
        if (on) return 1;
    }
    return 0;
}

int plat_ble_connect(uint64_t address, const char *const *uuid, int n, unsigned *found) {
    Link l = {.address = address, .n = n, .uuid = uuid};
    *found = 0;
    if (n > MAX_CHARS) return 0;
    snprintf(l.dev, sizeof l.dev, "%.150s/dev_%02X_%02X_%02X_%02X_%02X_%02X", g.adapter, (unsigned)(address >> 40 & 255),
             (unsigned)(address >> 32 & 255), (unsigned)(address >> 24 & 255), (unsigned)(address >> 16 & 255),
             (unsigned)(address >> 8 & 255), (unsigned)(address & 255));
    int ok = done(method(l.dev, DEVICE, "Connect"), 20000) && services_read(l.dev);
    if (ok) each_object(find_characteristic, &l);
    for (int k = 0; k < n; k++)
        if (l.ch[k][0]) *found |= 1u << k;
    plat_mutex_lock(&g.lock);
    int i = link_index(0);
    if (i >= 0) g.link[i] = l;   // a failed one too: plat_ble_disconnect ends it
    plat_mutex_unlock(&g.lock);
    return ok && i >= 0;
}

void plat_ble_disconnect(uint64_t address) {
    char dev[PATH] = "";
    plat_mutex_lock(&g.lock);
    int i = address ? link_index(address) : -1;
    // one that is gone is not told to go: the word could reach BlueZ after the next Connect and end that
    if (i >= 0 && !g.link[i].gone) memcpy(dev, g.link[i].dev, PATH);
    if (i >= 0) g.link[i] = (Link){0};
    plat_mutex_unlock(&g.lock);
    if (dev[0]) tell(method(dev, DEVICE, "Disconnect"));
}

static int path_of(uint64_t address, int k, char out[PATH]) {
    out[0] = 0;
    plat_mutex_lock(&g.lock);
    int i = address ? link_index(address) : -1;
    if (i >= 0 && k >= 0 && k < g.link[i].n) memcpy(out, g.link[i].ch[k], PATH);
    plat_mutex_unlock(&g.lock);
    return out[0] != 0;
}

int plat_ble_listen(uint64_t address, int k) {
    char path[PATH];
    return path_of(address, k, path) && done(method(path, CHARACTERISTIC, "StartNotify"), 5000);
}

int plat_ble_write(uint64_t address, int k, const uint8_t *d, size_t n) {
    char path[PATH];
    if (!path_of(address, k, path)) return 0;
    tell(write_message(path, CHARACTERISTIC, d, n, 1));
    return 1;
}

int plat_ble_describe(uint64_t address, int k, const char *uuid, const uint8_t *d, size_t n) {
    char under[PATH];
    if (!path_of(address, k, under)) return 0;
    Wanted w = {.under = under, .uuid = uuid};
    each_object(find_descriptor, &w);
    return w.path[0] && done(write_message(w.path, DESCRIPTOR, d, n, 0), 5000);
}
