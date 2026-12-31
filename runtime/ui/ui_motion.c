// See ui_motion.h. doc: docs/dev/reference/ui.md#motion
#include "ui_motion.h"

static float at(const UiMotion *a, uint64_t now) {
    if (now >= a->since + UI_MOTION_NS || now < a->since) return a->to;
    float left = 1.0f - (float)(now - a->since) / (float)UI_MOTION_NS;
    return a->to + (a->from - a->to) * left * left * left;
}

float ui_motion(UiMotion *a, float to, uint64_t now) {
    if (!a->set || !now) {
        *a = (UiMotion){to, to, 0, 1};
        return to;
    }
    if (to != a->to) *a = (UiMotion){at(a, now), to, now, 1};
    return at(a, now);
}
