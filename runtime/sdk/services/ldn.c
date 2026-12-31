// Local wireless rooms between PC instances. The game's SDK owns the protocol above these service calls.
// doc: docs/dev/reference/network.md#local-play
#include <stdlib.h>
#include <string.h>
#include "base/log.h"
#include "memory/mem.h"
#include "lan.h"
#include "ldn_build.h"
#include "ldn_key.h"
#include "services.h"

#define LDN(d) R_MODULE(203, d)
#define MS 1000000ull
enum { NONE, READY, AP, HOST, STATION, JOINED };
enum { DISCOVER = 1, OFFER, JOIN, ROSTER, ALIVE, LEAVE, CLOSED, REJECT };
enum { PORT = 11452, MAGIC = 0x314e444c, MAX_ROOMS = 32 };

typedef struct {
    uint32_t ip;
    uint8_t mac[6], id, connected, name[33], platform;
    int16_t version;
    uint8_t reserved[16];
} Node;

typedef struct {
    uint8_t intent[16], session[16], bssid[6], ssid[34];
    int16_t channel;
    uint8_t signal, type, pad[4], random[16];
    uint16_t security;
    uint8_t policy, version, reserved[2], limit, count;
    Node nodes[8];
    uint16_t padding, length;
    uint8_t data[384], tail[140];
    uint64_t id;
} Room;
_Static_assert(sizeof(Node) == 64 && sizeof(Room) == 0x480 && offsetof(Room, data) == 620, "LDN layout");

typedef struct {
    uint8_t intent[16];
    int16_t channel;
    uint8_t limit, pad;
    int16_t version;
    uint8_t reserved[10];
} Config;

// One bounded datagram. Queries and acknowledgements carry only the header, joins carry one node and the passphrase's
// digest (a build from before the digest sends the node alone).
typedef struct {
    uint32_t magic, kind;
    uint64_t token;
    uint8_t session[16];
    union { Room room; struct { Node node; uint8_t key[LDN_KEY]; }; };
} Packet;
enum { HEADER = offsetof(Packet, room), JOIN_SIZE = sizeof(Node) + LDN_KEY };
_Static_assert(sizeof((Node *)0)->reserved == LDN_BUILD_TAG && sizeof((Room *)0)->tail >= LDN_BUILD_TAG, "the build's tag");

typedef struct {
    PlatMutex lock;
    PlatThread *worker;
    PlatCond wake;
    int stop, state, reason, allowed_count;
    struct { uint32_t ip; uint8_t mac[6], reserved[2]; } allowed[8];
    KObject *event;
    Lan lan;
    PlatSocket socket;
    PlatEndpoint endpoints[8];
    uint64_t tokens[8], seen[8], next;
    Room room;
    uint8_t filter[8][6], filters, policy, security[LDN_SECURITY];   // security: the room's, of the host
    uint64_t changes[8];
    uint32_t protocol;
    int found_count, told;                 // the rooms of the last search with their hosts' builds; told: the player
    struct { uint8_t session[16]; char build[LDN_BUILD_TEXT]; } found[MAX_ROOMS];   // was, once in a room
} Local;

static PlatEndpoint endpoint(uint32_t ip, unsigned port) {
    PlatEndpoint a = {.port = {port >> 8, port}};
    lan_bytes(a.ip, ip);
    return a;
}

static int open_udp(const Lan *lan, int host, PlatSocket *out) {
    uint32_t ip = host && lan->ip >> 24 != 127 ? 0 : lan->ip;
    PlatEndpoint addr = endpoint(ip, host ? PORT : 0);
    if (plat_socket_open(2, 0, out)) return 0;
    int one = 1;
    if (!plat_socket_bind(*out, &addr) && !plat_socket_option(*out, 1, 0xffff, 0x20, &one)) return 1;
    plat_socket_close(*out);
    return 0;
}

static void send_packet(PlatSocket fd, const PlatEndpoint *to, int kind, uint64_t token,
                        const uint8_t *session, const void *data, int length) {
    Packet p = {.magic = MAGIC, .kind = kind, .token = token};
    if (session) memcpy(p.session, session, 16);
    if (length) memcpy(&p.room, data, length);
    if (kind == JOIN) ldn_build_stamp(p.node.reserved);
    if (kind == OFFER || kind == ROSTER) ldn_build_stamp(p.room.tail);
    plat_socket_send(fd, &p, HEADER + length, 0, to);
}

// build: the sender's, of the packets that carry it ("" for the others).
static int receive(PlatSocket fd, const Lan *lan, Packet *p, PlatEndpoint *from, char build[LDN_BUILD_TEXT]) {
    build[0] = 0;
    // An extra byte detects a truncated datagram on Linux.
    uint8_t buf[sizeof(Packet) + 1];
    int n = plat_socket_recv(fd, buf, sizeof buf, 0, from);
    if (n < 0) return -1;
    uint32_t ip = lan_ip(from->ip);
    if (n < HEADER || n > (int)sizeof *p || ip == lan->ip || ((ip ^ lan->ip) & lan->mask)) return 0;
    memcpy(p, buf, n);
    if (p->magic != MAGIC || !p->token) return 0;
    if (n == HEADER + (int)sizeof(Node) && p->kind == JOIN) memset(p->key, 0, sizeof p->key), n += LDN_KEY;
    int size = p->kind == JOIN ? JOIN_SIZE : (p->kind == OFFER || p->kind == ROSTER) ? sizeof(Room) : 0;
    if (n != HEADER + size || p->kind < DISCOVER || p->kind > REJECT) return 0;
    if (size) ldn_build_take(p->kind == JOIN ? p->node.reserved : p->room.tail, build);
    return 1;
}

static int valid_node(const Node *node) {
    return node->connected == 1 && node->version >= 0 && node->platform <= 1 &&
           !(node->mac[0] & 1) && memchr(node->name, 0, sizeof node->name);
}

static int valid_room(const Room *r, const Lan *lan, uint32_t host) {
    if (!r->nodes[0].connected || r->nodes[0].ip != host || !r->count || r->count > r->limit ||
        r->limit > 8 || r->length > sizeof r->data || r->ssid[0] > 32 || r->ssid[r->ssid[0]+1] ||
        r->type != 2 || r->policy > 3) return 0;
    int count = 0;
    for (int i = 0; i < 8; i++) {
        const Node *node = &r->nodes[i];
        if (!node->connected) continue;
        if (!valid_node(node) || node->id != i || !node->ip || ((node->ip ^ lan->ip) & lan->mask)) return 0;
        for (int j = 0; j < i; j++)
            if (r->nodes[j].connected && r->nodes[j].ip == node->ip) return 0;
        count++;
    }
    return count == r->count;
}

static Node make_node(Local *l, const uint8_t *user, int version) {
    Node n = {.ip = l->lan.ip, .mac = {2, 1}, .connected = 1, .version = version};
    lan_bytes(n.mac + 2, n.ip);
    for (int i = 0; i < 32 && user[i]; i++) n.name[i] = user[i];
    return n;
}

static void state(Local *l, int value, int reason) {
    int was = l->state == HOST || l->state == JOINED;
    int active = value == HOST || value == JOINED;
    if (was && !active) plat_socket_close(l->socket);
    if (was != active) lan_session(&l->lan, active - was);
    l->state = value;
    l->reason = reason;
    rt_log("ldn: state %d reason %d", value, reason);
    kern_event_signal(l->event);
    plat_cond_signal(&l->wake);
}

static void publish(Local *l) {
    for (int i = 1; i < 8; i++) if (l->room.nodes[i].connected)
        send_packet(l->socket, &l->endpoints[i], ROSTER, l->tokens[i], l->room.session, &l->room, sizeof(Room));
    l->next = plat_now_ns() + 500 * MS;
}

static void remove_node(Local *l, int i, int rejected) {
    if (rejected) send_packet(l->socket, &l->endpoints[i], REJECT, l->tokens[i], l->room.session, NULL, 0);
    l->room.nodes[i] = (Node){0};
    l->room.count--;
    l->changes[i] |= 2;
    kern_event_signal(l->event);
    publish(l);
}

static int admitted(Local *l, const Node *n) {
    if (l->room.count >= l->room.limit || l->room.nodes[0].version != n->version) return 0;
    if (l->allowed_count) {
        int allowed = 0;
        for (int i = 0; i < l->allowed_count; i++) {
            if (!memcmp(l->allowed[i].mac, n->mac, 6) && (!l->allowed[i].ip || l->allowed[i].ip == n->ip))
                allowed = 1;
        }
        if (!allowed) return 0;
    }
    int listed = 0;
    for (int j = 0; j < l->filters; j++) listed |= !memcmp(l->filter[j], n->mac, 6);
    return !l->policy || (l->policy == 2 && !listed) || (l->policy == 3 && listed);
}

// A join the console's radio would hear: from the address it names.
static int valid_join(const Packet *p, const PlatEndpoint *from) {
    return p->kind == JOIN && valid_node(&p->node) && p->node.ip == lan_ip(from->ip) &&
           !memcmp(p->node.mac, (uint8_t[]){2, 1}, 2) && !memcmp(p->node.mac + 2, from->ip, 4);
}

static int right_key(const Local *l, const Packet *p) {
    uint8_t key[LDN_KEY];
    ldn_key(key, l->security, l->room.session, p->token);
    return !memcmp(key, p->key, sizeof key);
}

static void host_receive(Local *l, const Packet *p, const PlatEndpoint *from, const char *build) {
    Room *r = &l->room;
    int same = !memcmp(r->session, p->session, 16);
    if (p->kind == DISCOVER) {
        if (!l->allowed_count || (same && memcmp(p->session, (uint8_t[16]){0}, 16)))
            send_packet(l->socket, from, OFFER, p->token, r->session, r, sizeof *r);
        return;
    }
    if (!same) return;
    int slot = 0;
    for (int i = 1; i < 8; i++) {
        if (!r->nodes[i].connected) { if (!slot) slot = i; continue; }
        if (r->nodes[i].ip != lan_ip(from->ip)) continue;
        if (l->tokens[i] != p->token || memcmp(from, &l->endpoints[i], sizeof *from)) {
            // The same PC with another token: its game was closed and is back before the old one's six seconds.
            // doc: docs/dev/reference/network.md#a-guest-that-comes-back
            if (!valid_join(p, from) || !ldn_build_same(build) || !right_key(l, p)) return;
            rt_log("ldn: node %d is back with a new join", i);
            remove_node(l, i, 0);
            slot = i;
            break;
        }
        if (p->kind == LEAVE) remove_node(l, i, 0);
        else if (p->kind == ALIVE || p->kind == JOIN) {
            l->seen[i] = plat_now_ns();
            if (p->kind == JOIN) publish(l);
        }
        return;
    }
    if (!valid_join(p, from)) return;
    int same_build = ldn_build_same(build);
    if (!same_build && !l->told) ldn_build_tell(build, 1), l->told = 1;
    if (!slot || !same_build || !right_key(l, p) || !admitted(l, &p->node)) {
        send_packet(l->socket, from, REJECT, p->token, r->session, NULL, 0);
        return;
    }
    l->endpoints[slot] = *from;
    l->seen[slot] = plat_now_ns();
    l->tokens[slot] = p->token;
    r->nodes[slot] = p->node;
    r->nodes[slot].id = slot;
    r->count++;
    l->changes[slot] |= 1;
    rt_log("ldn: joined node %d (%u players)", slot, r->count);
    kern_event_signal(l->event);
    publish(l);
}

static int member(Local *l, const Packet *p, const PlatEndpoint *from, uint64_t token) {
    if (p->token != token || memcmp(l->room.session, p->session, 16) ||
        memcmp(&l->endpoints[0], from, sizeof *from)) return 0;
    if (p->kind == CLOSED || p->kind == REJECT) return -1;
    if (p->kind != ROSTER || !valid_room(&p->room, &l->lan, lan_ip(from->ip)) ||
        memcmp(l->room.session, p->room.session, 16)) return 0;
    for (int i = 1; i < 8; i++)
        if (p->room.nodes[i].connected && p->room.nodes[i].ip == l->lan.ip) return 1;
    return 0;
}

static void station_receive(Local *l, const Packet *p, const PlatEndpoint *from) {
    int result = member(l, p, from, l->tokens[0]);
    if (result < 0) { state(l, STATION, p->kind == REJECT ? 5 : 3); return; }
    if (!result) return;
    l->seen[0] = plat_now_ns();
    if (!memcmp(&l->room, &p->room, sizeof(Room))) return;
    for (int i = 0; i < 8; i++) {
        const Node *n = &p->room.nodes[i];
        if (n->connected != l->room.nodes[i].connected) l->changes[i] |= n->connected ? 1 : 2;
    }
    l->room = p->room;
    kern_event_signal(l->event);
}

// A guest may wait indefinitely for the readable event. Service the room even without IPC traffic.
static void pump(void *arg) {
    Local *l = arg;
    plat_mutex_lock(&l->lock);
    while (!l->stop) {
        if (l->state != HOST && l->state != JOINED) { plat_cond_wait(&l->wake, &l->lock); continue; }
        for (int j = 0; j < 32; j++) {
            Packet p;
            PlatEndpoint from;
            char build[LDN_BUILD_TEXT];
            int got = receive(l->socket, &l->lan, &p, &from, build);
            if (got < 0) break;
            if (!got) continue;
            if (l->state == HOST) host_receive(l, &p, &from, build);
            else station_receive(l, &p, &from);
            if (l->state == STATION) break;
        }
        uint64_t now = plat_now_ns();
        if (l->state == HOST) {
            for (int i = 1; i < 8; i++)
                if (l->room.nodes[i].connected && now - l->seen[i] > 6000 * MS) remove_node(l, i, 0);
            if (now >= l->next) publish(l);
        } else if (l->state == JOINED && now >= l->next) {
            if (now - l->seen[0] > 6000 * MS) state(l, STATION, 6);
            else send_packet(l->socket, &l->endpoints[0], ALIVE, l->tokens[0], l->room.session, NULL, 0);
            l->next = now + 500 * MS;
        }
        plat_cond_wait_ns(&l->wake, &l->lock, 15 * MS);
    }
    plat_mutex_unlock(&l->lock);
}

static void leave(Local *l, int value) {
    int host = l->state == HOST;
    if (host || l->state == JOINED) {
        for (int i = host; i < (host ? 8 : 1); i++) if (l->room.nodes[i].connected)
            send_packet(l->socket, &l->endpoints[i], host ? CLOSED : LEAVE, l->tokens[i], l->room.session, NULL, 0);
    }
    state(l, value, host ? 3 : 1);
}

static void release_local(IpcObject *o) {
    Local *l = o->state;
    plat_mutex_lock(&l->lock);
    if (l->state != NONE) leave(l, NONE);
    l->stop = 1;
    plat_cond_signal(&l->wake);
    plat_mutex_unlock(&l->lock);
    if (l->worker) plat_thread_join(l->worker);
    kern_obj_unref(l->event);
    free(l);
}

typedef struct {
    int16_t channel;
    uint8_t pad[6], intent[16], session[16];
    uint32_t type;
    uint8_t bssid[6], ssid[34], reserved[16];
    uint32_t flags;
} Scan;
_Static_assert(sizeof(Scan) == 104, "Scan layout");

static int matches(const Room *r, const Scan *f) {
    if (f->channel > 0 && f->channel != r->channel) return 0;
    if ((f->flags & 1) && memcmp(f->intent, r->intent, 8)) return 0;
    if ((f->flags & 2) && memcmp(f->session, r->session, 16)) return 0;
    if ((f->flags & 4) && f->type && f->type != r->type) return 0;
    if ((f->flags & 8) && memcmp(f->bssid, r->bssid, 6)) return 0;
    if ((f->flags & 16) && memcmp(f->ssid, r->ssid, r->ssid[0]+1)) return 0;
    return !(f->flags & 32) || !memcmp(f->intent+10, r->intent+10, 2);
}

static int discover(Local *l, const Scan *filter, Room *rooms, int capacity) {
    PlatSocket fd;
    uint64_t token;
    if (!plat_random(&token, sizeof token) || !open_udp(&l->lan, 0, &fd)) return 0;
    PlatEndpoint dest = endpoint(l->lan.peer, PORT);
    int count = l->found_count = 0;
    for (int pass = 0; pass < 2 && count < capacity; pass++) {
        send_packet(fd, &dest, DISCOVER, token, filter->flags & 2 ? filter->session : NULL, NULL, 0);
        uint64_t until = plat_now_ns() + 90 * MS;
        while (count < capacity && plat_now_ns() < until && plat_socket_poll(fd, 1, 90) > 0) {
            Packet p;
            PlatEndpoint from;
            char build[LDN_BUILD_TEXT];
            if (receive(fd, &l->lan, &p, &from, build) != 1 || p.kind != OFFER || p.token != token ||
                memcmp(from.port, dest.port, 2) || !valid_room(&p.room, &l->lan, lan_ip(from.ip)) ||
                !matches(&p.room, filter)) continue;
            int i = 0;
            while (i < count && memcmp(p.room.session, rooms[i].session, 16)) i++;
            if (i < count) continue;
            memcpy(l->found[count].session, p.room.session, 16);
            memcpy(l->found[count].build, build, sizeof build);
            rooms[count++] = p.room;
            l->found_count = count;
        }
    }
    plat_socket_close(fd);
    return count;
}

static uint32_t scan(Local *l, const IpcRequest *q, IpcResponse *s) {
    Scan filter;
    if (!ipc_in(q, &filter, 0, sizeof filter)) return R_INVALID_SIZE;
    if (l->state != READY && l->state != STATION) return LDN(32);
    uint64_t cap = ipc_out_buffer(q, 0).size / sizeof(Room);
    if (cap > MAX_ROOMS) cap = MAX_ROOMS;
    Room *rooms = calloc(cap, sizeof(Room));
    if (!rooms && cap) return R_OUT_OF_MEMORY;
    int16_t count = discover(l, &filter, rooms, (int)cap);
    size_t n = count * sizeof(Room);
    int ok = !n || ipc_write_out(q, s, 0, rooms, n) == n;
    free(rooms);
    if (!ok) return R_INVALID_ADDRESS;
    rt_log("ldn: scan flags %#x channel %d found %d", filter.flags, filter.channel, count);
    IPC_OUT(s, count);
    return 0;
}

static int read_buffer(const IpcRequest *q, void *out, size_t n) {
    IpcBuf b = ipc_in_buffer(q, 0);
    if (!n) return 1;
    if (b.size < n || !mem_guest_ok(b.addr, n, 0)) return 0;
    memcpy(out, (void *)(uintptr_t)b.addr, n);
    return 1;
}

static uint32_t create_room(Local *l, const IpcRequest *q) {
    if (l->state != AP) return LDN(32);
    int private = q->cmd == 203;
    unsigned user = private ? 100 : 68;
    Config config;
    if (!ipc_in(q, &config, user + 52, sizeof config)) return R_INVALID_SIZE;
    if (!config.limit || config.limit > 8 || config.version < 0) return LDN(96);
    Room room = {.channel = config.channel ? config.channel : 6, .signal = 3, .type = 2,
                 .limit = config.limit, .count = 1, .policy = l->policy};
    // Advertise data can be set between OpenAccessPoint and CreateNetwork.
    room.length = l->room.length;
    memcpy(room.data, l->room.data, room.length);
    memcpy(room.intent, config.intent, 16);
    memcpy(&room.security, q->in, 2);
    memcpy(l->security, q->in, sizeof l->security);
    int entries = 0;
    if (private) {
        uint64_t n = ipc_in_buffer(q, 0).size;
        if (n > sizeof l->allowed || n % sizeof l->allowed[0] || !read_buffer(q, l->allowed, n)) return LDN(96);
        entries = n / sizeof l->allowed[0];
        memcpy(room.random, q->in + 68, 16);
        memcpy(room.session, q->in + 84, 16);
    } else if (!plat_random(room.random, 16) || !plat_random(room.session, 16)) return LDN(64);
    if (!plat_random(&room.id, 8)) return LDN(64);
    room.nodes[0] = make_node(l, q->in + user, config.version);
    memcpy(room.bssid, room.nodes[0].mac, 6);
    room.ssid[0] = 32;
    for (int i = 0; i < 32; i++) {
        unsigned v = room.session[i/2];
        room.ssid[1+i] = "0123456789abcdef"[i & 1 ? v & 15 : v >> 4];
    }
    if (!open_udp(&l->lan, 1, &l->socket)) return LDN(64);
    l->allowed_count = entries;
    l->told = 0;
    l->room = room;
    memset(l->changes, 0, sizeof l->changes);
    l->changes[0] = 1;
    state(l, HOST, 0);
    return 0;
}

// The build of the host whose room this is, NULL when the last search did not find it (the host then checks alone).
static const char *host_build(const Local *l, const Room *r) {
    for (int i = 0; i < l->found_count; i++)
        if (!memcmp(l->found[i].session, r->session, 16)) return l->found[i].build;
    return NULL;
}

static uint32_t connect_room(Local *l, const IpcRequest *q) {
    if (l->state != STATION) return LDN(32);
    int private = q->cmd == 303;
    unsigned user = private ? 100 : 68;
    int version;
    if (!ipc_in(q, &version, user + 48, 4) || q->in_size < (private ? 192u : 124u)) return R_INVALID_SIZE;
    Room target;
    if (private) {
        Scan filter = {.flags = 35};
        memcpy(filter.intent, q->in + 160, 16);
        memcpy(filter.session, q->in + 84, 16);
        if (!discover(l, &filter, &target, 1) || memcmp(target.random, q->in + 68, 16)) return LDN(65);
    } else if (!read_buffer(q, &target, sizeof target)) return R_INVALID_SIZE;
    if (!valid_room(&target, &l->lan, target.nodes[0].ip)) return LDN(96);
    if (version != target.nodes[0].version) return LDN(version < target.nodes[0].version ? 113 : 114);
    const char *build = host_build(l, &target);
    if (build && !ldn_build_same(build)) {   // the results of the game's own version check, which it has a text for
        ldn_build_tell(build, 0);
        return LDN(ldn_build_later(build) ? 113 : 114);
    }
    struct { Node node; uint8_t key[LDN_KEY]; } join = {.node = make_node(l, q->in + user, version)};
    uint64_t token;
    if (!plat_random(&token, 8) || !open_udp(&l->lan, 0, &l->socket)) return LDN(64);
    ldn_key(join.key, q->in, target.session, token);
    l->room = target;
    l->endpoints[0] = endpoint(target.nodes[0].ip, PORT);
    for (int retry = 0; retry < 8; retry++) {
        send_packet(l->socket, &l->endpoints[0], JOIN, token, target.session, &join, sizeof join);
        if (plat_socket_poll(l->socket, 1, 150) <= 0) continue;
        Packet p;
        PlatEndpoint from;
        char sender[LDN_BUILD_TEXT];
        if (receive(l->socket, &l->lan, &p, &from, sender) != 1) continue;
        int result = member(l, &p, &from, token);
        if (!result) continue;
        if (result < 0) { plat_socket_close(l->socket); return LDN(67); }
        l->room = p.room;
        l->tokens[0] = token;
        l->seen[0] = plat_now_ns();
        l->next = 0;
        for (int i = 0; i < 8; i++) l->changes[i] = l->room.nodes[i].connected;
        state(l, JOINED, 0);
        return 0;
    }
    plat_socket_close(l->socket);
    return LDN(66);
}

static uint32_t info(Local *l, const IpcRequest *q, IpcResponse *s) {
    if (l->state != HOST && l->state != JOINED) return LDN(32);
    Room *r = &l->room;
    if (q->cmd == 2) {
        IPC_OUT(s, l->lan.ip);
        IPC_OUT(s, l->lan.mask);
    } else if (q->cmd == 4) {
        IPC_OUT(s, r->random);
        IPC_OUT(s, r->session);
    } else if (q->cmd == 5) {
        Config cfg = {.channel = r->channel, .limit = r->limit, .version = r->nodes[0].version};
        memcpy(cfg.intent, r->intent, 16);
        IPC_OUT(s, cfg);
    } else {
        if (ipc_out_buffer(q, 0).size < sizeof *r || ipc_write_out(q, s, 0, r, sizeof *r) != sizeof *r)
            return R_INVALID_SIZE;
        if (q->cmd == 101) {
            size_t n = ipc_out_buffer(q, 1).size;
            if (n > sizeof l->changes) n = sizeof l->changes;
            if (n % 8 || ipc_write_out(q, s, 1, l->changes, n) != n) return R_INVALID_SIZE;
            memset(l->changes, 0, n);
        }
    }
    return 0;
}

static uint32_t host_command(Local *l, const IpcRequest *q) {
    if (l->state != HOST && l->state != AP) return LDN(32);
    if (q->cmd == 202 || q->cmd == 203) return create_room(l, q);
    if (q->cmd == 207) {
        if (!q->in_size || q->in[0] > 3) return LDN(96);
        l->room.policy = l->policy = q->in[0];
    } else if (q->cmd == 208) {
        if (l->filters == 8 || q->in_size < 6) return LDN(96);
        memcpy(l->filter[l->filters++], q->in, 6);
    } else if (q->cmd == 209) {
        l->filters = 0;
    } else if (l->state != HOST && q->cmd != 206) return LDN(32);
    else if (q->cmd == 204) leave(l, AP);
    else if (q->cmd == 205) {
        uint32_t ip;
        if (!ipc_in(q, &ip, 0, 4)) return R_INVALID_SIZE;
        for (int i = 1; i < 8; i++)
            if (l->room.nodes[i].connected && l->room.nodes[i].ip == ip) remove_node(l, i, 1);
    } else if (q->cmd == 206) {
        uint64_t n = ipc_in_buffer(q, 0).size;
        if (n > sizeof l->room.data || !read_buffer(q, l->room.data, n)) return LDN(96);
        memset(l->room.data + n, 0, sizeof l->room.data - n);
        l->room.length = n;
    }
    if (l->state == HOST && (q->cmd == 206 || q->cmd == 207)) publish(l);
    return 0;
}

static uint32_t dispatch(Local *l, const IpcRequest *q, IpcResponse *s) {
    switch (q->cmd) {
    case 0: IPC_OUT(s, l->state); return 0;
    case 3: IPC_OUT(s, l->reason); return 0;
    case 1: case 2: case 4: case 5: case 101: return info(l, q, s);
    case 100: {
        KObject *read = kern_event_readable(l->event);
        uint32_t result = kern_handle_add(read, s->copy);
        kern_obj_unref(read);
        if (!result) s->ncopy = 1;
        return result;
    }
    case 102: case 103: return scan(l, q, s);
    case 106: return ipc_in(q, &l->protocol, 0, 4) ? 0 : R_INVALID_SIZE;
    case 200: case 300:
        if (l->state != READY) return LDN(32);
        l->filters = l->policy = 0;
        l->room = (Room){0};
        state(l, q->cmd == 200 ? AP : STATION, 0);
        return 0;
    case 201: case 301:
        if (q->cmd == 201 ? l->state != AP && l->state != HOST : l->state != STATION && l->state != JOINED)
            return LDN(32);
        leave(l, READY);
        return 0;
    case 302: case 303: return connect_room(l, q);
    case 304:
        if (l->state != JOINED) return LDN(32);
        leave(l, STATION);
        return 0;
    case 400: case 402:
        if (l->state != NONE) return LDN(32);
        if (!q->send_pid || q->in_size < (q->cmd == 400 ? 8u : 16u)) return LDN(96);
        if (!lan_select(&l->lan)) return LDN(64);
        if (!l->worker) l->worker = plat_thread_start(pump, l, 0, "local play");
        if (!l->worker) return R_OUT_OF_RESOURCE;
        state(l, READY, 0);
        return 0;
    case 401:
        leave(l, NONE);
        return 0;
    default: return host_command(l, q);
    }
}

static void command(IpcObject *o, const IpcRequest *q, IpcResponse *s) {
    Local *l = o->state;
    plat_mutex_lock(&l->lock);
    s->result = dispatch(l, q, s);
    if (s->result && q->cmd != 1) rt_log("ldn: command %u in state %d returned %#x", q->cmd, l->state, s->result);
    plat_mutex_unlock(&l->lock);
}

static const IpcCommand LOCAL_CMDS[] = {
    {0, "GetState", command}, {1, "GetNetworkInfo", command}, {2, "GetIpv4Address", command},
    {3, "GetDisconnectReason", command}, {4, "GetSecurityParameter", command}, {5, "GetNetworkConfig", command},
    {100, "AttachStateChangeEvent", command}, {101, "GetNetworkInfoLatestUpdate", command},
    {102, "Scan", command}, {103, "ScanPrivate", command}, {106, "SetProtocol", command},
    {200, "OpenAccessPoint", command}, {201, "CloseAccessPoint", command}, {202, "CreateNetwork", command},
    {203, "CreateNetworkPrivate", command}, {204, "DestroyNetwork", command}, {205, "Reject", command},
    {206, "SetAdvertiseData", command}, {207, "SetStationAcceptPolicy", command},
    {208, "AddAcceptFilterEntry", command}, {209, "ClearAcceptFilter", command},
    {300, "OpenStation", command}, {301, "CloseStation", command}, {302, "Connect", command},
    {303, "ConnectPrivate", command}, {304, "Disconnect", command}, {400, "Initialize", command},
    {401, "Finalize", command}, {402, "InitializeWithVersion", command},
};
static const IpcInterface LOCAL = {"nn::ldn::detail::IUserLocalCommunicationService", LOCAL_CMDS,
                                   COUNT(LOCAL_CMDS), 0, 0, release_local};

static void register_client(IpcObject *o, const IpcRequest *q, IpcResponse *s) {
    if (!q->send_pid || q->in_size < 8) s->result = LDN(96);
}
static const IpcCommand MONITOR_CMDS[] = {{0, "RegisterClient", register_client}};
static const IpcInterface MONITOR = {"nn::ldn::detail::IClientProcessMonitor", MONITOR_CMDS,
                                     COUNT(MONITOR_CMDS), 0, 0, NULL};

static void create(IpcObject *o, const IpcRequest *q, IpcResponse *s) {
    if (q->cmd == 1) { ipc_object_return(s, ipc_object_new(&MONITOR, NULL)); return; }
    Local *l = calloc(1, sizeof *l);
    if (!l) { s->result = R_OUT_OF_MEMORY; return; }
    l->event = kern_event_new(0);
    ipc_object_return(s, ipc_object_new(&LOCAL, l));
}
static const IpcCommand CREATOR_CMDS[] = {
    {0, "CreateUserLocalCommunicationService", create}, {1, "CreateClientProcessMonitor", create},
};
static const IpcInterface CREATOR = {"nn::ldn::detail::IUserServiceCreator", CREATOR_CMDS,
                                     COUNT(CREATOR_CMDS), 0x1000, 0, NULL};
IpcObject *ldn_u_new(void) { return ipc_object_new(&CREATOR, NULL); }
