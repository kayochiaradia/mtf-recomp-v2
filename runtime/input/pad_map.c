// How the computer's controls become a Switch controller's: the tables. doc: docs/user/controllers.md
#include "pad_map.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

// ---- names
static const char *const TARGET_NAMES[MAP_TARGETS] = {
    "A", "B", "X", "Y", "LS", "RS", "L", "R", "ZL", "ZR", "PLUS", "MINUS", "LEFT", "UP", "RIGHT", "DOWN",
    "LS_UP", "LS_DOWN", "LS_LEFT", "LS_RIGHT", "RS_UP", "RS_DOWN", "RS_LEFT", "RS_RIGHT",
};
static const char *const KEY_NAMES[PLAT_KEY_COUNT] = {
    "NONE", "A", "B", "C", "D", "E", "F", "G", "H", "I", "J", "K", "L", "M", "N", "O", "P", "Q", "R", "S", "T", "U",
    "V", "W", "X", "Y", "Z", "0", "1", "2", "3", "4", "5", "6", "7", "8", "9", "SPACE", "ENTER", "ESCAPE", "TAB",
    "BACKSPACE", "LSHIFT", "RSHIFT", "LCTRL", "RCTRL", "LALT", "RALT", "UP", "DOWN", "LEFT", "RIGHT", "F1", "F2", "F3",
    "F4", "F5", "F6", "F7", "F8", "F9", "F10", "F11", "F12",
};
_Static_assert(PLAT_KEY_F12 + 1 == PLAT_KEY_COUNT && PLAT_KEY_COUNT == 64, "KEY_NAMES follows PlatKey");

const char *pad_map_target_name(int t) { return t >= 0 && t < MAP_TARGETS ? TARGET_NAMES[t] : "?"; }
const char *pad_map_key_name(PlatKey k) { return (int)k >= 0 && k < PLAT_KEY_COUNT ? KEY_NAMES[k] : "?"; }

static int target_of(const char *s, size_t n) {
    for (int t = 0; t < MAP_TARGETS; t++)
        if (strlen(TARGET_NAMES[t]) == n && !strncmp(TARGET_NAMES[t], s, n)) return t;
    return -1;
}
static PlatKey key_of(const char *s, size_t n) {
    for (int k = 1; k < PLAT_KEY_COUNT; k++)
        if (strlen(KEY_NAMES[k]) == n && !strncmp(KEY_NAMES[k], s, n)) return (PlatKey)k;
    return PLAT_KEY_NONE;
}

PlatKey pad_map_key_named(const char *name) { return key_of(name, strlen(name)); }

// ---- the keyboard's default keys (docs/user/controllers.md#the-keyboard). The left hand moves (W A S D, the left
// stick) with the shoulders beside it (Q L, E ZL); the right hand has the face buttons where the Switch has them
// (I X on top, J Y left, K B bottom, L A right) with O R and U ZR beside them; the arrows are the d-pad, T F G H the
// right stick; ENTER and BACKSPACE are A and B too for the menus, ESCAPE is + (the pause menu), TAB is -.
static const char *const KEYBOARD_DEFAULT[MAP_TARGETS] = {
    [0] = "L/ENTER", [1] = "K/BACKSPACE", [2] = "I", [3] = "J", [4] = "C", [5] = "M", [6] = "Q", [7] = "O",
    [8] = "E", [9] = "U", [10] = "ESCAPE", [11] = "TAB", [12] = "LEFT", [13] = "UP", [14] = "RIGHT", [15] = "DOWN",
    [MAP_LS_UP] = "W", [MAP_LS_DOWN] = "S", [MAP_LS_LEFT] = "A", [MAP_LS_RIGHT] = "D",
    [MAP_RS_UP] = "T", [MAP_RS_DOWN] = "G", [MAP_RS_LEFT] = "F", [MAP_RS_RIGHT] = "H",
};

// "K1/K2" into a target's slots; 0 when a key is no key name
static int set_keys(KeyMap *m, int t, const char *s, size_t n) {
    memset(m->keys[t], 0, sizeof m->keys[t]);
    if (n == 4 && !strncmp(s, "none", 4)) return 1;
    int slot = 0;
    for (size_t at = 0; at < n;) {
        size_t len = 0;
        while (at + len < n && s[at + len] != '/') len++;
        PlatKey k = key_of(s + at, len);
        if (!k || slot == MAP_KEYS_PER_TARGET) return 0;
        m->keys[t][slot++] = k;
        at += len + 1;
    }
    return slot > 0;
}

int pad_map_keyboard(const char *spec, KeyMap *out, char *why, size_t cap) {
    KeyMap m;
    for (int t = 0; t < MAP_TARGETS; t++)
        if (!set_keys(&m, t, KEYBOARD_DEFAULT[t], strlen(KEYBOARD_DEFAULT[t]))) {
            snprintf(why, cap, "the default keys of %s do not parse", TARGET_NAMES[t]);
            return 0;
        }
    *out = m;
    if (!spec || !*spec || !strcmp(spec, "default")) return 1;
    for (const char *p = spec; *p;) {
        const char *end = strchr(p, ','), *eq = strchr(p, '=');
        size_t n = end ? (size_t)(end - p) : strlen(p);
        int t = eq && eq < p + n ? target_of(p, (size_t)(eq - p)) : -1;
        if (t < 0 || !set_keys(&m, t, eq + 1, (size_t)(p + n - eq - 1))) {
            snprintf(why, cap, "`%.*s` is not <target>=<key>[/<key>...] with a target and keys of "
                               "docs/user/controllers.md#the-keyboard", (int)n, p);
            return 0;
        }
        p += n + (end ? 1 : 0);
    }
    *out = m;
    return 1;
}

static int any_down(const KeyMap *m, int t, const uint8_t down[PLAT_KEY_COUNT]) {
    for (int s = 0; s < MAP_KEYS_PER_TARGET; s++)
        if (m->keys[t][s] && down[m->keys[t][s]]) return 1;
    return 0;
}

void pad_map_keys_sample(const KeyMap *m, const uint8_t down[PLAT_KEY_COUNT], PadState *out) {
    *out = (PadState){.connected = 1, .battery = PAD_BATTERY_UNKNOWN};
    for (int t = 0; t < 16; t++)
        if (any_down(m, t, down)) out->buttons |= 1ull << t;
    out->ly = (any_down(m, MAP_LS_UP, down) - any_down(m, MAP_LS_DOWN, down)) * PAD_STICK_MAX;
    out->lx = (any_down(m, MAP_LS_RIGHT, down) - any_down(m, MAP_LS_LEFT, down)) * PAD_STICK_MAX;
    out->ry = (any_down(m, MAP_RS_UP, down) - any_down(m, MAP_RS_DOWN, down)) * PAD_STICK_MAX;
    out->rx = (any_down(m, MAP_RS_RIGHT, down) - any_down(m, MAP_RS_LEFT, down)) * PAD_STICK_MAX;
}

// ---- the controller table (docs/user/controllers.md#controller-families). Rows with ids come before the rows of
// their type, so a Switch 2 controller is named before the Switch 1 row of the same type takes it. A Nintendo
// controller is what it is; every other gamepad is a Pro Controller to the game: the console's whole controller with
// two sticks, four face buttons, two shoulders and two triggers on each side, + and -, and the style this game
// supports first (FullKey, in the style set 0x1f it asks for). The colours are the console's grey Joy-Cons and black
// Pro Controller (an assumption: the library reports no colour, and no controller's own colours were read;
// input.md#known-problems).
#define PRO_COLORS {0xFF323232u, 0xFFE6E6E6u}
#define JOY_COLORS {0xFF828282u, 0xFF0F0F0Fu, 0xFF828282u, 0xFF0F0F0Fu}
static const GpFamily FAMILIES[] = {
    {"Switch 2 Pro Controller", GP_TYPE_SWITCH_PRO, 0x057e, 0x2069, PAD_KIND_FULL, HD_SWITCH, PRO_COLORS},
    {"Joy-Con 2 (L)", GP_TYPE_JOYCON_LEFT, 0x057e, 0x2067, PAD_KIND_JOY_LEFT, 0, JOY_COLORS},
    {"Joy-Con 2 (R)", GP_TYPE_JOYCON_RIGHT, 0x057e, 0x2066, PAD_KIND_JOY_RIGHT, 0, JOY_COLORS},
    {"Joy-Con 2 pair", GP_TYPE_JOYCON_PAIR, 0x057e, 0x2068, PAD_KIND_JOY_PAIR, 0, JOY_COLORS},
    {"Switch Pro Controller", GP_TYPE_SWITCH_PRO, 0, 0, PAD_KIND_FULL, HD_SWITCH, PRO_COLORS},
    {"Joy-Con (L)", GP_TYPE_JOYCON_LEFT, 0, 0, PAD_KIND_JOY_LEFT, 0, JOY_COLORS},
    {"Joy-Con (R)", GP_TYPE_JOYCON_RIGHT, 0, 0, PAD_KIND_JOY_RIGHT, 0, JOY_COLORS},
    {"Joy-Con pair", GP_TYPE_JOYCON_PAIR, 0, 0, PAD_KIND_JOY_PAIR, 0, JOY_COLORS},
    {"DualSense", GP_TYPE_PS5, 0, 0, PAD_KIND_FULL, HD_DUALSENSE, PRO_COLORS},
    {"DualShock 4", GP_TYPE_PS4, 0, 0, PAD_KIND_FULL, 0, PRO_COLORS},
    {"DualShock 3", GP_TYPE_PS3, 0, 0, PAD_KIND_FULL, 0, PRO_COLORS},
    {"Xbox One / Series", GP_TYPE_XBOXONE, 0, 0, PAD_KIND_FULL, HD_XBOX, PRO_COLORS},
    {"Xbox 360", GP_TYPE_XBOX360, 0, 0, PAD_KIND_FULL, 0, PRO_COLORS},
    {"Steam Deck / Steam Controller", GP_TYPE_STEAM, 0, 0, PAD_KIND_FULL, 0, PRO_COLORS},
    {"Generic gamepad", GP_TYPE_UNKNOWN, 0, 0, PAD_KIND_FULL, 0, PRO_COLORS},
};
#define NFAMILIES ((int)(sizeof FAMILIES / sizeof *FAMILIES))

const GpFamily *pad_map_family_of(const GpDesc *d) {
    for (int i = 0; i < NFAMILIES; i++) {
        const GpFamily *f = &FAMILIES[i];
        if ((f->type == GP_TYPE_UNKNOWN || f->type == d->type) && (!f->vendor || f->vendor == d->vendor) &&
            (!f->product || f->product == d->product))
            return f;
    }
    return &FAMILIES[NFAMILIES - 1];
}

// The controllers of a row the bridge takes, by id, as its rh_attach tests them (RenHDrum 0.9.1): SDL also types other
// makers' pads as Switch Pro or PS5. An Xbox pad is taken by its type alone.
static const struct { unsigned family; uint16_t vendor, product; } HD_IDS[] = {
    {HD_SWITCH, 0x057e, 0x2009}, {HD_SWITCH, 0x057e, 0x2069},
    {HD_DUALSENSE, 0x054c, 0x0ce6}, {HD_DUALSENSE, 0x054c, 0x0df2},
};
unsigned pad_map_hd_engine(const GpDesc *d) {
    unsigned family = d->stand_in ? 0 : pad_map_family_of(d)->hd_rumble;
    if (!(family & (HD_SWITCH | HD_DUALSENSE))) return family;
    for (size_t i = 0; i < sizeof HD_IDS / sizeof *HD_IDS; i++)
        if (HD_IDS[i].family == family && HD_IDS[i].vendor == d->vendor && HD_IDS[i].product == d->product)
            return family;
    return 0;
}

int pad_map_families(void) { return NFAMILIES; }
unsigned pad_map_hd_families(void) {
    unsigned all = 0;
    for (int i = 0; i < NFAMILIES; i++) all |= FAMILIES[i].hd_rumble;
    return all;
}
const GpFamily *pad_map_family_at(int i) { return i >= 0 && i < NFAMILIES ? &FAMILIES[i] : NULL; }

// By position: the button where the Switch's is. HOME (GUIDE), Capture (MISC1) and the touchpad's click belong to the
// system, not the game; paddles are a Joy-Con's rail buttons only (another controller's paddles are not the console's
// buttons).
static const uint64_t BY_POSITION[GP_BUTTONS] = {
    [GP_SOUTH] = PAD_B, [GP_EAST] = PAD_A, [GP_WEST] = PAD_Y, [GP_NORTH] = PAD_X, [GP_BACK] = PAD_MINUS,
    [GP_START] = PAD_PLUS, [GP_LSTICK] = PAD_STICK_L, [GP_RSTICK] = PAD_STICK_R, [GP_LSHOULDER] = PAD_L,
    [GP_RSHOULDER] = PAD_R, [GP_DPAD_UP] = PAD_UP, [GP_DPAD_DOWN] = PAD_DOWN, [GP_DPAD_LEFT] = PAD_LEFT,
    [GP_DPAD_RIGHT] = PAD_RIGHT,
};
static const uint64_t RAILS[GP_BUTTONS] = {
    [GP_LEFT_PADDLE1] = PAD_LEFT_SL, [GP_LEFT_PADDLE2] = PAD_LEFT_SR, [GP_RIGHT_PADDLE1] = PAD_RIGHT_SR,
    [GP_RIGHT_PADDLE2] = PAD_RIGHT_SL,
};
static uint64_t letter(char c) {
    return c == 'A' ? PAD_A : c == 'B' ? PAD_B : c == 'X' ? PAD_X : c == 'Y' ? PAD_Y : 0;
}

int pad_map_face(const char *option, GpFace *out) {
    if (!strcmp(option, "position")) return *out = GP_FACE_POSITION, 1;
    if (!strcmp(option, "label")) return *out = GP_FACE_LABEL, 1;
    return 0;
}

// Xbox sticks do not come back to the centre as a Nintendo stick does: Microsoft's own values for them
// (XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE, _RIGHT_). The choice by family follows mkw-recomp's input.c (MIT).
#define DEAD_ZONE 0.10
#define XBOX_LEFT (7849 / 32767.0)
#define XBOX_RIGHT (8689 / 32767.0)
static int g_dead_percent = -1;   // atomic; -1: by the gamepad's family

void pad_map_set_dead_zone(int percent) { __atomic_store_n(&g_dead_percent, percent, __ATOMIC_RELAXED); }

double pad_map_dead_zone(const GpDesc *d, int right) {
    int percent = __atomic_load_n(&g_dead_percent, __ATOMIC_RELAXED);
    if (percent >= 0) return (percent > 50 ? 50 : percent) / 100.0;
    // a stand-in's sticks already went through its program's own dead zone
    int xbox = (d->type == GP_TYPE_XBOX360 || d->type == GP_TYPE_XBOXONE) && !d->stand_in;
    return !xbox ? DEAD_ZONE : right ? XBOX_RIGHT : XBOX_LEFT;
}


static void stick(double dead, int32_t x, int32_t y, int32_t *ox, int32_t *oy) {
    double fx = x / 32767.0, fy = y / 32767.0, r = sqrt(fx * fx + fy * fy);
    if (r <= dead) {
        *ox = *oy = 0;
        return;
    }
    double scale = (r > 1 ? 1 : (r - dead) / (1 - dead)) / r;
    *ox = (int32_t)lround(fx * scale * PAD_STICK_MAX), *oy = (int32_t)lround(fy * scale * PAD_STICK_MAX);
}

void pad_map_gamepad(const GpDesc *d, PadKind kind, GpFace face, const GpRaw *raw, PadState *out) {
    *out = (PadState){.connected = 1, .battery = PAD_BATTERY_UNKNOWN};
    for (int b = 0; b < GP_BUTTONS; b++) {
        if (!(raw->buttons >> b & 1)) continue;
        uint64_t by_letter = b <= GP_NORTH && face == GP_FACE_LABEL ? letter(d->labels[b]) : 0;
        out->buttons |= by_letter ? by_letter : BY_POSITION[b];
        if (kind != PAD_KIND_FULL) out->buttons |= RAILS[b];
    }
    if (raw->lt > GP_TRIGGER_PRESS) out->buttons |= PAD_ZL;
    if (raw->rt > GP_TRIGGER_PRESS) out->buttons |= PAD_ZR;
    stick(pad_map_dead_zone(d, 0), raw->lx, raw->ly, &out->lx, &out->ly);
    stick(pad_map_dead_zone(d, 1), raw->rx, raw->ry, &out->rx, &out->ry);
}

int pad_map_fallback(const char *guid, const char *name, int buttons, int axes, int hats, char *out, size_t cap) {
    static const char *const BUTTONS[] = {"y", "b", "a", "x", "leftshoulder", "rightshoulder", "lefttrigger",
                                          "righttrigger", "back", "start", "leftstick", "rightstick"};
    static const char *const AXES[] = {"leftx", "lefty", "rightx", "righty"};
    if (buttons < 4 || axes < 2) return 0;
    size_t n = (size_t)snprintf(out, cap, "%s,", guid);
    for (const char *c = name; *c && n + 1 < cap; c++)   // a comma would end the name early
        out[n++] = *c == ',' ? ' ' : *c;
    out[n < cap ? n : cap - 1] = 0;
    for (int b = 0; b < buttons && b < (int)(sizeof BUTTONS / sizeof *BUTTONS); b++)
        n += (size_t)snprintf(out + n, n < cap ? cap - n : 0, ",%s:b%d", BUTTONS[b], b);
    for (int a = 0; a < axes && a < 4; a++) n += (size_t)snprintf(out + n, n < cap ? cap - n : 0, ",%s:a%d", AXES[a], a);
    if (hats > 0) n += (size_t)snprintf(out + n, n < cap ? cap - n : 0, ",dpup:h0.1,dpright:h0.2,dpdown:h0.4,dpleft:h0.8");
    return n < cap;
}

// ---- a controller's identity (docs/dev/reference/input.md#controller-identity)
// A Windows device interface path ("\\?\HID#VID_054C&PID_0CE6...#{...}") carries the device's instance id, which the
// system keeps for the device: from its USB serial number, its Bluetooth address, or else its hub and port. Other
// paths SDL gives (XInput's "XInput#<slot>", Linux's /dev/input/eventN and /dev/hidrawN) are numbered as devices come.
int pad_map_path_stable(const char *path) { return path && !strncmp(path, "\\\\?\\", 4) && path[4]; }

static int id_char(char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-' || c == '_' ||
           c == '.';
}

int pad_map_identity(uint16_t vendor, uint16_t product, const char *serial, const char *path, int rank, char *out,
                     size_t cap) {
    int n;
    if (serial && serial[0]) {
        char s[40];
        size_t k = 0;
        for (; serial[k] && k < sizeof s - 1; k++) s[k] = id_char(serial[k]) ? serial[k] : '_';
        s[k] = 0;
        n = snprintf(out, cap, "%04x:%04x:s=%s", vendor, product, s);
    } else if (pad_map_path_stable(path)) {
        uint32_t h = 2166136261u;   // FNV-1a, 32 bits
        for (const char *c = path; *c; c++) h = (h ^ (uint8_t)*c) * 16777619u;
        n = snprintf(out, cap, "%04x:%04x:p=%08x", vendor, product, h);
    } else {
        n = snprintf(out, cap, "%04x:%04x:n=%d", vendor, product, rank < 1 ? 1 : rank);
    }
    return n > 0 && (size_t)n < cap;
}

static int hex4(const char *s) {
    for (int i = 0; i < 4; i++)
        if (!((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f'))) return 0;
    return 1;
}

int pad_map_choice_valid(const char *v) {
    if (!strcmp(v, "auto") || !strcmp(v, "none") || !strcmp(v, "keyboard")) return 1;
    if (!strncmp(v, "script", 6)) {
        const char *d = v + 6;
        if (*d < '1' || *d > '9') return 0;
        while (*d >= '0' && *d <= '9') d++;
        return !*d;
    }
    size_t n = strlen(v);
    if (n < 13 || n >= PAD_ID_MAX || !hex4(v) || v[4] != ':' || !hex4(v + 5) || v[9] != ':' || v[11] != '=') return 0;
    if (v[10] != 's' && v[10] != 'p' && v[10] != 'n') return 0;
    for (const char *c = v + 12; *c; c++)
        if (!id_char(*c)) return 0;
    return 1;
}

int pad_map_battery(int percent) {
    if (percent < 0) return PAD_BATTERY_UNKNOWN;
    int level = (percent + 12) / 25;   // 0..12 % empty, 13..37 % a quarter ... 88..100 % full
    return level > 4 ? 4 : level;
}

// SDL's frame (x right, y up, z toward the player) to the console's (x right, y away from the player, z up): a
// rotation, x = x, y = -z, z = y. The console's accelerometer reads gravity itself (face up: z = -1 G) where SDL's
// reads the reaction to it (face up: y = +9.81), hence the sign.
void pad_map_motion(const float a[3], const float g[3], PadMotion *out) {
    const float G = 9.80665f, REV = (float)(2 * M_PI);
    out->accel[0] = -a[0] / G, out->accel[1] = a[2] / G, out->accel[2] = -a[1] / G;
    out->gyro[0] = g[0] / REV, out->gyro[1] = -g[2] / REV, out->gyro[2] = g[1] / REV;
}
