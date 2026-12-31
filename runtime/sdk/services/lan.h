// Shared subnet selection for the game's LAN sockets and local wireless service.
#pragma once
#include "platform/plat_socket.h"

typedef struct { uint32_t ip, mask, peer; } Lan; // numeric host order
int lan_select(Lan *lan);
void lan_session(const Lan *lan, int delta);
int nifm_lan_refused(void);   // 1: the last network request refused was the LAN menu's (nifm.c)
void lan_route(PlatEndpoint *address, int bind);
static inline uint32_t lan_ip(const uint8_t a[4]) {
    return (uint32_t)a[0] << 24 | a[1] << 16 | a[2] << 8 | a[3];
}
static inline void lan_bytes(uint8_t a[4], uint32_t ip) {
    a[0] = ip >> 24;
    a[1] = ip >> 16;
    a[2] = ip >> 8;
    a[3] = ip;
}
