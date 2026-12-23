// Motion from a DSU server (see pad_dsu.h). doc: docs/dev/reference/input.md#motion-from-a-dsu-server
//
// The protocol (v1993.github.io/cemuhook-protocol, version 1001), its axes and the request a second come from
// mkw-recomp's runtime/input/dsu.c @ d44ba714 (MIT, Copyright (c) 2026 Adrià: THIRD_PARTY_NOTICES.md). Ours: the
// project's sockets, which reach this PC and its network only, a thread that exists while the setting is on, and the
// checks of the values. A packet is a 16 byte header, little endian ("DSUC" from a client, "DSUS" from a server, u16
// version, u16 length after the header, u32 CRC-32 of the packet with this field zero, u32 sender), then the message.
#include "pad_dsu.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "base/cfg_hooks.h"
#include "base/log.h"
#include "platform/plat_socket.h"
#include "platform/platform.h"

#define VERSION 1001
#define PAD_DATA 0x100002u
#define FRESH_NS 200000000ull      // an older reading is no motion: the server or its controller went away
#define REQUEST_NS 1000000000ull   // a server sends for a few seconds after each request
#define RETRY_NS 3000000000ull

static struct {
    PlatMutex lock;                // everything but thread
    PlatCond wake;
    int stop, changed;
    char server[64];
    PadMotion motion[DSU_SLOTS];
    uint64_t at[DSU_SLOTS];        // when it came; 0: never
    PlatThread *thread;            // the settings' thread's own
} g;

// ---- the protocol
static void put(uint8_t *p, uint32_t v, int n) {
    for (int i = 0; i < n; i++) p[i] = (uint8_t)(v >> (8 * i));
}
static uint32_t get(const uint8_t *p, int n) {
    uint32_t v = 0;
    for (int i = 0; i < n; i++) v |= (uint32_t)p[i] << (8 * i);
    return v;
}
static float get_float(const uint8_t *p) {
    uint32_t u = get(p, 4);
    float f;
    memcpy(&f, &u, 4);
    return f;
}

// The packet's CRC-32 (zlib's), its own field taken as zero.
static uint32_t sum(const uint8_t *p, int n) {
    uint32_t c = 0xffffffffu;
    for (int i = 0; i < n; i++) {
        c ^= i >= 8 && i < 12 ? 0 : p[i];
        for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xedb88320u & (0u - (c & 1)));
    }
    return ~c;
}

void dsu_seal(uint8_t *p, int n) { put(p + 8, sum(p, n), 4); }

void dsu_request(uint8_t out[DSU_REQUEST_SIZE], uint32_t id) {
    memset(out, 0, DSU_REQUEST_SIZE);
    memcpy(out, "DSUC", 4);
    put(out + 4, VERSION, 2), put(out + 6, DSU_REQUEST_SIZE - 16, 2);
    put(out + 12, id, 4), put(out + 16, PAD_DATA, 4);
    dsu_seal(out, DSU_REQUEST_SIZE);
}

// The protocol's axes are the DualShock 4's as DS4Windows serves them: x to the right, y up out of the face, z away
// from the player; the acceleration in G as gravity reads it (flat, face up: y is -1); pitch (front edge up), yaw (to
// the right) and roll (right side down) in degrees a second. PadMotion's are in pad.h.
int dsu_read(const uint8_t *p, int n, int *slot, PadMotion *out) {
    if (n < DSU_PAD_SIZE || memcmp(p, "DSUS", 4) || get(p + 4, 2) != VERSION || get(p + 16, 4) != PAD_DATA) return 0;
    int len = (int)get(p + 6, 2) + 16;
    if (len < DSU_PAD_SIZE || len > n || sum(p, len) != get(p + 8, 4)) return 0;
    if (p[20] >= DSU_SLOTS || p[21] != 2 || !p[31]) return 0;   // the slot has no controller
    float a[3], w[3];
    for (int i = 0; i < 3; i++) {
        a[i] = get_float(p + 76 + 4 * i), w[i] = get_float(p + 88 + 4 * i) / 360;
        if (!isfinite(a[i]) || !isfinite(w[i])) return 0;       // it would stay in the orientation for good
    }
    *slot = p[20];
    *out = (PadMotion){.accel = {a[0], -a[2], a[1]}, .gyro = {w[0], w[2], -w[1]}};
    return 1;
}

int dsu_server(const char *text, uint8_t ip[4], uint8_t port[2]) {
    long v[5] = {127, 0, 0, 1, 26760};
    const char *p = text;
    if (!strncmp(p, "localhost", 9)) {
        p += 9;
    } else {
        for (int i = 0; i < 4; i++) {
            char *end;
            if (*p < '0' || *p > '9' || (v[i] = strtol(p, &end, 10)) > 255 || (i < 3 && *end != '.')) return 0;
            p = end + (i < 3);
        }
    }
    if (*p == ':') {
        char *end;
        if (p[1] < '0' || p[1] > '9' || (v[4] = strtol(p + 1, &end, 10)) < 1 || v[4] > 65535) return 0;
        p = end;
    }
    if (*p) return 0;
    for (int i = 0; i < 4; i++) ip[i] = (uint8_t)v[i];
    port[0] = (uint8_t)(v[4] >> 8), port[1] = (uint8_t)v[4];
    return 1;
}

// ---- the client
int dsu_motion(int slot, PadMotion *out) {
    if (slot < 0 || slot >= DSU_SLOTS) return 0;
    plat_mutex_lock(&g.lock);
    int fresh = g.at[slot] && plat_now_ns() - g.at[slot] <= FRESH_NS;
    if (fresh) *out = g.motion[slot];
    plat_mutex_unlock(&g.lock);
    return fresh;
}

static void take(const uint8_t *p, int n) {
    int slot;
    PadMotion m;
    if (!dsu_read(p, n, &slot, &m)) return;
    uint64_t t = plat_now_ns();
    plat_mutex_lock(&g.lock);
    int came = !g.at[slot] || t - g.at[slot] > FRESH_NS;
    g.motion[slot] = m, g.at[slot] = t;
    plat_mutex_unlock(&g.lock);
    if (came) rt_log("dsu: motion from the server's slot %d, for player %d if their controller has none", slot, slot + 1);
}

static int connect_to(const char *server, PlatSocket *s) {
    PlatEndpoint at;
    if (!dsu_server(server, at.ip, at.port)) return 0;   // the setting's check said why
    if (plat_socket_open(2, 17, s)) return 0;
    int r = plat_socket_connect(*s, &at);                // from here only that server's packets arrive
    if (!r) return rt_log("dsu: asking %s for motion", server), 1;
    plat_socket_close(*s);
    rt_say("dsu: %s cannot be reached: the DSU server has to be on this PC or its own network", server);
    return 0;
}

// Asks once a second and keeps the newest reading, until the settings change.
static void follow(PlatSocket s) {
    uint8_t packet[512];
    uint64_t next = 0;
    const uint32_t id = (uint32_t)plat_now_ns();
    for (;;) {
        plat_mutex_lock(&g.lock);
        int done = g.stop || g.changed;
        plat_mutex_unlock(&g.lock);
        if (done) return;
        uint64_t t = plat_now_ns();
        if (t >= next) {
            dsu_request(packet, id);
            plat_socket_send(s, packet, DSU_REQUEST_SIZE, 0, NULL);
            next = t + REQUEST_NS;
        }
        // an error (nothing listens there yet) is read off the socket too, and the next request tries again
        int ready = plat_socket_poll(s, 1, 100), n = 0;
        if (ready <= 0) continue;
        while ((n = plat_socket_recv(s, packet, sizeof packet, 0, NULL)) > 0) take(packet, n);
        if (!(ready & 1)) plat_sleep_ns(100000000);
    }
}

static void client(void *arg) {
    (void)arg;
    for (;;) {
        char server[sizeof g.server];
        PlatSocket s;
        plat_mutex_lock(&g.lock);
        g.changed = 0;
        snprintf(server, sizeof server, "%s", g.server);
        int stop = g.stop;
        plat_mutex_unlock(&g.lock);
        if (stop) return;
        if (connect_to(server, &s)) {
            follow(s);
            plat_socket_close(s);
            continue;
        }
        plat_mutex_lock(&g.lock);
        if (!g.stop && !g.changed) plat_cond_wait_ns(&g.wake, &g.lock, RETRY_NS);
        plat_mutex_unlock(&g.lock);
    }
}

void dsu_stop(void) {
    if (!g.thread) return;
    plat_mutex_lock(&g.lock);
    g.stop = 1;
    plat_cond_signal(&g.wake);
    plat_mutex_unlock(&g.lock);
    plat_thread_join(g.thread);
    g.thread = NULL;
    g.stop = 0;
    memset(g.at, 0, sizeof g.at);
}

static int g_on;   // atomic: dsu-motion, for npad.c's thread
int dsu_on(void) { return __atomic_load_n(&g_on, __ATOMIC_RELAXED); }

static void on_dsu(void *ctx, const char *key, const char *value) {
    (void)ctx;
    if (!strcmp(key, "dsu-server")) {
        plat_mutex_lock(&g.lock);
        snprintf(g.server, sizeof g.server, "%s", value);
        g.changed = 1;
        plat_cond_signal(&g.wake);
        plat_mutex_unlock(&g.lock);
        return;
    }
    __atomic_store_n(&g_on, !strcmp(value, "1"), __ATOMIC_RELAXED);
    if (!dsu_on()) {
        dsu_stop();
    } else if (!g.thread) {
        g.thread = plat_thread_start(client, NULL, 0, "dsu");
        if (!g.thread) rt_say("dsu: its thread cannot start: no motion from another device");
    }
}

static int check_server(void *ctx, const CfgStore *s, const char *key, const char *value, char *why, size_t cap) {
    (void)ctx, (void)s, (void)key;
    uint8_t ip[4], port[2];
    if (dsu_server(value, ip, port)) return 1;
    return snprintf(why, cap, "not an IPv4 address with an optional port, such as 192.168.0.7:26760"), 0;
}

void dsu_settings(void) {
    cfg_check_provide("dsu-server", check_server, NULL);
    cfg_watch("dsu-server", on_dsu, NULL);
    cfg_watch("dsu-motion", on_dsu, NULL);
    on_dsu(NULL, "dsu-server", cfg_str("dsu-server"));
    on_dsu(NULL, "dsu-motion", cfg_bool("dsu-motion") ? "1" : "0");
}
