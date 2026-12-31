// doc: docs/dev/reference/network.md#local-sockets
#include <stdatomic.h>
#include <string.h>
#include "base/cfg.h"
#include "base/log.h"
#include "base/step_settings.h"
#include "services.h"
#include "lan.h"

static atomic_int sessions;
static PlatMutex lock;
static Lan route;

int services_net_session_active(void) { return atomic_load(&sessions) > 0; }
// All guest sockets belong to one process. Keep its interface fixed until the session ends.
void lan_session(const Lan *lan, int delta) {
    plat_mutex_lock(&lock);
    if (delta > 0 && !atomic_load(&sessions)) route = *lan;
    atomic_fetch_add(&sessions, delta);
    step_settings_session(services_net_session_active());
    plat_mutex_unlock(&lock);
}

static uint32_t parse(const char *s) {
    uint32_t ip = 0;
    for (int i = 0; i < 4; i++) {
        if (i && *s++ != '.') return 0;
        unsigned value = 0, digits = 0;
        while (*s >= '0' && *s <= '9') {
            value = value * 10 + (*s++ - '0');
            if (++digits > 3 || value > 255) return 0;
        }
        if (!digits) return 0;
        ip = ip << 8 | value;
    }
    return !*s && ip >> 24 && ip >> 24 < 224 ? ip : 0;
}

static int refused(const char *why) {
    rt_log("lan: no local play with --lan-ip %s --lan-peer %s: %s", cfg_str("lan-ip"), cfg_str("lan-peer"), why);
    return 0;
}

int lan_select(Lan *lan) {
    const char *choice = cfg_str("lan-ip"), *peer = cfg_str("lan-peer");
    uint32_t ip = parse(choice), mask = 0xff000000;
    if (!ip && strcmp(choice, "auto")) return refused("the address is not one");
    if (ip >> 24 != 127 && !plat_socket_interface(ip, &ip, &mask)) return refused("this PC has no such adapter");
    uint32_t target = strcmp(peer, "auto") ? parse(peer) : (ip | ~mask);
    if (!target || target == ip || ((target ^ ip) & mask)) return refused("the peer is not on the adapter's network");
    *lan = (Lan){ip, mask, target};
    return 1;
}

// Loopback instances have separate IPs on one PC. On physical LANs keep wildcard listeners for broadcasts.
void lan_route(PlatEndpoint *address, int bind) {
    if (!services_net_session_active()) return;
    uint32_t ip = lan_ip(address->ip);
    if (bind ? ip != 0 : (ip & 1) == 0) return;
    plat_mutex_lock(&lock);
    Lan lan = route;
    plat_mutex_unlock(&lock);
    if (bind) {
        if (lan.ip >> 24 == 127 || lan.peer != (lan.ip | ~lan.mask)) lan_bytes(address->ip, lan.ip);
    } else if (ip == UINT32_MAX || ip == (lan.ip | ~lan.mask)) {
        lan_bytes(address->ip, lan.peer);
    }
}
