// PadDevice: one controller as hid sees it (ARCHITECTURE.md section 4, the Controller seam). doc: docs/dev/reference/input.md
//
// A device says what it is (the npad style and device type a console reports for it, its colours) and gives its
// state when hid samples it. Implementations: pad_script.c (a Pro Controller driven by a script, for tests and
// bounded runs). SDL gamepads and the keyboard come with the window (phase 9).
#pragma once
#include <stdint.h>

// nn::hid::NpadButton bits (switchbrew "HID services", NpadButton): the ones a Pro Controller has.
enum {
    PAD_A = 1u << 0, PAD_B = 1u << 1, PAD_X = 1u << 2, PAD_Y = 1u << 3, PAD_STICK_L = 1u << 4, PAD_STICK_R = 1u << 5,
    PAD_L = 1u << 6, PAD_R = 1u << 7, PAD_ZL = 1u << 8, PAD_ZR = 1u << 9, PAD_PLUS = 1u << 10, PAD_MINUS = 1u << 11,
    PAD_LEFT = 1u << 12, PAD_UP = 1u << 13, PAD_RIGHT = 1u << 14, PAD_DOWN = 1u << 15,
};
#define PAD_STICK_MAX 32767   // nn::hid::AnalogStickMax

typedef struct {
    uint64_t buttons;          // PAD_* bits; the stick direction bits (16..23) are derived by hid, not here
    int32_t lx, ly, rx, ry;    // -PAD_STICK_MAX..PAD_STICK_MAX, up and right positive
} PadState;

typedef struct PadDevice PadDevice;
struct PadDevice {
    const char *name;
    uint32_t style;            // the NpadStyleTag bit (1 << 0 FullKey for a Pro Controller)
    uint32_t device_type;      // the DeviceType bit (1 << 0 FullKey)
    uint32_t main_color, sub_color;   // RGBA, as NpadControllerColor holds them
    void (*sample)(PadDevice *d, uint64_t since_start_ns, PadState *out);
    void *state;
};

// The scripted Pro Controller (pad_script.c): `path` names a script (input.md#pad-scripts); NULL or "" holds no
// buttons. Fatal on a script that does not parse, naming the line.
PadDevice *pad_script_new(const char *path);
