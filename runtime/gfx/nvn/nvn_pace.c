// The window's pacing: the display slots of its presents.
// doc: docs/dev/reference/frame-pipeline.md#pacing
//
// Slots: the console's display shows a present at the first 60 Hz vertical blank at or after its interval, so a frame
// late by a little takes the next blank and the picture before stays two periods (33 ms). That is the only rule here:
// a "show it at once, keep the phase" option (late-frame = now, as the old project's pace() and mkw-recomp's do) was
// measured and removed, it showed frames off the 60 Hz grid far more often (docs/research/present-modes.md).
#include "nvn_pace.h"

uint64_t nvn_pace_slot(NvnPace *p, uint64_t now, int interval) {
    if (!interval) return p->phase = now;
    uint64_t want = p->phase + (uint64_t)interval * NVN_PERIOD_NS;
    if (!p->phase || now >= want + NVN_PERIOD_NS) {   // the first present, or a period late: a new phase
        if (p->phase) p->phase_restarts++;
        return p->phase = now;
    }
    if (now <= want) return p->phase = want;
    p->late++;
    return p->phase = want + NVN_PERIOD_NS;
}
