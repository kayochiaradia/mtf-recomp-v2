// How the computer's controls become a Switch controller's: the keyboard's keys and a gamepad's buttons, sticks,
// triggers and sensors, from one declarative table each, and the controller table (one row per family of gamepads).
// Nothing here knows SDL or a window system: the adapters (pad_keyboard.c, pad_gamepad.c, pad_sdl.c) hand in what
// they read in these terms. doc: docs/user/controllers.md
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "pad.h"
#include "platform/platform.h"

// ---- targets: what a key can drive. 0..15 are the PAD_* bits; then the two sticks' four directions.
enum {
    MAP_LS_UP = 16, MAP_LS_DOWN, MAP_LS_LEFT, MAP_LS_RIGHT, MAP_RS_UP, MAP_RS_DOWN, MAP_RS_LEFT, MAP_RS_RIGHT,
    MAP_TARGETS
};
#define MAP_KEYS_PER_TARGET 3
const char *pad_map_target_name(int target);   // "A", "ZL", "LS_UP"... (the names of the keyboard-map option)
const char *pad_map_key_name(PlatKey k);       // "W", "ENTER", "UP"...
PlatKey pad_map_key_named(const char *name);   // the key of such a name; PLAT_KEY_NONE for none

// ---- the keyboard
typedef struct {
    PlatKey keys[MAP_TARGETS][MAP_KEYS_PER_TARGET];   // PLAT_KEY_NONE: unused slot
} KeyMap;
// The default keys with the option's changes applied: "default", or `target=key[/key...]` items joined by ',' (e.g.
// "A=SPACE/ENTER,B=BACKSPACE"); a target named replaces its default keys; "none" leaves it without a key. 0 with why
// filled when the text does not parse (the defaults are then kept whole).
int pad_map_keyboard(const char *spec, KeyMap *out, char *why, size_t cap);
// The state the keys give: buttons held, each stick at full tilt toward the directions held (opposites cancel).
void pad_map_keys_sample(const KeyMap *m, const uint8_t down[PLAT_KEY_COUNT], PadState *out);

// ---- gamepads
// A gamepad's controls by position, numbered as the platform's gamepad library (SDL3's SDL_GamepadButton) numbers
// them. On a Joy-Con the paddles are its rail buttons: left SL, left SR, right SR, right SL (SDL_gamepad.h).
typedef enum {
    GP_SOUTH, GP_EAST, GP_WEST, GP_NORTH, GP_BACK, GP_GUIDE, GP_START, GP_LSTICK, GP_RSTICK, GP_LSHOULDER,
    GP_RSHOULDER, GP_DPAD_UP, GP_DPAD_DOWN, GP_DPAD_LEFT, GP_DPAD_RIGHT, GP_MISC1, GP_RIGHT_PADDLE1, GP_LEFT_PADDLE1,
    GP_RIGHT_PADDLE2, GP_LEFT_PADDLE2, GP_TOUCHPAD, GP_BUTTONS
} GpButton;
// The library's gamepad types (SDL_GamepadType's values; pad_sdl.c checks they agree).
typedef enum {
    GP_TYPE_UNKNOWN, GP_TYPE_STANDARD, GP_TYPE_XBOX360, GP_TYPE_XBOXONE, GP_TYPE_PS3, GP_TYPE_PS4, GP_TYPE_PS5,
    GP_TYPE_SWITCH_PRO, GP_TYPE_JOYCON_LEFT, GP_TYPE_JOYCON_RIGHT, GP_TYPE_JOYCON_PAIR, GP_TYPE_GAMECUBE, GP_TYPE_STEAM,
    GP_TYPES
} GpType;

// What a gamepad says it is, as the library reports it (or a self-test writes it).
typedef struct {
    const char *name;
    uint16_t vendor, product;
    GpType type;
    char labels[4];      // the letter on the south, east, west, north buttons ('A', 'B', 'X', 'Y'), 0 for a shape
    int sensors;         // accelerometer and gyro: 0 none, 1 one set, 2 a Joy-Con pair's two
    int rumble;          // it has rumble motors the library drives
    int player_lights;   // it can show a player number (player lights, a light bar's colour)
    const char *id;      // its identity (pad_map_identity); NULL: none
    int stand_in;        // a virtual gamepad standing for a real one: Steam Input's, or another program's
} GpDesc;

// A gamepad's controls at one moment: buttons by position, sticks up and right positive, triggers 0..32767.
typedef struct {
    uint32_t buttons;            // 1 << GpButton
    int32_t lx, ly, rx, ry;      // -32768..32767
    int32_t lt, rt;              // 0..32767
} GpRaw;
enum { GP_TRIGGER_PRESS = 32767 / 2 };   // ZL and ZR count above half travel

// RenHDrum's controller families, as its option table's `devices` bits name them (renhdrum.h RenHdcOption).
enum { HD_SWITCH = 1, HD_DUALSENSE = 2, HD_XBOX = 4, HD_STEAM = 8 };   // (the Steam Controller 2026: no row of ours)

// The controller table (docs/user/controllers.md#controller-families): one row per family, in the order they are
// matched. A row is recognised by its type and, where it sets them, its vendor and product ids; the last row takes any
// gamepad. Everything else a device has (sensors, rumble, lights, battery) is what the library reports for it.
typedef struct {
    const char *family;
    GpType type;              // GP_TYPE_UNKNOWN: any type
    uint16_t vendor, product; // 0: any
    PadKind kind;             // what it is to the console
    // RenHDrum's family of it (its options' device bits: HD_SWITCH, HD_DUALSENSE, HD_XBOX), 0 when RenHDrum has no
    // engine for it (input.md#hd-rumble)
    unsigned hd_rumble;
    uint32_t colors[4];       // what the console reports for it (pad.h PadDevice.colors)
} GpFamily;
const GpFamily *pad_map_family_of(const GpDesc *d);
// RenHDrum's family bit for this gamepad: its row's hd_rumble, but 0 for another maker's pad of the same type, whose id
// the bridge does not take, and for a stand-in, which RenHDrum must never take
// (the real controller behind it would vibrate twice, or not at all: RenHDrum 0.7.2's checklist, item 7, and lesson 4
// of recomp-games.md section 11; input.md#hd-rumble).
unsigned pad_map_hd_engine(const GpDesc *d);
int pad_map_families(void);
unsigned pad_map_hd_families(void);   // every family this host gives RenHDrum: the rows' hd_rumble together
const GpFamily *pad_map_family_at(int i);

typedef enum { GP_FACE_POSITION, GP_FACE_LABEL } GpFace;
// The share of a stick's travel (right: the right stick's) that counts as centred: the player's percentage, or with -1
// (the default) what the gamepad's family needs. Set from any thread.
void pad_map_set_dead_zone(int percent);
double pad_map_dead_zone(const GpDesc *d, int right);
int pad_map_face(const char *option, GpFace *out);   // "position" or "label"; 0 for anything else
// The console state of a gamepad's controls: the face buttons by position, or by letter where a letter is printed on
// them (GP_FACE_LABEL); a Joy-Con's rail buttons as SL and SR; sticks past their dead zone, rescaled to full tilt;
// ZL and ZR past half of the triggers' travel. HOME and Capture (GUIDE, MISC1) are the system's, not the game's.
void pad_map_gamepad(const GpDesc *d, PadKind kind, GpFace face, const GpRaw *raw, PadState *out);

// The mapping (SDL's gamecontrollerdb line) a joystick gets when SDL's database has none for it: the layout of the
// common generic pad whose face buttons are numbered 1 top, 2 right, 3 bottom, 4 left, then L1, R1, L2, R2, select,
// start and the stick clicks; the left stick on the first two axes, the right one on the next two; the d-pad on the
// first hat. Only what the joystick has is mapped. 0 for one with fewer than 4 buttons or 2 axes (not a gamepad).
// A guess the player corrects in the gamepad-mappings file (docs/user/controllers.md#other-gamepads).
int pad_map_fallback(const char *guid, const char *name, int buttons, int axes, int hats, char *out, size_t cap);

// Motion read by a gamepad in SDL's sensor terms (x right, y up, z toward the player, the accelerometer's reaction to
// gravity in m/s2, the gyro in rad/s) into the console's (pad.h PadMotion).
void pad_map_motion(const float accel_ms2[3], const float gyro_rads[3], PadMotion *out);
// A gamepad's identity, the value a player option names (docs/dev/reference/input.md#controller-identity), from what
// the library reports: "vvvv:pppp:s=<serial>" when it has a serial number (its characters other than letters, digits,
// '-', '_' and '.' made '_'); else "vvvv:pppp:p=<hash>" when its device path names the device instance (a Windows
// device interface path, starting \\?\ ; pad_map_path_stable), the path's FNV-1a hash in 8 hex digits; else
// "vvvv:pppp:n=<rank>", rank 1.. among the connected controllers of that model with neither. 0 when it does not fit.
int pad_map_identity(uint16_t vendor, uint16_t product, const char *serial, const char *path, int rank, char *out,
                     size_t cap);
int pad_map_path_stable(const char *path);
// A player option's value (player1..player4): auto, none, keyboard, a pad script ("script1"..), or what
// pad_map_identity makes. 1 when it is one of them.
int pad_map_choice_valid(const char *v);

// A battery reading (percent 0..100, or -1 unknown) as nn::hid's levels 0..4 (PAD_BATTERY_UNKNOWN when unknown).
// (Plain rumble's motors are rumble.h's.)
int pad_map_battery(int percent);
