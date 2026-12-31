// The menu's controls: the keyboard, the mouse and every controller's buttons read each frame and turned into the
// model's actions (ui_menu.h), with a held direction repeating. Which device was used last decides the prompts'
// icons. doc: docs/dev/reference/ui.md#input
#pragma once
#include <stdint.h>

#include "platform/platform.h"
#include "ui_menu.h"

#define UI_PADS 16

// One controller as the menu's hold saw it last (input.h InputSample, kept by ui_main.c).
typedef struct {
    uint64_t buttons;
    int32_t lx, ly;
    int connected;
    const char *family;   // the controller table's row
} UiPad;

// What the devices hold this frame.
typedef struct {
    UiPad pad[UI_PADS];
    uint8_t key[PLAT_KEY_COUNT];   // 1: down
    PlatMouse mouse;
    float scale, ox, oy;           // the last list's mapping: pixel = o + virtual * scale (UiList)
} UiDevices;

typedef enum { UI_USED_KEYBOARD, UI_USED_PAD, UI_USED_MOUSE } UiUsed;

typedef struct {
    UiDevices last;
    uint64_t repeat_at[4];   // the next repeat of a held direction (up, down, left, right); 0: not held
    int dragging;            // a slider's item while its thumb is held, else -1
    UiUsed used;             // the device used last
    const char *pad_family;  // the controller used last (its table row)
    int started;
} UiInput;

// The menu opens: what is held already does nothing, and says whose prompts come first (a controller whose buttons
// opened it, else the keyboard: never the mouse, so the hint bar is there from the first frame).
void ui_input_reset(UiInput *in, const UiDevices *now);
// This frame's actions (at most cap) from what the devices hold now; returns how many.
int ui_input_frame(UiInput *in, const UiMenu *m, const UiDevices *now, uint64_t now_ns, UiAct *out, int cap);
