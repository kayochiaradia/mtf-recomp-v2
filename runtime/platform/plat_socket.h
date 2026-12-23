// Local IPv4 transport. Addresses and ports are byte arrays in network order. Errors are negative Horizon errno.
#pragma once
#include <stdint.h>
#include "platform.h"

typedef uintptr_t PlatSocket;
typedef struct { uint8_t port[2], ip[4]; } PlatEndpoint;
// Interface address and prefix mask in host order. A zero preference selects a LAN interface.
int plat_socket_interface(uint32_t preferred, uint32_t *ip, uint32_t *mask);
int plat_socket_open(int type, int protocol, PlatSocket *out);
void plat_socket_close(PlatSocket fd);
int plat_socket_bind(PlatSocket fd, const PlatEndpoint *endpoint);
int plat_socket_connect(PlatSocket fd, const PlatEndpoint *endpoint);
int plat_socket_listen(PlatSocket fd, int backlog);
int plat_socket_accept(PlatSocket fd, PlatSocket *out, PlatEndpoint *peer);
int plat_socket_name(PlatSocket fd, int peer, PlatEndpoint *endpoint);
int plat_socket_send(PlatSocket fd, const void *data, int n, unsigned flags, const PlatEndpoint *to);
int plat_socket_recv(PlatSocket fd, void *data, int n, unsigned flags, PlatEndpoint *from);
int plat_socket_shutdown(PlatSocket fd, int how);
int plat_socket_poll(PlatSocket fd, int events, int timeout_ms);
int plat_socket_option(PlatSocket fd, int set, int level, int name, int *value);

// ---- the on-link rule's answers, kept for datagrams (each platform's file asks the system; connect and accept always
// do). Per destination and not per subnet: the answer is the system's own, whatever its rule is (Windows: the routing
// table). An answer is used for PLAT_LINK_AGE_NS at most, so a cable, a Wi-Fi or a VPN that comes or goes is followed
// within that time. doc: docs/dev/reference/network.md#local-sockets
#define PLAT_LINK_AGE_NS 1000000000ull
typedef struct {
    struct { uint32_t ip; int ok; uint64_t at; } row[16];   // at 0: empty. A match has at most 8 players
} PlatLinks;
// The kept answer for ip at now (0, 1), -1 when there is none young enough.
static inline int plat_links_find(const PlatLinks *l, uint32_t ip, uint64_t now) {
    for (int i = 0; i < 16; i++)
        if (l->row[i].at && l->row[i].ip == ip) return now - l->row[i].at < PLAT_LINK_AGE_NS ? l->row[i].ok : -1;
    return -1;
}
// Keeps the system's answer, asked at `at`, in ip's row, else in the oldest one.
static inline void plat_links_keep(PlatLinks *l, uint32_t ip, int ok, uint64_t at) {
    int to = 0;
    for (int i = 0; i < 16; i++) {
        if (l->row[i].at && l->row[i].ip == ip) { to = i; break; }
        if (l->row[i].at < l->row[to].at) to = i;
    }
    l->row[to].ip = ip, l->row[to].ok = ok, l->row[to].at = at ? at : 1;
}
