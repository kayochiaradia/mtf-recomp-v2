// The Switch 2 controllers' Bluetooth LE protocol (see switch2_proto.h). doc: docs/dev/reference/switch2-bluetooth.md
//
// Ported from mkw-recomp's runtime/input/switch2_proto.h @ d44ba714 (MIT, Copyright (c) 2026 Adrià), from
// seedds/mkw-neo (MIT, Copyright (c) seedds): THIRD_PARTY_NOTICES.md. The figures marked measured are mkw-neo's.
#include "switch2_proto.h"

#include <math.h>
#include <string.h>

static uint16_t u16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static int16_t s16(const uint8_t *p) { return (int16_t)u16(p); }
static uint32_t u24(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16; }
static uint32_t u32(const uint8_t *p) { return u24(p) | (uint32_t)p[3] << 24; }

int s2_advert(const uint8_t *d, size_t n, const uint8_t host[6], uint16_t *product) {
    static const uint8_t NOBODY[6];
    if (n < 16 || u16(d + 3) != S2_VENDOR) return S2_IGNORE;
    *product = u16(d + 5);
    if (*product != S2_PRO && *product != S2_JOYCON_L && *product != S2_JOYCON_R) return S2_IGNORE;
    if (!memcmp(d + 10, NOBODY, 6)) return S2_PAIR;
    return memcmp(d + 10, host, 6) ? S2_IGNORE : S2_WAKE;
}

// ---- commands
size_t s2_command(uint8_t out[S2_FRAME + S2_PAYLOAD_MAX], int cmd, int sub, const uint8_t *payload, size_t n) {
    if (n > S2_PAYLOAD_MAX) return 0;
    const uint8_t head[S2_FRAME] = {(uint8_t)cmd, 0x91, 0x01, (uint8_t)sub, 0, (uint8_t)n, 0, 0};   // 1: by Bluetooth
    memcpy(out, head, S2_FRAME);
    if (n) memcpy(out + S2_FRAME, payload, n);
    return S2_FRAME + n;
}
int s2_reply_to(const uint8_t *d, size_t n, int cmd) {
    return n >= S2_FRAME && d[0] == cmd && (d[1] == 1 || d[1] == 2);   // done, or a status
}
void s2_memory_payload(uint8_t out[8], uint8_t len, uint32_t addr) {
    const uint8_t p[8] = {len, 0x7e, 0, 0, (uint8_t)addr, (uint8_t)(addr >> 8), (uint8_t)(addr >> 16),
                          (uint8_t)(addr >> 24)};
    memcpy(out, p, 8);
}

int s2_identity(const uint8_t *d, size_t n, uint16_t *product, char serial[15]) {
    if (n < 22 || u16(d + 18) != S2_VENDOR) return 0;
    *product = u16(d + 20);
    for (int i = 0; i < 14; i++) serial[i] = d[2 + i] > 0x20 && d[2 + i] < 0x7f ? (char)d[2 + i] : '_';
    serial[14] = 0;
    return 1;
}

// ---- sticks
#define DEAD 40.0f   // raw counts around the centre; the player's dead zone comes after (pad_map.c)
void s2_stick_default(S2Stick *c) { *c = (S2Stick){2048, 2048, 1200, 1200, 1200, 1200}; }
int s2_stick_parse(const uint8_t *d, size_t n, S2Stick *c) {
    if (n < 9 || u24(d) == 0xffffff) return 0;
    uint32_t mid = u24(d), up = u24(d + 3), down = u24(d + 6);   // two 12 bit values each: x, then y
    S2Stick s = {(float)(mid & 0xfff), (float)(mid >> 12), (float)(up & 0xfff), (float)(up >> 12),
                 (float)(down & 0xfff), (float)(down >> 12)};
    if (s.up_x <= 100 || s.up_y <= 100 || s.down_x <= 100 || s.down_y <= 100) return 0;
    *c = s;
    return 1;
}
int s2_stick_parse_user(const uint8_t *d, size_t n, S2Stick *c) {
    return n >= 11 && d[0] == 0xb2 && d[1] == 0xa1 && s2_stick_parse(d + 2, n - 2, c);
}
static int32_t axis(float v, float up, float down) {
    float t = v > DEAD ? v / up : v < -DEAD ? v / down : 0;
    return (int32_t)lrintf(fmaxf(-1, fminf(1, t)) * 32767);
}
void s2_stick_apply(const S2Stick *c, uint16_t x, uint16_t y, int32_t *ox, int32_t *oy) {
    *ox = axis((float)x - c->cx, c->up_x, c->down_x);
    *oy = axis((float)y - c->cy, c->up_y, c->down_y);
}

// ---- the report: 63 bytes (longer packets of the same characteristic are sound)
int s2_report(const uint8_t *d, size_t n, S2Report *r) {
    if (n < 0x3c || n > 0x50) return 0;
    uint32_t l = u24(d + 10), rr = u24(d + 13);
    *r = (S2Report){.clock_ms = u32(d), .buttons = u32(d + 4), .lx = l & 0xfff, .ly = (uint16_t)(l >> 12),
                    .rx = rr & 0xfff, .ry = (uint16_t)(rr >> 12), .battery_mv = u16(d + 0x1f)};
    for (int i = 0; i < 3; i++) r->accel[i] = s16(d + 0x30 + 2 * i), r->gyro[i] = s16(d + 0x36 + 2 * i);
    return 1;
}

void s2_buttons(uint32_t b, GpRaw *out) {
    static const struct { uint32_t from; GpButton to; } MAP[] = {
        {S2_B, GP_SOUTH}, {S2_A, GP_EAST}, {S2_Y, GP_WEST}, {S2_X, GP_NORTH}, {S2_MINUS, GP_BACK}, {S2_HOME, GP_GUIDE},
        {S2_PLUS, GP_START}, {S2_STICK_L, GP_LSTICK}, {S2_STICK_R, GP_RSTICK}, {S2_L, GP_LSHOULDER},
        {S2_R, GP_RSHOULDER}, {S2_UP, GP_DPAD_UP}, {S2_DOWN, GP_DPAD_DOWN}, {S2_LEFT, GP_DPAD_LEFT},
        {S2_RIGHT, GP_DPAD_RIGHT}, {S2_CAPTURE, GP_MISC1}, {S2_SL_L, GP_LEFT_PADDLE1}, {S2_SR_L, GP_LEFT_PADDLE2},
        {S2_SR_R, GP_RIGHT_PADDLE1}, {S2_SL_R, GP_RIGHT_PADDLE2},
    };
    for (size_t i = 0; i < sizeof MAP / sizeof *MAP; i++)
        if (b & MAP[i].from) out->buttons |= 1u << MAP[i].to;
    if (b & S2_ZL) out->lt = 32767;
    if (b & S2_ZR) out->rt = 32767;
}

int s2_battery_percent(uint16_t mv) {   // the bands' edges are unmeasured (mkw-recomp's)
    if (mv < 2500 || mv > 5000) return -1;
    return mv > 3250 ? 100 : mv > 3125 ? 50 : 15;
}

// ---- motion
void s2_rest(S2Rest *r, const S2Report *in) {
    enum { SECOND = 33, GYRO_STILL = 100, ACCEL_STILL = 300, SLOW_TURN = 60 };   // counts; 60 is 3.6 degrees a second
    for (int i = 0; i < 6; i++) {
        int16_t v = i < 3 ? in->gyro[i] : in->accel[i - 3];
        if (!r->n || v < r->lo[i]) r->lo[i] = v;
        if (!r->n || v > r->hi[i]) r->hi[i] = v;
        if (i < 3) r->sum[i] = (r->n ? r->sum[i] : 0) + v;
    }
    r->n++;
    for (int i = 0; i < 6; i++)
        if (r->hi[i] - r->lo[i] > (i < 3 ? GYRO_STILL : ACCEL_STILL)) r->n = 0;   // moving: the second starts again
    if (r->n < SECOND) return;
    r->n = 0;
    float mean[3];
    for (int i = 0; i < 3; i++)
        if (fabsf(mean[i] = (float)r->sum[i] / SECOND) > SLOW_TURN) return;
    for (int i = 0; i < 3; i++) r->bias[i] = r->have ? (r->bias[i] + mean[i]) / 2 : mean[i];
    r->have = 1;
}

// Four floats: a temperature, then the offset in rad/s at the block's own 0.070 degrees a second a count. Only a right
// Joy-Con 2's agrees with its offset at rest (measured): the caller asks for no other's.
int s2_gyro_factory(const uint8_t *d, size_t n, float bias[3]) {
    float v[4], out[3];
    if (n < sizeof v) return 0;
    memcpy(v, d, sizeof v);
    for (int i = 0; i < 3; i++) {
        float dps = v[i + 1] * 57.29578f;
        if (!isfinite(v[i + 1]) || fabsf(dps) > 5) return 0;
        out[i] = dps / 0.070f;
    }
    memcpy(bias, out, sizeof out);
    return 1;
}

// The controller's own axes are x right, y to the top edge, z out of the face, upright: measured on Joy-Con 2, and what
// SDL's USB driver uses for the Pro Controller 2 too (SDL_hidapi_switch2.c), with the same scales. SDL's: y up, z to
// the player.
void s2_motion(const S2Report *r, const float bias[3], float accel[3], float gyro[3]) {
    const float A = 9.80665f / 4096, W = 0.0607f * 3.14159265f / 180;
    float w[3];
    for (int i = 0; i < 3; i++) w[i] = ((float)r->gyro[i] - (bias ? bias[i] : 0)) * W;
    accel[0] = r->accel[0] * A, accel[1] = r->accel[2] * A, accel[2] = -r->accel[1] * A;
    gyro[0] = w[0], gyro[1] = w[2], gyro[2] = -w[1];
}

// ---- vibration: the codes the console's own encoder gives (mkw-neo checked them on 200,000 values): truncated, then
// the nearer of it and the next
static float code_hz(int code) { return 110 * exp2f(((float)code - 333) / 96); }   // 96 steps an octave, 110 Hz at 333
static uint16_t hz_code(float hz) {
    hz = hz >= 9.935f ? fminf(hz, 16034) : 9.935f;   // NaN too
    int c = (int)(96 * log2f(hz) - 318.0105285644531f);
    if (c < 0) c = 0;
    if (c >= 1023) return 1023;
    return (uint16_t)(c + (fabsf(code_hz(c + 1) - hz) < fabsf(code_hz(c) - hz)));
}
static uint16_t amp_code(float a) {
    int c = (int)(a * 1023);
    return (uint16_t)(c >= 1023 ? 1023 : c + (fabsf((float)(c + 1) / 1023 - a) < fabsf((float)c / 1023 - a)));
}
static float unit(float a) { return a > 0 ? fminf(a, 1) : 0; }   // NaN: 0

S2Haptic s2_haptic(const PadVibration *v) {
    float lo = unit(v->amp_low), hi = unit(v->amp_high), sum = lo + hi;
    float k = sum > 1 ? 0.98f / sum : 0.98f;   // the console's limit on a sample's strength
    return (S2Haptic){hz_code(v->freq_low), amp_code(lo * k), hz_code(v->freq_high), amp_code(hi * k)};
}

void s2_vibrate_packet(uint8_t out[S2_VIBRATE_PACKET], const S2Haptic a[3], const S2Haptic b[3], uint8_t seq) {
    uint8_t *p = out;
    *p++ = 0;
    for (int block = 0; block < 2; block++) {
        *p++ = (uint8_t)(0x40 | 3 << 4 | (seq & 15));
        for (int i = 0; i < 3; i++) {
            const S2Haptic *h = block ? &b[i] : &a[i];
            uint64_t x = (uint64_t)h->low_hz | (uint64_t)h->low_amp << 10 | (uint64_t)h->high_hz << 20 |
                         (uint64_t)h->high_amp << 30;
            for (int k = 0; k < 5; k++) *p++ = (uint8_t)(x >> (8 * k));
        }
    }
}

// Two sides set within 1 ms are one value: the game sets both in one call, and two entries would take two slots. An
// entry that new was not played yet (s2_log_play stays a slot behind).
void s2_log_add(S2VibrateLog *l, uint64_t t, int side, S2Haptic v) {
    uint64_t last = (l->n - 1) % S2_LOG, at = l->n && t - l->at[last] < 1000000 ? last : l->n % S2_LOG;
    if (!l->n) memset(l->v[at], 0, sizeof l->v[at]);
    else if (at != last) memcpy(l->v[at], l->v[last], sizeof l->v[at]);
    if (at != last || !l->n) l->at[at] = t, l->n++;
    l->v[at][side] = v;
}

static void play_slot(const S2VibrateLog *l, S2VibrateCursor *c, unsigned sides) {
    uint64_t end = c->end += S2_SLOT_NS;
    if (l->n - c->next > S2_LOG) c->next = l->n - S2_LOG;   // overwritten: from the oldest kept
    for (; c->next < l->n; c->next++) {
        uint64_t i = c->next % S2_LOG;
        if (l->at[i] >= end) return;
        // the one after it is late too: this one is passed over
        if (c->next + 1 < l->n && l->at[(c->next + 1) % S2_LOG] + S2_LATE_SLOTS * S2_SLOT_NS < end) continue;
        int changed = 0;
        for (int k = 0; k < 2; k++) changed |= (sides >> k & 1) && memcmp(&l->v[i][k], &c->now[k], sizeof c->now[k]);
        if (!changed) continue;   // nothing this controller plays: no slot
        memcpy(c->now, l->v[i], sizeof c->now);
        c->next++;
        return;
    }
}

void s2_log_play(const S2VibrateLog *l, S2VibrateCursor *c, unsigned sides, uint64_t now, S2Haptic out[3][2]) {
    const uint64_t PACKET = 3 * S2_SLOT_NS;
    uint64_t start = now > PACKET + S2_SLOT_NS ? now - PACKET - S2_SLOT_NS : 0;
    if (c->end + PACKET < start || c->end > start + PACKET) c->end = start;   // the first packet, or a late round
    for (int i = 0; i < 3; i++) {
        play_slot(l, c, sides);
        memcpy(out[i], c->now, sizeof c->now);
    }
}
