// PadDevice: one controller as hid sees it (ARCHITECTURE.md section 4, the Controller seam). doc: docs/dev/reference/input.md#devices
//
// A device says what it is to the console (a whole controller, one Joy-Con or a pair of them; its sensors, actuators
// and colours), gives its state (buttons, sticks, motion, battery) when hid samples it, plays the game's vibration and
// shows its player number. Implementations (Adapters): pad_script.c (scripted, for tests and bounded runs),
// pad_keyboard.c (the window's keyboard), pad_gamepad.c (a gamepad, from SDL3 through pad_sdl.c or from a synthetic
// description in the self-tests). npad.c decides which npad each one sits on and in which style; nothing above input/
// sees a device.
#pragma once
#include <stdint.h>

// nn::hid::NpadButton bits (switchbrew "HID services", NpadButton). The stick direction bits (16..23) are derived by
// hid from the sticks (npad.c), never set by a device. SL and SR are a Joy-Con's rail buttons.
enum {
    PAD_A = 1u << 0, PAD_B = 1u << 1, PAD_X = 1u << 2, PAD_Y = 1u << 3, PAD_STICK_L = 1u << 4, PAD_STICK_R = 1u << 5,
    PAD_L = 1u << 6, PAD_R = 1u << 7, PAD_ZL = 1u << 8, PAD_ZR = 1u << 9, PAD_PLUS = 1u << 10, PAD_MINUS = 1u << 11,
    PAD_LEFT = 1u << 12, PAD_UP = 1u << 13, PAD_RIGHT = 1u << 14, PAD_DOWN = 1u << 15,
    PAD_LEFT_SL = 1u << 24, PAD_LEFT_SR = 1u << 25, PAD_RIGHT_SL = 1u << 26, PAD_RIGHT_SR = 1u << 27,
};
// The buttons each Joy-Con carries (a pair's state is both; a split pair's halves keep their own).
#define PAD_LEFT_HALF (PAD_STICK_L | PAD_L | PAD_ZL | PAD_MINUS | PAD_LEFT | PAD_UP | PAD_RIGHT | PAD_DOWN | \
                       PAD_LEFT_SL | PAD_LEFT_SR)
#define PAD_RIGHT_HALF (PAD_A | PAD_B | PAD_X | PAD_Y | PAD_STICK_R | PAD_R | PAD_ZR | PAD_PLUS | PAD_RIGHT_SL | \
                        PAD_RIGHT_SR)
#define PAD_STICK_MAX 32767   // nn::hid::AnalogStickMax

// What a device is to the console. A whole controller shows as a Pro Controller (FullKey); a Joy-Con as one Joy-Con
// (JoyDual with one side, or JoyLeft / JoyRight when the game assigns it single); a pair as both Joy-Cons of one
// player (JoyDual), which the game may split (input.md#joy-cons).
typedef enum { PAD_KIND_FULL, PAD_KIND_JOY_LEFT, PAD_KIND_JOY_RIGHT, PAD_KIND_JOY_PAIR } PadKind;
// Its actuators: none, a plain rumble motor per side, or the console's linear actuators (HD rumble; input.md#vibration)
typedef enum { PAD_VIB_NONE, PAD_VIB_RUMBLE, PAD_VIB_HD } PadVibKind;
// How strongly a controller plays an amplitude (hit_vibration.c undoes it, so a pulse comes out as strong as it was
// meant): as it is; RenHDrum's DualSense, min(1, 3.5 a^0.75), full from 0.19 on; plain rumble's motors (rumble.h).
typedef enum { PAD_LAW_LINEAR, PAD_LAW_DUALSENSE, PAD_LAW_MOTORS } PadVibLaw;

// Motion in the console's units and axes (input.md#six-axis-sensors): acceleration in G as gravity reads it (lying
// flat, face up: 0, 0, -1), angular velocity in revolutions a second; x to the right, y toward the top edge (away from
// the player), z out of the face. A Joy-Con's is in its own upright frame, as the console reports it.
typedef struct {
    float accel[3], gyro[3];
} PadMotion;

#define PAD_BATTERY_UNKNOWN (-1)
typedef struct {
    uint64_t buttons;          // PAD_* bits
    int32_t lx, ly, rx, ry;    // -PAD_STICK_MAX..PAD_STICK_MAX, up and right positive
    int connected;             // 0: the controller is off (a script's OFF step, a gamepad going away)
    int motion_valid;          // bit k: motion[k] holds this sample's reading
    PadMotion motion[2];       // [0] the controller's (a pair: its left Joy-Con's), [1] a pair's right Joy-Con
    int battery;               // 0..4 as nn::hid's battery levels, or PAD_BATTERY_UNKNOWN (reported full)
    int charging, wired;       // on a cable: charging from it / reporting through it
} PadState;

// One actuator's vibration, as the console's nn::hid::VibrationValue: two bands, amplitude 0..1 and frequency in Hz.
typedef struct {
    float amp_low, freq_low, amp_high, freq_high;
} PadVibration;

typedef struct PadDevice PadDevice;
// The identity a player option names (input.md#controller-identity): "keyboard", "script1".., a gamepad's
// "vvvv:pppp:s=<serial>", ":p=<path hash>" or ":n=<rank>" (pad_map_identity).
#define PAD_ID_MAX 64
// The family of the devices that are not gamepads: the keyboard is a row of its own of the controller table
// (docs/user/controllers.md#controller-families); a scripted controller is a virtual Switch Pro Controller, that row
// (the self-test input-look checks both names against the table).
#define PAD_FAMILY_KEYBOARD "Keyboard"
#define PAD_FAMILY_SCRIPT "Switch Pro Controller"
struct PadDevice {
    const char *name;
    char id[PAD_ID_MAX];
    // The controller table's row it is (pad_map.c: a gamepad's row, PAD_FAMILY_KEYBOARD, PAD_FAMILY_SCRIPT), in
    // static storage: what the button icons follow (input.h, InputLook).
    const char *family;
    PadKind kind;
    int sensors;               // motion sensors: 0 (none: hid reports the sensor unconnected), 1, 2 (a pair)
    PadVibKind vibration;
    int own_layout;            // the player's own button layout applies to it (pad_buttons.h): a gamepad of both hands
    // RGBA, as NpadControllerColor holds them: body and buttons of the controller, or of a pair's left Joy-Con
    // ([0], [1]) and right Joy-Con ([2], [3]); a single Joy-Con's are in [0], [1].
    uint32_t colors[4];
    void (*sample)(PadDevice *d, uint64_t since_start_ns, PadState *out);
    // Plays one actuator's value (side 0 left, 1 right: a pair's Joy-Cons, a whole controller's grips) until the next
    // one; NULL when it has none. Called with npad.c's lock held: it must not call back into npad.c.
    void (*vibrate)(PadDevice *d, int side, const PadVibration *v);
    PadVibLaw (*vib_law)(const PadDevice *d);   // how strong its values come out now; NULL: as they are
    // The player number the console would light on it (1..8; 0: none), as its player lights or light bar show it;
    // NULL when it has none. Called with npad.c's lock held: it must only record the number.
    void (*set_player)(PadDevice *d, int player);
    void *state;
};

// The scripted Pro Controller (pad_script.c): `path` names a script (input.md#pad-scripts); NULL or "" holds no
// buttons. Fatal on a script that does not parse, naming the line.
PadDevice *pad_script_new(const char *path);
