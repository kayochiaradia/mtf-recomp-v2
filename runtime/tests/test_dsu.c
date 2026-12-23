// Motion from a DSU server: the protocol's packets, and the client against a server of the test's own on loopback, up
// to the game's six-axis samples. doc: docs/dev/reference/input.md#motion-from-a-dsu-server
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "base/cfg_hooks.h"
#include "input/hid_shmem.h"
#include "input/npad.h"
#include "input/pad_dsu.h"
#include "platform/plat_socket.h"
#include "platform/platform.h"
#include "selftest.h"

static void put_float(uint8_t *p, float f) { memcpy(p, &f, 4); }

// A server's reading: acceleration in G and turning in degrees a second, in the protocol's axes.
static void reading(uint8_t p[DSU_PAD_SIZE], int slot, const float acc[3], const float gyro[3]) {
    memset(p, 0, DSU_PAD_SIZE);
    memcpy(p, "DSUS\xe9\x03", 6);
    p[6] = DSU_PAD_SIZE - 16;
    p[16] = 2, p[18] = 0x10;                             // message 0x100002
    p[20] = (uint8_t)slot, p[21] = 2, p[22] = 2, p[31] = 1;   // connected, a full gyro, active
    for (int i = 0; i < 3; i++) put_float(p + 76 + 4 * i, acc[i]), put_float(p + 88 + 4 * i, gyro[i]);
    dsu_seal(p, DSU_PAD_SIZE);
}

static void t_packets(Cpu *c) {
    (void)c;
    uint8_t p[DSU_PAD_SIZE + 8], bad[DSU_PAD_SIZE];
    // the sum is Python's zlib.crc32 over the packet with its own field zero
    dsu_request(p, 0x11223344);
    CHECK(!memcmp(p, "DSUC\xe9\x03\x0c\x00", 8) && !memcmp(p + 12, "\x44\x33\x22\x11\x02\x00\x10\x00", 8));
    CHECK(!memcmp(p + 8, "\x6f\x41\x5d\x75", 4));
    // lying flat and turning left a quarter turn a second: y is -1 G, yaw (right positive) -90
    reading(p, 2, (float[]){0, -1, 0}, (float[]){0, -90, 0});
    int slot = -1;
    PadMotion m;
    CHECK(dsu_read(p, DSU_PAD_SIZE, &slot, &m) && slot == 2);
    CHECK(m.accel[0] == 0 && m.accel[1] == 0 && m.accel[2] == -1);
    CHECK(m.gyro[0] == 0 && m.gyro[1] == 0 && fabsf(m.gyro[2] - 0.25f) < 1e-6f);
    // front edge up and right side down: about x and about y (away from the player)
    reading(p, 0, (float[]){0.5f, 0, -0.25f}, (float[]){360, 0, 180});
    CHECK(dsu_read(p, DSU_PAD_SIZE, &slot, &m) && m.accel[0] == 0.5f && m.accel[1] == 0.25f);
    CHECK(m.gyro[0] == 1 && m.gyro[1] == 0.5f && m.gyro[2] == 0);
    CHECK(!dsu_read(p, DSU_PAD_SIZE - 1, &slot, &m));   // cut
    static const int AT[] = {0, 4, 8, 16, 20, 80};      // its magic, version, sum, message, slot, a value
    for (int i = 0; i < 6; i++) {
        memcpy(bad, p, sizeof bad), bad[AT[i]] ^= 0x10;
        CHECK(!dsu_read(bad, sizeof bad, &slot, &m));
    }
    memcpy(bad, p, sizeof bad), bad[21] = 0, dsu_seal(bad, sizeof bad);   // the slot has no controller
    CHECK(!dsu_read(bad, sizeof bad, &slot, &m));
    memcpy(bad, p, sizeof bad), put_float(bad + 88, NAN), dsu_seal(bad, sizeof bad);   // not a number: no turning
    CHECK(!dsu_read(bad, sizeof bad, &slot, &m));

    uint8_t ip[4], port[2];
    CHECK(dsu_server("192.168.0.7", ip, port) && !memcmp(ip, "\xc0\xa8\x00\x07", 4) && !memcmp(port, "\x68\x88", 2));
    CHECK(dsu_server("localhost:80", ip, port) && !memcmp(ip, "\x7f\x00\x00\x01", 4) && !memcmp(port, "\x00\x50", 2));
    static const char *const WRONG[] = {"", "phone.lan", "1.2.3", "1.2.3.256", "1.2.3.4:", "1.2.3.4:0", "1.2.3.4:70000", "1.2.3.4x"};
    for (int i = 0; i < 8; i++) CHECK(!dsu_server(WRONG[i], ip, port));
}

static void still(PadDevice *d, uint64_t t, PadState *out) {
    (void)d, (void)t;
    *out = (PadState){.connected = 1, .battery = PAD_BATTERY_UNKNOWN};
}

// Answers one request with a reading, as a server does; 0 when none came in 3 s.
static int serve(PlatSocket s, const uint8_t *p) {
    uint8_t req[64];
    PlatEndpoint from;
    if (!(plat_socket_poll(s, 1, 3000) & 1)) return 0;
    if (plat_socket_recv(s, req, sizeof req, 0, &from) != DSU_REQUEST_SIZE || memcmp(req, "DSUC", 4)) return 0;
    return plat_socket_send(s, p, DSU_PAD_SIZE, 0, &from) == DSU_PAD_SIZE;
}

static int arrives(int slot, PadMotion *m) {
    for (int i = 0; i < 500; i++, plat_sleep_ns(2000000))
        if (dsu_motion(slot, m)) return 1;
    return 0;
}

static void t_client(Cpu *c) {
    (void)c;
    PlatSocket s;
    PlatEndpoint at = {{0, 0}, {127, 0, 0, 1}};
    CHECK_EQ(plat_socket_open(2, 17, &s), 0);
    CHECK_EQ(plat_socket_bind(s, &at), 0);
    CHECK_EQ(plat_socket_name(s, 0, &at), 0);
    char server[40];
    snprintf(server, sizeof server, "127.0.0.1:%d", at.port[0] << 8 | at.port[1]);
    dsu_settings();
    PadMotion m;
    CHECK(!dsu_motion(0, &m));   // off by default
    cfg_set("dsu-server", server, "self-test");
    cfg_set("dsu-motion", "1", "self-test");
    uint8_t p[DSU_PAD_SIZE];
    reading(p, 0, (float[]){0, -1, 0}, (float[]){0, -90, 0});
    CHECK(serve(s, p));
    CHECK(arrives(0, &m) && m.accel[2] == -1);
    CHECK(!dsu_motion(1, &m));   // player 2's slot has none

    // a controller without a gyro on No1: the game sees a sensor that turns
    npad_test_reset();
    PadDevice d = {.name = "no gyro", .kind = PAD_KIND_FULL, .sample = still};
    hid_npad_set_styles(0x1f);
    hid_npad_set_ids((const uint32_t[]){0, 1, 2, 3, 0x20}, 5);
    hid_npad_activate();
    npad_device_add(&d, NPAD_JOIN_OWN);
    hid_npad_six_axis(0x00000003u, 1);
    npad_tick(5000000);
    SixAxisState six;
    hid_shmem_read(0x9a00 + 0x1758 + 0x20 + 8, &six, sizeof six);
    CHECK_EQ(six.attributes, 1);
    CHECK(fabsf(six.gyro[2] - 0.25f) < 1e-6f);
    plat_sleep_ns(250000000);    // the server stopped: 200 ms later the sensor is gone again
    CHECK(!dsu_motion(0, &m));
    cfg_set("dsu-motion", "0", "self-test");
    dsu_stop();
    npad_device_remove(&d);
    npad_test_reset();
    plat_socket_close(s);
}

const SelfTest st_dsu[] = {
    {"input-dsu-packets", NULL, t_packets},
    {"input-dsu-client", NULL, t_client},
    {NULL, NULL, NULL},
};
