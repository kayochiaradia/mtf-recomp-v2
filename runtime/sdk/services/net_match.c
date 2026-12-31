// See net_match.h. The offsets are facts of the 1.1.1 NRO, read from its code (0xC8C6A8 asks the ping once a step,
// 0x103A7E0 counts the waits, 0xC87450, 0xC88178 and 0xC88A98 answer the ping).
// doc: docs/dev/reference/network.md#ping-and-stalled-steps
#include "net_match.h"

#include <string.h>

#include "boot/boot.h"
#include "memory/mem.h"
#include "services.h"

static const NetMatchSites NET_111 = {
    {0x25, 0x0a, 0x51, 0x0a, 0x93, 0x41, 0x29, 0xcb, 0x38, 0xe9, 0x30, 0xc9, 0xa2, 0x90, 0x82, 0xb6, 0x97, 0xfd, 0x76, 0xc4},
    0x19151d8,
    {{0x1726800, 0x1f17070}, {0x17269d0, 0x19151e8}, {0x1726b28, 0x19151e0}}};

enum { MANAGER_LOCKSTEP = 0x70, LOCKSTEP_TRANSPORT = 8, LOCKSTEP_WAITS = 0x88, LOCKSTEP_TOTAL = 0x94 };
enum { SESSION_STATS = 0x10, STATS_KNOWN = 0x1068, STATS_PING = 0x41c8 };
#define PING_MOST 60000u   // milliseconds: more is not a measure

// The objects are the game's and may go away at any step: every address is asked of the guest's books first.
static int word64(uint64_t at, uint64_t *out) {
    if (!at || at & 7 || !mem_guest_ok(at, 8, 0)) return 0;
    *out = LD64(at);
    return 1;
}
static int word32(uint64_t at, uint32_t *out) {
    if (at & 3 || !mem_guest_ok(at, 4, 0)) return 0;
    *out = LD32(at);
    return 1;
}

static int ping(const NetMatchSites *s, uint64_t base, uint64_t lockstep) {
    uint64_t transport, vtable, session, stats;
    uint32_t known, ms;
    if (!word64(lockstep + LOCKSTEP_TRANSPORT, &transport) || !word64(transport, &vtable)) return -1;
    for (int i = 0; i < NET_MATCH_TRANSPORTS; i++) {
        if (vtable != base + s->transport[i].vtable) continue;
        if (!word64(base + s->transport[i].session, &session) || !session ||
            !word64(session + SESSION_STATS, &stats) || !stats || !word32(stats + STATS_KNOWN, &known) ||
            !(known & 0xff) || !word32(stats + STATS_PING, &ms) || ms > PING_MOST) return -1;
        return (int)ms;
    }
    return -1;
}

int net_match_read(const NetMatchSites *s, uint64_t base, NetMatch *out) {
    uint64_t manager, lockstep, waits;
    if (!word64(base + s->manager, &manager) || !manager || !word64(manager + MANAGER_LOCKSTEP, &lockstep) || !lockstep ||
        !word64(lockstep + LOCKSTEP_WAITS, &waits) || !word32(lockstep + LOCKSTEP_TOTAL, &out->total)) return 0;
    out->stalled = __builtin_popcountll(waits);
    out->ping_ms = ping(s, base, lockstep);
    return 1;
}

int net_match_now(NetMatch *out) {
    if (!services_net_session_active()) return 0;
    for (int i = 0; i < boot_module_count(); i++) {
        const Module *m = boot_module(i);
        if (!memcmp(m->build_id, NET_111.build_id, sizeof m->build_id)) return net_match_read(&NET_111, m->base, out);
    }
    return 0;
}
