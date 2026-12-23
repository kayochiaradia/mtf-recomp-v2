// Switch 2 controllers over Bluetooth LE (see pad_switch2.h). doc: docs/dev/reference/switch2-bluetooth.md
//
// The first conversation (identity, pairing, calibration, features), the lights written every second to keep the link,
// the packet every 15 ms and the silent packets after a vibration are mkw-recomp's runtime/input/switch2.c @ d44ba714
// (MIT, Copyright (c) 2026 Adrià), after seedds/mkw-neo (MIT): THIRD_PARTY_NOTICES.md. Ours: a PadDevice instead of a
// virtual SDL joystick (both Joy-Cons' motion, the game's own vibration values, real identities), and two threads, so
// a controller that connects does not hold the others' readings back.
//
// "switch2" hears the radio, plays vibration and is the only one that adds and removes devices and sessions;
// "switch2-link" connects one controller at a time and holds its first conversation. g.lock covers the state and is
// taken inside npad.c's lock (read, hd, lights), so npad.c is never called with it held.
#include "pad_switch2.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "base/cfg_hooks.h"
#include "base/log.h"
#include "dispatch.h"
#include "npad.h"
#include "pad_gamepad.h"
#include "platform/platform.h"
#include "rumble.h"
#include "switch2_proto.h"

#define MS 1000000ull
#define SECOND (1000 * MS)
#define REPLY_NS (2 * SECOND)
#define PACKET_NS (3 * S2_SLOT_NS)
#define LIGHTS_NS SECOND            // a link without a write from here ends after about ten seconds
#define SILENT_NS (500 * MS)        // no report for this long: the link is failing; nothing stays held
#define RETRY_NS (10 * SECOND)      // after a failed connection
enum { MAX_SESSIONS = 8, QUIET_PACKETS = 3 };

enum { CH_COMMAND, CH_REPLY, CH_INPUT, CH_VIBRATE_PRO, CH_VIBRATE_L, CH_VIBRATE_R, CHANNELS };
static const char *const UUIDS[CHANNELS] = {S2_UUID_COMMAND, S2_UUID_REPLY, S2_UUID_INPUT, S2_UUID_VIBRATE_PRO,
                                            S2_UUID_VIBRATE_L, S2_UUID_VIBRATE_R};
#define CH_NEEDED (1u << CH_COMMAND | 1u << CH_REPLY | 1u << CH_INPUT)

// What the player holds: a Pro Controller 2 or one Joy-Con 2 (one session), or both Joy-Con 2 (left, right)
typedef struct Session Session;
typedef struct Pad {
    PadDevice *dev;
    Session *part[2];               // a pair: left and right; else the only one is [0]
    GpSamples samples;
    S2VibrateLog log;
    uint64_t value_at[2];           // when the game last set each side
    int player;
    struct Pad *next;
} Pad;

typedef enum { S_FREE, S_LINKING, S_READY, S_PLAYING } Phase;
struct Session {
    Phase phase;
    int gone;                       // disconnected, or its conversation failed
    uint64_t address;
    uint16_t product;
    char serial[15];
    S2Stick stick[2];
    S2Rest rest;
    float factory[3];               // the gyro's offset from its memory
    int have_factory;
    S2Report report;
    uint64_t report_at;             // 0: none yet
    int want, got;                  // the command whose reply is awaited; it came
    uint8_t reply[S2_MEMORY_DATA + 0x40];
    int reply_n;
    S2VibrateCursor cursor;
    uint8_t seq;
    int quiet;                      // silent packets still to send
    int lit;                        // the player its lights show
    uint64_t lights_at;
    Pad *pad;
};

static struct {
    PlatMutex lock;                 // everything below but the threads and the radio
    PlatCond wake;                  // a reply, a candidate, or the stop
    int stop;
    Session s[MAX_SESSIONS];
    Pad *pads;                      // changed by "switch2" only
    struct { uint64_t address, until; } failed[MAX_SESSIONS];
    struct { uint64_t address; uint16_t product; int use; } candidate;   // use 0 (S2_IGNORE): none
    uint8_t own[6];
    const S2Radio *radio;
    PlatThread *events, *link;      // the settings' thread's own
} g;

static const char *product_name(uint16_t product) {
    return product == S2_PRO ? "Pro Controller 2" : product == S2_JOYCON_L ? "Joy-Con 2 (L)" : "Joy-Con 2 (R)";
}

// ---- the first conversation, on "switch2-link"
// One command and its reply (the controller has one channel for them). 0: no reply, or it is gone.
static int command(Session *s, int cmd, int sub, const uint8_t *payload, size_t n) {
    uint8_t f[S2_FRAME + S2_PAYLOAD_MAX];
    size_t len = s2_command(f, cmd, sub, payload, n);
    plat_mutex_lock(&g.lock);
    s->want = cmd, s->got = 0;
    plat_mutex_unlock(&g.lock);
    int sent = g.radio->write(s->address, CH_COMMAND, f, len);
    plat_mutex_lock(&g.lock);
    for (uint64_t end = plat_now_ns() + REPLY_NS, t; sent && !s->got && !s->gone && !g.stop && (t = plat_now_ns()) < end;)
        plat_cond_wait_ns(&g.wake, &g.lock, end - t);
    int got = s->got;
    s->want = 0;
    plat_mutex_unlock(&g.lock);
    if (!got) rt_log("switch2: %s: no reply to command %02x.%02x", product_name(s->product), cmd, sub);
    return got;
}

static int read_memory(Session *s, uint32_t at, uint8_t *out, uint8_t n) {
    uint8_t p[8];
    s2_memory_payload(p, n, at);
    if (!command(s, S2_CMD_MEMORY, S2_MEMORY_READ, p, sizeof p)) return 0;
    if (s->reply_n < S2_MEMORY_DATA + n || s->reply[8] != n) return 0;
    memcpy(out, s->reply + S2_MEMORY_DATA, n);
    return 1;
}

static void read_stick(Session *s, int k) {   // the player's own calibration, else the factory's
    static const uint32_t USER[2][2] = {{S2_AT_USER_STICK1}, {S2_AT_USER_STICK2, S2_AT_USER_STICK2_SDL}};
    uint8_t d[11];
    s2_stick_default(&s->stick[k]);
    for (int i = 0; i < 2 && USER[k][i]; i++)
        if (read_memory(s, USER[k][i], d, sizeof d) && s2_stick_parse_user(d, sizeof d, &s->stick[k])) return;
    if (read_memory(s, k ? S2_AT_STICK2 : S2_AT_STICK1, d, sizeof d)) s2_stick_parse(d, sizeof d, &s->stick[k]);
}

// The console's own pairing: this PC's address twice, then two keys of this PC's choosing. From then on a button press
// calls this PC. A step that fails leaves it playing now, and needing Sync again.
static void pair(Session *s) {
    uint8_t host[14] = {0, 2}, key[17] = {0}, zero = 0;
    memcpy(host + 2, g.own, 6), memcpy(host + 8, g.own, 6);
    int ok = command(s, S2_CMD_PAIR, S2_PAIR_HOST, host, sizeof host) && plat_random(key + 1, 16) &&
             command(s, S2_CMD_PAIR, S2_PAIR_KEY1, key, sizeof key) && plat_random(key + 1, 16) &&
             command(s, S2_CMD_PAIR, S2_PAIR_KEY2, key, sizeof key) && command(s, S2_CMD_PAIR, S2_PAIR_DONE, &zero, 1);
    rt_log("switch2: %s %s", product_name(s->product), ok ? "paired: from now on any of its buttons connects it"
                                                          : "not paired: it plays now and needs Sync again next time");
}

static int converse(Session *s, int use) {
    uint8_t id[0x40], gyro[16], on[4] = {S2_FEATURES};
    const uint8_t rate[2] = {0x85, 0};
    unsigned found = 0;
    if (!g.radio->connect(s->address, UUIDS, CHANNELS, &found)) return rt_log("switch2: the connection failed"), 0;
    if ((found & CH_NEEDED) != CH_NEEDED) return rt_log("switch2: not a Switch 2 controller's service"), 0;
    if (!g.radio->listen(s->address, CH_REPLY)) return rt_log("switch2: its replies cannot be heard"), 0;
    if (!read_memory(s, S2_AT_IDENTITY, id, sizeof id) || !s2_identity(id, sizeof id, &s->product, s->serial))
        return rt_log("switch2: it did not say what it is"), 0;
    if (use == S2_PAIR) pair(s);
    if (s->product == S2_JOYCON_R && read_memory(s, S2_AT_GYRO, gyro, sizeof gyro))
        s->have_factory = s2_gyro_factory(gyro, sizeof gyro, s->factory);
    read_stick(s, 0);
    if (s->product == S2_PRO) read_stick(s, 1);
    command(s, S2_CMD_FEATURE, S2_FEATURE_SET, on, sizeof on);
    if (!command(s, S2_CMD_FEATURE, S2_FEATURE_ENABLE, on, sizeof on)) return 0;
    int fast = g.radio->describe(s->address, CH_INPUT, S2_UUID_RATE, rate, sizeof rate);
    if (!g.radio->listen(s->address, CH_INPUT)) return rt_log("switch2: its readings cannot be heard"), 0;
    rt_log("switch2: %s connected%s", product_name(s->product), fast ? "" : ", at its idle report rate");
    return 1;
}

static Session *free_session(void) {   // under g.lock
    for (int i = 0; i < MAX_SESSIONS; i++)
        if (g.s[i].phase == S_FREE) return &g.s[i];
    return NULL;
}

static void link_thread(void *arg) {
    (void)arg;
    plat_mutex_lock(&g.lock);
    while (!g.stop) {
        Session *s = g.candidate.use != S2_IGNORE ? free_session() : NULL;
        if (!s) {
            plat_cond_wait_ns(&g.wake, &g.lock, SECOND);
            continue;
        }
        int use = g.candidate.use;
        *s = (Session){.phase = S_LINKING, .address = g.candidate.address, .product = g.candidate.product, .lit = -1};
        g.candidate.use = S2_IGNORE;
        plat_mutex_unlock(&g.lock);
        rt_log("switch2: %s %s", product_name(s->product), use == S2_PAIR ? "in Sync, connecting" : "calls this PC");
        int ok = converse(s, use);
        plat_mutex_lock(&g.lock);
        if (!ok) s->gone = 1;
        s->phase = S_READY;   // "switch2" takes it from here
    }
    plat_mutex_unlock(&g.lock);
}

// ---- the device, called by hid with npad.c's lock held
static void src_read(void *ctx, GpReading *r) {
    Pad *p = ctx;
    uint64_t now = plat_now_ns();
    plat_mutex_lock(&g.lock);
    gp_samples_read(&p->samples, r, plat_input_session());
    for (int k = 0; k < 2; k++) {
        const Session *s = p->part[k];
        if (!s || !s->report_at || now - s->report_at <= SILENT_NS) continue;
        r->raw = (GpRaw){0}, r->motion_valid = 0;
    }
    plat_mutex_unlock(&g.lock);
    r->connected = 1;   // until the device is taken away
}

static void src_hd(void *ctx, int side, const PadVibration *v) {
    Pad *p = ctx;
    PadVibration scaled = *v;   // rumble-strength at its default leaves the game's values as they are
    float k = (float)rumble_strength_percent() / RUMBLE_STRENGTH;
    scaled.amp_low *= k, scaled.amp_high *= k;
    uint64_t now = plat_now_ns();
    plat_mutex_lock(&g.lock);
    s2_log_add(&p->log, now, side, s2_haptic(&scaled));
    p->value_at[side] = now;
    plat_mutex_unlock(&g.lock);
}

static void src_lights(void *ctx, int player) {
    plat_mutex_lock(&g.lock);
    ((Pad *)ctx)->player = player;
    plat_mutex_unlock(&g.lock);
}

// ---- reports
static void add_part(const Session *s, int k, GpReading *r) {
    const S2Report *in = &s->report;
    s2_buttons(in->buttons, &r->raw);
    if (s->product != S2_JOYCON_R) s2_stick_apply(&s->stick[0], in->lx, in->ly, &r->raw.lx, &r->raw.ly);
    if (s->product != S2_JOYCON_L)
        s2_stick_apply(&s->stick[s->product == S2_PRO], in->rx, in->ry, &r->raw.rx, &r->raw.ry);
    s2_motion(in, s->rest.have ? s->rest.bias : s->have_factory ? s->factory : NULL, r->accel[k], r->gyro[k]);
    r->motion_valid |= 1 << k;
}

static void publish(Pad *p) {   // under g.lock
    GpReading r = {.connected = 1, .battery_percent = -1};
    uint64_t session = plat_input_session();
    for (int k = 0; k < 2; k++) {
        const Session *s = p->part[k];
        if (!s || !s->report_at) continue;
        int battery = s2_battery_percent(s->report.battery_mv);   // a pair shows the lower one
        if (battery >= 0 && (r.battery_percent < 0 || battery < r.battery_percent)) r.battery_percent = battery;
        if (session) add_part(s, k, &r);   // another program has the focus: nothing held, nothing turning
    }
    gp_samples_publish(&p->samples, &r, session);
}

static Session *session_of(uint64_t address) {   // under g.lock
    for (int i = 0; i < MAX_SESSIONS; i++)
        if (g.s[i].phase != S_FREE && g.s[i].address == address) return &g.s[i];
    return NULL;
}

static void on_value(Session *s, const PlatBleEvent *e) {   // under g.lock
    if (e->characteristic == CH_REPLY && s->want && s2_reply_to(e->data, (size_t)e->n, s->want)) {
        s->reply_n = e->n < (int)sizeof s->reply ? e->n : (int)sizeof s->reply;
        memcpy(s->reply, e->data, (size_t)s->reply_n);
        s->got = 1;
        plat_cond_broadcast(&g.wake);
    }
    if (e->characteristic != CH_INPUT || !s2_report(e->data, (size_t)e->n, &s->report)) return;
    s->report_at = e->at;
    s2_rest(&s->rest, &s->report);
    if (s->pad) publish(s->pad);
}

static void on_advert(const PlatBleEvent *e) {   // under g.lock
    uint16_t product = 0;
    int use = s2_advert(e->data, (size_t)e->n, g.own, &product);
    if (use == S2_IGNORE || g.candidate.use != S2_IGNORE || session_of(e->address)) return;
    for (int i = 0; i < MAX_SESSIONS; i++)
        if (g.failed[i].address == e->address && plat_now_ns() < g.failed[i].until) return;
    g.candidate.address = e->address, g.candidate.product = product, g.candidate.use = use;
    plat_cond_broadcast(&g.wake);
}

static void on_event(const PlatBleEvent *e) {
    plat_mutex_lock(&g.lock);
    Session *s = session_of(e->address);
    if (e->kind == PLAT_BLE_ADVERT) on_advert(e);
    else if (s && e->kind == PLAT_BLE_VALUE) on_value(s, e);
    else if (s) s->gone = 1, plat_cond_broadcast(&g.wake);
    plat_mutex_unlock(&g.lock);
}

// ---- the devices, on "switch2"
static PadDevice *make_device(Pad *p) {
    const Session *a = p->part[0], *b = p->part[1];
    char serial[40], id[PAD_ID_MAX];
    snprintf(serial, sizeof serial, "%s%s%s", a->serial, b ? "-" : "", b ? b->serial : "");
    GpDesc d = {.name = b ? "Joy-Con 2" : product_name(a->product), .vendor = S2_VENDOR, .id = id,
                .product = b ? S2_JOYCON_PAIR : a->product, .sensors = b ? 2 : 1, .player_lights = 1};
    d.type = b ? GP_TYPE_JOYCON_PAIR : a->product == S2_PRO ? GP_TYPE_SWITCH_PRO
           : a->product == S2_JOYCON_L ? GP_TYPE_JOYCON_LEFT : GP_TYPE_JOYCON_RIGHT;
    if (b || a->product != S2_JOYCON_L) memcpy(d.labels, "BAYX", 4);
    pad_map_identity(d.vendor, d.product, serial, NULL, 1, id, sizeof id);
    GpSource src = {.ctx = p, .read = src_read, .lights = src_lights, .hd = src_hd};
    GpFace face = GP_FACE_LABEL;
    pad_map_face(cfg_str("face-buttons"), &face);
    PadDevice *dev = pad_gamepad_new(&d, &src, face);
    pad_gamepad_set_hd(dev, 1);   // its actuators take the game's values
    return dev;
}

static void leave(Pad *p) {   // its device leaves the game; the sessions stay
    npad_device_remove(p->dev);
    plat_mutex_lock(&g.lock);
    Pad **at = &g.pads;
    while (*at != p) at = &(*at)->next;
    *at = p->next;
    for (int k = 0; k < 2; k++)
        if (p->part[k]) p->part[k]->pad = NULL, p->part[k]->phase = S_READY;
    plat_mutex_unlock(&g.lock);
    pad_gamepad_free(p->dev);
    free(p);
}

// A Joy-Con that waits alone in the game's hands, for the other half to join it
static Pad *other_half(const Session *s) {
    uint16_t want = s->product == S2_JOYCON_L ? S2_JOYCON_R : s->product == S2_JOYCON_R ? S2_JOYCON_L : 0;
    for (Pad *p = g.pads; want && p; p = p->next)
        if (!p->part[1] && p->part[0]->product == want) return p;
    return NULL;
}

static void join(Session *s) {
    Pad *p = calloc(1, sizeof *p), *half = other_half(s);
    if (!p) rt_fatal("input: out of memory");
    p->part[0] = s;
    if (half) {
        Session *o = half->part[0];
        leave(half);
        p->part[s->product == S2_JOYCON_L] = o, p->part[s->product != S2_JOYCON_L] = s;
    }
    p->dev = make_device(p);
    plat_mutex_lock(&g.lock);
    for (int k = 0; k < 2; k++)
        if (p->part[k]) p->part[k]->pad = p, p->part[k]->phase = S_PLAYING, p->part[k]->cursor = (S2VibrateCursor){0};
    publish(p);
    p->next = g.pads, g.pads = p;
    plat_mutex_unlock(&g.lock);
    rt_log("input: %s [%s]: over Bluetooth, motion, HD rumble, player lights", p->dev->name, p->dev->id);
    npad_device_add(p->dev, NPAD_JOIN_OWN);
}

static void end_session(Session *s) {
    if (s->pad) {
        rt_log("switch2: %s disconnected", product_name(s->product));
        leave(s->pad);   // a pair's other Joy-Con is S_READY again and joins alone
    }
    g.radio->disconnect(s->address);
    plat_mutex_lock(&g.lock);
    int k = 0;
    for (int i = 1; i < MAX_SESSIONS; i++)
        if (g.failed[i].until < g.failed[k].until) k = i;
    if (!s->report_at) g.failed[k].address = s->address, g.failed[k].until = plat_now_ns() + RETRY_NS;
    s->phase = S_FREE;
    plat_cond_broadcast(&g.wake);
    plat_mutex_unlock(&g.lock);
}

static void arrange(void) {
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < MAX_SESSIONS; i++) {
            plat_mutex_lock(&g.lock);
            Phase phase = g.s[i].phase;
            int gone = g.s[i].gone;
            plat_mutex_unlock(&g.lock);
            if (phase == S_FREE || phase == S_LINKING) continue;
            if (pass == 0 && gone) end_session(&g.s[i]);
            if (pass == 1 && !gone && phase == S_READY) join(&g.s[i]);
        }
}

// ---- vibration and lights, every 15 ms
static S2Haptic stronger(const S2Haptic v[2]) {
    int l = v[1].low_amp > v[0].low_amp, h = v[1].high_amp > v[0].high_amp;
    return (S2Haptic){v[l].low_hz, v[l].low_amp, v[h].high_hz, v[h].high_amp};
}

// The next packet of a controller, under g.lock; 0: nothing to send. A pair's Joy-Cons play a side each, one alone the
// stronger of both, a Pro Controller 2 one side an actuator.
static int next_packet(Session *s, uint64_t now, uint8_t out[S2_VIBRATE_PACKET]) {
    Pad *p = s->pad;
    int side = p->part[1] == s, alone = !p->part[1] && s->product != S2_PRO, on = 0;
    static const PadVibration STILL = {0, 160, 0, 320};
    for (int k = 0; k < 2; k++)
        if (p->value_at[k] && now - p->value_at[k] > RUMBLE_STALE_NS)   // the game stopped sending
            s2_log_add(&p->log, now, k, s2_haptic(&STILL)), p->value_at[k] = 0;
    S2Haptic v[3][2], a[3], b[3];
    s2_log_play(&p->log, &s->cursor, p->part[1] ? 1u << side : 3, now, v);
    for (int i = 0; i < 3; i++) {
        a[i] = alone ? stronger(v[i]) : v[i][side];
        b[i] = s->product == S2_PRO ? v[i][1] : a[i];
        on |= a[i].low_amp || a[i].high_amp || b[i].low_amp || b[i].high_amp;
    }
    if (!on && !s->quiet) return 0;
    s->quiet = on ? QUIET_PACKETS : s->quiet - 1;   // one silent packet may be lost
    s2_vibrate_packet(out, a, b, s->seq++);
    return 1;
}

static int vibrate_channel(const Session *s) {
    return s->product == S2_PRO ? CH_VIBRATE_PRO : s->product == S2_JOYCON_L ? CH_VIBRATE_L : CH_VIBRATE_R;
}

static void tick(uint64_t now) {
    static const uint8_t LIGHTS[9] = {0, 1, 3, 7, 15, 9, 5, 13, 6};   // the console's, by player
    for (int i = 0; i < MAX_SESSIONS; i++) {
        Session *s = &g.s[i];
        uint8_t packet[S2_VIBRATE_PACKET], frame[S2_FRAME + S2_PAYLOAD_MAX];
        plat_mutex_lock(&g.lock);
        int playing = s->phase == S_PLAYING;
        int vibrate = playing && next_packet(s, now, packet), player = playing ? s->pad->player : 0;
        plat_mutex_unlock(&g.lock);
        if (!playing) continue;
        if (vibrate) g.radio->write(s->address, vibrate_channel(s), packet, sizeof packet);
        if (player == s->lit && now < s->lights_at) continue;
        const uint8_t lights[4] = {player >= 0 && player < 9 ? LIGHTS[player] : 0};
        size_t n = s2_command(frame, S2_CMD_LIGHTS, S2_LIGHTS_SET, lights, sizeof lights);
        g.radio->write(s->address, CH_COMMAND, frame, n);
        s->lit = player, s->lights_at = now + LIGHTS_NS;
    }
}

static int stopping(void) {
    plat_mutex_lock(&g.lock);
    int stop = g.stop;
    plat_mutex_unlock(&g.lock);
    return stop;
}

static void events_thread(void *arg) {
    (void)arg;
    char why[200];
    if (!g.radio->open(S2_COMPANY, g.own, why, sizeof why)) {   // here: it may take seconds to answer
        rt_say("switch2: no controllers by Bluetooth: %s", why);
        return;
    }
    rt_log("switch2: looking for controllers; Sync pairs one");
    uint64_t next = plat_now_ns();
    PlatBleEvent e;
    while (!stopping()) {
        uint64_t now = plat_now_ns();
        if (g.radio->next(&e, next > now ? next - now : 0)) on_event(&e);
        arrange();
        if ((now = plat_now_ns()) < next) continue;
        tick(now);
        next = now - next > PACKET_NS ? now + PACKET_NS : next + PACKET_NS;
    }
}

// ---- start and stop
int switch2_start(const S2Radio *r) {
    if (g.radio) return 1;
    g.radio = r;
    g.stop = 0, g.candidate.use = S2_IGNORE;
    g.events = plat_thread_start(events_thread, NULL, 0, "switch2");
    g.link = plat_thread_start(link_thread, NULL, 0, "switch2-link");
    if (g.events && g.link) return 1;
    rt_say("switch2: its threads cannot start: no controllers by Bluetooth");
    switch2_stop();
    return 0;
}

void switch2_stop(void) {
    if (!g.radio) return;
    plat_mutex_lock(&g.lock);
    g.stop = 1;
    plat_cond_broadcast(&g.wake);
    plat_mutex_unlock(&g.lock);
    g.radio->cancel();
    if (g.link) plat_thread_join(g.link);
    if (g.events) plat_thread_join(g.events);
    g.link = g.events = NULL;
    uint8_t still[S2_VIBRATE_PACKET];
    const S2Haptic none[3] = {{0}};
    for (int i = 0; i < MAX_SESSIONS; i++) {
        s2_vibrate_packet(still, none, none, g.s[i].seq);
        if (g.s[i].phase == S_PLAYING) g.radio->write(g.s[i].address, vibrate_channel(&g.s[i]), still, sizeof still);
    }
    for (int i = 0; i < MAX_SESSIONS; i++)
        if (g.s[i].phase != S_FREE) end_session(&g.s[i]);
    g.radio->close();
    g.radio = NULL;
    memset(g.s, 0, sizeof g.s), memset(g.failed, 0, sizeof g.failed);
}

int switch2_listed(int i, char *id, size_t idcap, char *name, size_t namecap) {
    plat_mutex_lock(&g.lock);
    const Pad *p = g.pads;
    for (; p && i > 0; i--) p = p->next;
    if (p && id) snprintf(id, idcap, "%s", p->dev->id);
    if (p && name) snprintf(name, namecap, "%s", p->dev->name);
    plat_mutex_unlock(&g.lock);
    return p != NULL && i == 0;
}

const S2Radio S2_BLUETOOTH = {plat_ble_open, plat_ble_next, plat_ble_connect, plat_ble_listen, plat_ble_write,
                              plat_ble_describe, plat_ble_disconnect, plat_ble_cancel, plat_ble_close};

static void on_setting(void *ctx, const char *key, const char *value) {
    (void)ctx, (void)key;
    if (strcmp(value, "1")) switch2_stop();
    else switch2_start(&S2_BLUETOOTH);
}

void switch2_settings(void) {
    cfg_watch("switch2-bluetooth", on_setting, NULL);
    if (cfg_bool("switch2-bluetooth")) on_setting(NULL, NULL, "1");
}
