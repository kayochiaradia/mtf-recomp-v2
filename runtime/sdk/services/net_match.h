// The match two PCs play together, as the game itself measures it: the round trip and the steps that waited for the
// other PC's buttons. Read-only. doc: docs/dev/reference/network.md#ping-and-stalled-steps
#pragma once
#include <stdint.h>

typedef struct {
    int ping_ms;      // the game's own measure; -1: none yet
    int stalled;      // of the last 64 steps, those that waited
    uint32_t total;   // waits since the match began
} NetMatch;

// 1 while a match runs in a room. Outside a room it costs one read.
int net_match_now(NetMatch *out);

// Where one version of the game keeps them, from its NRO's start. Exposed for the self-test.
enum { NET_MATCH_TRANSPORTS = 3 };
typedef struct {
    uint8_t build_id[32];
    uint32_t manager;                                                     // the pointer to the running match's manager
    struct { uint32_t vtable, session; } transport[NET_MATCH_TRANSPORTS];   // a way to play and the pointer to its session
} NetMatchSites;
int net_match_read(const NetMatchSites *s, uint64_t base, NetMatch *out);
