// platform/plat_socket.h on Windows (Winsock 2): IPv4 sockets for the game's own loopback and LAN traffic.
// doc: docs/dev/reference/network.md#local-sockets
// Written for mtf-recomp-v2.
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <mstcpip.h>
#include <mswsock.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifndef SIO_UDP_CONNRESET
#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
#endif
#define NATIVE(s) ((SOCKET)(s))
#define HOST_ERR(e) WSAE##e
#define LAST_ERROR() WSAGetLastError()
#define POLL_CALL(p, n, ms) WSAPoll(p, (ULONG)(n), ms)
#define SEND_FLAGS 0
typedef int SockLen;
typedef WSAPOLLFD PollFd;

#include "../plat_socket.h"
#include "../plat_socket_errno.h"

static int translate(int e) {
    static const struct { int host, guest; } map[] = {
        PLAT_SOCKET_ERRNO_ROWS(PLAT_SOCKET_ERRNO_ROW)
    };
    if (!e) return 0;
    for (size_t i = 0; i < sizeof map / sizeof *map; i++)
        if (map[i].host == e) return map[i].guest;
    return 5; // unmapped host I/O error
}

static int checked(int n) { return n < 0 ? -translate(LAST_ERROR()) : n; }

static int nonblock(PlatSocket s) {
    unsigned long yes = 1;
    return checked(ioctlsocket(NATIVE(s), FIONBIO, &yes));
}

static BOOL CALLBACK startup(PINIT_ONCE once, PVOID arg, PVOID *context) {
    WSADATA data;
    return WSAStartup(MAKEWORD(2, 2), &data) == 0;
}

int plat_socket_open(int type, int protocol, PlatSocket *out) {
    static INIT_ONCE once = INIT_ONCE_STATIC_INIT;
    if (!InitOnceExecuteOnce(&once, startup, NULL, NULL)) return -100;
    PlatSocket s = (PlatSocket)socket(AF_INET, type == 1 ? SOCK_STREAM : SOCK_DGRAM, protocol);
    if (s == (PlatSocket)INVALID_SOCKET) return -translate(LAST_ERROR());
    // TTL 1: a packet that somehow left through a router would die at it, a second guard beside on_link
    int one = 1;
    int r = checked(setsockopt(NATIVE(s), IPPROTO_IP, IP_TTL, (const char *)&one, sizeof one));
    if (!r && type == 2) {
        // Winsock reports an ICMP port-unreachable on an unconnected UDP socket as WSAECONNRESET on the next receive;
        // a console's sockets do not
        BOOL off = FALSE;
        DWORD got = 0;
        WSAIoctl(NATIVE(s), SIO_UDP_CONNRESET, &off, sizeof off, NULL, 0, &got, NULL, NULL);
    }
    if (!r) r = nonblock(s);
    if (r) plat_socket_close(s);
    else *out = s;
    return r;
}

void plat_socket_close(PlatSocket s) { closesocket(NATIVE(s)); }

// doc: docs/dev/reference/network.md#local-sockets
// This PC's address on the way to the internet, host order (0: no such way): the adapter the player's network is on, not
// one of a virtual machine or a VPN beside it. Connecting a datagram socket only asks the routing table: no packet leaves.
static uint32_t main_address(void) {
    PlatSocket s;
    if (plat_socket_open(2, 0, &s)) return 0;
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(9), .sin_addr.s_addr = htonl(0xc0000201)}, me = {0};
    SockLen size = sizeof me;   // 192.0.2.1: an address of nobody's (RFC 5737)
    int ok = !connect(NATIVE(s), (struct sockaddr *)&a, sizeof a) && !getsockname(NATIVE(s), (struct sockaddr *)&me, &size);
    plat_socket_close(s);
    return ok ? ntohl(me.sin_addr.s_addr) : 0;
}

int plat_socket_interface(uint32_t preferred, uint32_t *ip, uint32_t *mask) {
    ULONG size = 0;
    if (GetAdaptersInfo(NULL, &size) != ERROR_BUFFER_OVERFLOW) return 0;
    IP_ADAPTER_INFO *list = malloc(size);
    if (!list) return 0;
    int best = 0;
    uint32_t main = preferred ? 0 : main_address();
    if (GetAdaptersInfo(list, &size) == NO_ERROR) {
        for (IP_ADAPTER_INFO *i = list; i; i = i->Next) {
            int score = strcmp(i->GatewayList.IpAddress.String, "0.0.0.0") ? 2 : 1;
            for (IP_ADDR_STRING *a = &i->IpAddressList; a; a = a->Next) {
                IN_ADDR addr, net;
                if (InetPtonA(AF_INET, a->IpAddress.String, &addr) != 1 ||
                    InetPtonA(AF_INET, a->IpMask.String, &net) != 1 || !net.s_addr) continue;
                uint32_t local = ntohl(addr.s_addr);
                if (!local || local >> 24 == 127 || (preferred && local != preferred)) continue;
                int worth = local == main ? 3 : score;
                if (worth <= best) continue;
                *ip = local;
                *mask = plat_link_mask(local, ntohl(net.s_addr));
                best = worth;
            }
        }
    }
    free(list);
    return best != 0;
}

// The adapter of this index is a mesh VPN's (plat_socket.h plat_mesh_link).
static int mesh_adapter(DWORD index) {
    ULONG size = 0;
    if (GetAdaptersInfo(NULL, &size) != ERROR_BUFFER_OVERFLOW) return 0;
    IP_ADAPTER_INFO *list = malloc(size);
    if (!list) return 0;
    int found = 0;
    if (GetAdaptersInfo(list, &size) == NO_ERROR)
        for (IP_ADAPTER_INFO *i = list; i && !found; i = i->Next)
            for (IP_ADDR_STRING *a = &i->IpAddressList; a && i->Index == index && !found; a = a->Next) {
                IN_ADDR addr, net;
                found = InetPtonA(AF_INET, a->IpAddress.String, &addr) == 1 &&
                        InetPtonA(AF_INET, a->IpMask.String, &net) == 1 &&
                        plat_mesh_link(ntohl(addr.s_addr), ntohl(net.s_addr));
            }
    free(list);
    return found;
}

// The only addresses a game socket may reach: loopback, broadcast, and what the routing table says is on a link of this
// PC (a direct route that is not the default one), or a mesh VPN's address behind that VPN's own route (Tailscale names
// a next hop in its route, so Windows does not call it direct). Everything else is "network unreachable", as on a console with no
// internet; no packet of the game reaches a host beyond the LAN.
static int on_link(const struct sockaddr_in *a) {
    uint32_t ip = ntohl(a->sin_addr.s_addr);
    if ((ip >> 24) == 127 || ip == UINT32_MAX) return 1;
    if (!ip || (ip >> 28) >= 14) return 0;
    MIB_IPFORWARDROW route;
    if (GetBestRoute(a->sin_addr.s_addr, 0, &route) != NO_ERROR || !route.dwForwardMask) return 0;
    return route.dwForwardType == MIB_IPROUTE_TYPE_DIRECT ||
           (plat_mesh_address(ip) && mesh_adapter(route.dwForwardIfIndex));
}

// on_link for a datagram: the system is asked once a second for each address, not at every packet.
static int on_link_kept(const struct sockaddr_in *a) {
    static PlatMutex lock = PLAT_MUTEX_INIT;   // a leaf, not held while the system is asked
    static PlatLinks links;
    uint32_t ip = ntohl(a->sin_addr.s_addr);
    uint64_t now = plat_now_ns();
    plat_mutex_lock(&lock);
    int ok = plat_links_find(&links, ip, now);
    plat_mutex_unlock(&lock);
    if (ok >= 0) return ok;
    ok = on_link(a);
    plat_mutex_lock(&lock);
    plat_links_keep(&links, ip, ok, now);
    plat_mutex_unlock(&lock);
    return ok;
}

static struct sockaddr_in address(const PlatEndpoint *a) {
    struct sockaddr_in v = {.sin_family = AF_INET};
    memcpy(&v.sin_port, a->port, 2);
    memcpy(&v.sin_addr, a->ip, 4);
    return v;
}

static void endpoint(PlatEndpoint *a, const struct sockaddr_in *v) {
    memcpy(a->port, &v->sin_port, 2);
    memcpy(a->ip, &v->sin_addr, 4);
}

int plat_socket_bind(PlatSocket s, const PlatEndpoint *a) {
    struct sockaddr_in v = address(a);
    return checked(bind(NATIVE(s), (struct sockaddr *)&v, sizeof v));
}
int plat_socket_connect(PlatSocket s, const PlatEndpoint *a) {
    struct sockaddr_in v = address(a);
    if (!on_link(&v)) return -101;
    int r = checked(connect(NATIVE(s), (struct sockaddr *)&v, sizeof v));
    return r == -11 ? -115 : r;
}
int plat_socket_listen(PlatSocket s, int n) { return checked(listen(NATIVE(s), n)); }
int plat_socket_accept(PlatSocket s, PlatSocket *out, PlatEndpoint *peer) {
    struct sockaddr_in v;
    SockLen size = sizeof v;
    PlatSocket child = (PlatSocket)accept(NATIVE(s), (struct sockaddr *)&v, &size);
    if (child == (PlatSocket)-1) return -translate(LAST_ERROR());
    int r = on_link(&v) ? nonblock(child) : -103;
    if (r) plat_socket_close(child);
    else {
        endpoint(peer, &v);
        *out = child;
    }
    return r;
}
int plat_socket_name(PlatSocket s, int peer, PlatEndpoint *a) {
    struct sockaddr_in v;
    SockLen size = sizeof v;
    int n = peer ? getpeername(NATIVE(s), (struct sockaddr *)&v, &size) :
                   getsockname(NATIVE(s), (struct sockaddr *)&v, &size);
    if (!n) endpoint(a, &v);
    return checked(n);
}

static int message_flags(unsigned f) {
    int flags = 0;
    if (f & 1) flags |= MSG_OOB;
    if (f & 2) flags |= MSG_PEEK;
    return flags;
}
int plat_socket_send(PlatSocket s, const void *data, int n, unsigned flags, const PlatEndpoint *to) {
    int f = message_flags(flags) | SEND_FLAGS;
    if (!to) return checked(send(NATIVE(s), data, n, f));
    struct sockaddr_in v = address(to);
    if (!on_link_kept(&v)) return -101;
    return checked(sendto(NATIVE(s), data, n, f, (struct sockaddr *)&v, sizeof v));
}
// A datagram larger than the buffer: the console (BSD) gives the part that fits, Windows that part and an error.
static int received(int got, int n) { return got < 0 && LAST_ERROR() == WSAEMSGSIZE ? n : checked(got); }
int plat_socket_recv(PlatSocket s, void *data, int n, unsigned flags, PlatEndpoint *from) {
    if (!from) return received(recv(NATIVE(s), data, n, message_flags(flags)), n);
    struct sockaddr_in v = {0};
    SockLen size = sizeof v;
    int got = received(recvfrom(NATIVE(s), data, n, message_flags(flags), (struct sockaddr *)&v, &size), n);
    if (got >= 0) endpoint(from, &v);
    return got;
}
int plat_socket_shutdown(PlatSocket s, int how) { return checked(shutdown(NATIVE(s), how)); }

int plat_socket_poll(PlatSocket s, int events, int ms) {
    PollFd p = {.fd = NATIVE(s)};
    if (events & 1) p.events |= POLLIN;
    if (events & 2) p.events |= POLLPRI;
    if (events & 4) p.events |= POLLOUT;
    int n = checked(POLL_CALL(&p, 1, ms));
    if (n <= 0) return n;
    return ((p.revents & POLLIN) ? 1 : 0) | ((p.revents & POLLPRI) ? 2 : 0) |
           ((p.revents & POLLOUT) ? 4 : 0) | ((p.revents & POLLERR) ? 8 : 0) |
           ((p.revents & POLLHUP) ? 16 : 0) | ((p.revents & POLLNVAL) ? 32 : 0);
}
int plat_socket_option(PlatSocket s, int set, int level, int name, int *value) {
    static const struct { int guest, host; } options[] = {
        {0x200, SO_REUSEADDR}, {4, SO_REUSEADDR}, {8, SO_KEEPALIVE}, {0x20, SO_BROADCAST}, {0x1001, SO_SNDBUF},
        {0x1002, SO_RCVBUF}, {0x1007, SO_ERROR}, {0x1008, SO_TYPE},
    };
    int opt = -1;
    if (level == 0xffff) {
        level = SOL_SOCKET;
        for (size_t i = 0; i < sizeof options / sizeof *options; i++)
            if (options[i].guest == name) opt = options[i].host;
    } else if (level == 6 && name == 1) {
        level = IPPROTO_TCP;
        opt = TCP_NODELAY;
    }
    if (opt < 0) return -92;
    if (set) return checked(setsockopt(NATIVE(s), level, opt, (const char *)value, sizeof *value));
    SockLen size = sizeof *value;
    int r = checked(getsockopt(NATIVE(s), level, opt, (char *)value, &size));
    if (!r && opt == SO_ERROR && level == SOL_SOCKET) *value = translate(*value);
    return r;
}
