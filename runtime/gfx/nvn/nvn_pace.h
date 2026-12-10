// The window's pacing: the 60 Hz display slots of its presents. doc: docs/dev/reference/frame-pipeline.md#pacing
#pragma once
#include <stdint.h>

#define NVN_PERIOD_NS 16666667ull   // 60 Hz

// The slots: pure arithmetic on a clock the caller gives (self-tested with a made-up one). The console's rule is the
// only one: a present late by less than a period takes the next slot, so the picture before stays two periods.
typedef struct {
    uint64_t phase;                    // the last present's slot on the 60 Hz grid; 0 before the first present
    uint64_t late, phase_restarts;     // presents late by less than a period; by a period or more (a new phase)
} NvnPace;
// The display time of a present at now with the window's present interval: interval 0 shows at once; on time, the
// slot interval periods after the phase; late by less than a period, the slot after that; late by a period or more,
// now (a new phase).
uint64_t nvn_pace_slot(NvnPace *p, uint64_t now, int interval);
