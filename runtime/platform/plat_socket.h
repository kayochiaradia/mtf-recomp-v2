// Local IPv4 transport. Addresses and ports are byte arrays in network order. Errors are negative Horizon errno.
#pragma once
#include <stdint.h>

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
