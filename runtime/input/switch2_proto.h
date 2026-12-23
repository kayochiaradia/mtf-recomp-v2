// What a Switch 2 controller (Pro Controller 2, Joy-Con 2) says and takes over Bluetooth LE: its advertisement, the
// commands of its first conversation, its input reports, the samples of its vibration. No Bluetooth and no operating
// system here: pad_switch2.c holds the conversation, runtime/platform/plat_ble.h carries it.
// doc: docs/dev/reference/switch2-bluetooth.md
//
// Ported from mkw-recomp's runtime/input/switch2_proto.h @ d44ba714 (MIT, Copyright (c) 2026 Adrià), which has it from
// seedds/mkw-neo's dm/host/switch2_proto.h @ cfa62ddc (MIT, Copyright (c) seedds): the identifiers, the framing, the
// layouts, the calibration, the clock and the vibration's timing. Left out: what this game has no use for (the Joy-Con
// mouse, the gestures that pair and split, one Joy-Con turned sideways here: the game turns it itself).
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "pad_map.h"

enum { S2_COMPANY = 0x0553, S2_VENDOR = 0x057e };
enum { S2_JOYCON_R = 0x2066, S2_JOYCON_L = 0x2067, S2_JOYCON_PAIR = 0x2068, S2_PRO = 0x2069 };   // product ids

// ---- the characteristics of its GATT service
#define S2_UUID_COMMAND "649D4AC9-8EB7-4E6C-AF44-1EA54FE5F005"
#define S2_UUID_REPLY "C765A961-D9D8-4D36-A20A-5315B111836A"
#define S2_UUID_INPUT "AB7DE9BE-89FE-49AD-828F-118F09DF7FD2"
#define S2_UUID_VIBRATE_PRO "CC483F51-9258-427D-A939-630C31F72B05"
#define S2_UUID_VIBRATE_L "289326CB-A471-485D-A8F4-240C14F18241"
#define S2_UUID_VIBRATE_R "FA19B0FB-CD1F-46A7-84A1-BBB09E00C149"
// A descriptor of the input characteristic: 85 00 takes the controller off its idle report rate (x-iso/FlexInput, MIT)
#define S2_UUID_RATE "679D5510-5A24-4DEE-9557-95DF80486ECB"

// ---- its advertisement: Nintendo's manufacturer data, after the company id. In pairing mode (Sync held) it names no
// host; a button press advertises toward the host it was paired with last.
enum { S2_IGNORE, S2_WAKE, S2_PAIR };
// What to do with one: S2_IGNORE for another device, or a controller that calls another host (a console nearby).
int s2_advert(const uint8_t *d, size_t n, const uint8_t host[6], uint16_t *product);

// ---- commands: a frame of 8 bytes, then the payload; the reply starts with the command
enum { S2_CMD_MEMORY = 0x02, S2_CMD_LIGHTS = 0x09, S2_CMD_FEATURE = 0x0c, S2_CMD_PAIR = 0x15 };
enum {
    S2_MEMORY_READ = 0x04, S2_LIGHTS_SET = 0x07, S2_FEATURE_SET = 0x02, S2_FEATURE_ENABLE = 0x04,
    S2_PAIR_HOST = 0x01, S2_PAIR_KEY1 = 0x04, S2_PAIR_KEY2 = 0x02, S2_PAIR_DONE = 0x03,
};
// Buttons, sticks, motion, battery and magnetometer: the console's mask (every bit makes a Joy-Con 2 report ZL and ZR
// that nobody presses)
#define S2_FEATURES 0xa7
enum { S2_FRAME = 8, S2_PAYLOAD_MAX = 32, S2_MEMORY_DATA = 16 };   // the data's offset in a memory read's reply
size_t s2_command(uint8_t out[S2_FRAME + S2_PAYLOAD_MAX], int cmd, int sub, const uint8_t *payload, size_t n);
int s2_reply_to(const uint8_t *d, size_t n, int cmd);
void s2_memory_payload(uint8_t out[8], uint8_t len, uint32_t addr);
// Its memory: the identity (0x40 bytes: serial, vendor, product), each stick's calibration from the factory (9 bytes; a
// Joy-Con's one stick is the first), the gyro's offset at rest (16 bytes), and the player's own calibration, which
// starts with the mark B2 A1. mkw-recomp has the second stick's at 1FC060, SDL at 1FC080: both are tried.
enum {
    S2_AT_IDENTITY = 0x13000, S2_AT_GYRO = 0x13040, S2_AT_STICK1 = 0x130a8, S2_AT_STICK2 = 0x130e8,
    S2_AT_USER_STICK1 = 0x1fc040, S2_AT_USER_STICK2 = 0x1fc060, S2_AT_USER_STICK2_SDL = 0x1fc080,
};
int s2_identity(const uint8_t *d, size_t n, uint16_t *product, char serial[15]);   // 0: not Nintendo's

typedef struct {
    float cx, cy, up_x, up_y, down_x, down_y;   // the centre, the travel above it and below it, in raw counts
} S2Stick;
void s2_stick_default(S2Stick *c);
int s2_stick_parse(const uint8_t *d, size_t n, S2Stick *c);   // 0 and unchanged when blank or not a stick's
int s2_stick_parse_user(const uint8_t *d, size_t n, S2Stick *c);   // the same after its mark
void s2_stick_apply(const S2Stick *c, uint16_t x, uint16_t y, int32_t *ox, int32_t *oy);   // -32767..32767, y up

// ---- the input report
typedef struct {
    uint32_t clock_ms, buttons;
    uint16_t lx, ly, rx, ry;
    int16_t accel[3], gyro[3];
    uint16_t battery_mv;
} S2Report;
int s2_report(const uint8_t *d, size_t n, S2Report *r);   // 0: another packet of that characteristic
enum {   // its buttons
    S2_Y = 1 << 0, S2_X = 1 << 1, S2_B = 1 << 2, S2_A = 1 << 3, S2_SR_R = 1 << 4, S2_SL_R = 1 << 5, S2_R = 1 << 6,
    S2_ZR = 1 << 7, S2_MINUS = 1 << 8, S2_PLUS = 1 << 9, S2_STICK_R = 1 << 10, S2_STICK_L = 1 << 11,
    S2_HOME = 1 << 12, S2_CAPTURE = 1 << 13, S2_DOWN = 1 << 16, S2_UP = 1 << 17, S2_RIGHT = 1 << 18, S2_LEFT = 1 << 19,
    S2_SR_L = 1 << 20, S2_SL_L = 1 << 21, S2_L = 1 << 22, S2_ZL = 1 << 23,
};
void s2_buttons(uint32_t buttons, GpRaw *out);   // added to what out holds (a pair: both Joy-Cons')
int s2_battery_percent(uint16_t mv);             // 15, 50, 100: three bands, as no curve is known; -1 unknown

// ---- motion: raw counts to SDL's sensor terms (GpReading), 1/4096 G and 0.0607 degrees a second a count
typedef struct {   // the gyro's offset at rest, learnt whenever about a second of readings hardly varies
    int n, have;
    int32_t sum[3];
    int16_t lo[6], hi[6];
    float bias[3];
} S2Rest;
void s2_rest(S2Rest *r, const S2Report *in);
int s2_gyro_factory(const uint8_t *d, size_t n, float bias[3]);
void s2_motion(const S2Report *r, const float bias[3], float accel[3], float gyro[3]);

// ---- vibration: each packet has one block per actuator of three 5 ms samples; a sample is two bands, each a 10 bit
// logarithmic frequency and a 10 bit amplitude
typedef struct { uint16_t low_hz, low_amp, high_hz, high_amp; } S2Haptic;   // *_hz: the frequency's code
S2Haptic s2_haptic(const PadVibration *v);
enum { S2_VIBRATE_PACKET = 33 };
void s2_vibrate_packet(uint8_t out[S2_VIBRATE_PACKET], const S2Haptic a[3], const S2Haptic b[3], uint8_t seq);

// The game sets a value about every 5 ms and holds it, so one held for one step is a 5 ms pulse. The values are kept
// with their times; each controller plays them in 5 ms slots, one a slot, so no pulse is lost or made longer. Values
// that pile up wait their turn, at most S2_LATE_SLOTS slots.
#define S2_SLOT_NS 5000000ull
enum { S2_LATE_SLOTS = 5, S2_LOG = 64 };
typedef struct { uint64_t at[S2_LOG]; S2Haptic v[S2_LOG][2]; uint64_t n; } S2VibrateLog;   // both sides, oldest first
typedef struct { uint64_t next, end; S2Haptic now[2]; } S2VibrateCursor;
void s2_log_add(S2VibrateLog *l, uint64_t t, int side, S2Haptic v);
// The next three slots of a controller that plays `sides` (bit 0 left, bit 1 right), the last ending just before now.
void s2_log_play(const S2VibrateLog *l, S2VibrateCursor *c, unsigned sides, uint64_t now, S2Haptic out[3][2]);
