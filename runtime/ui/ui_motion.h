// A value that moves to its goal over UI_MOTION_NS, easing out (the hint bar, a section opening, the help card's
// height). doc: docs/dev/reference/ui.md#motion
#pragma once
#include <stdint.h>

#define UI_MOTION_NS 180000000ull

typedef struct {
    float from, to;
    uint64_t since;   // when it set off (the caller's clock)
    int set;          // it had a goal before: the first one is taken at once
} UiMotion;

// The value now, on its way to `to`; the goal at once with now_ns 0 (pictures, self-tests).
float ui_motion(UiMotion *a, float to, uint64_t now_ns);
