// The window's pacing: the 60 Hz display slots of its presents, and the slot-phase setting that places them.
// doc: docs/dev/reference/frame-pipeline.md#pacing
#pragma once
#include <stdint.h>

#define NVN_PERIOD_NS 16666667ull   // 60 Hz

// slot-phase = follow: the slot sits a target after the game's present, the target being what a picture needs from
// the present to its GPU work done (the back end's recent 95th percentile) plus a margin, kept between 2 and 8 ms.
#define NVN_FOLLOW_MARGIN_NS 2000000ull   // the game's own present jitter (p5..p95 -1.5..+1.1 ms, plano-17) and a wake
#define NVN_FOLLOW_MIN_NS 2000000ull
#define NVN_FOLLOW_MAX_NS 8000000ull      // also the target while the back end has no measure yet (the safe side)
#define NVN_FOLLOW_STEP_NS 250000ll       // the most a slot moves in one present: the spacing changes 1.5 % at most
#define NVN_FOLLOW_GAIN 8                 // a present moves its slot 1/8 of its excess over the target (then clamped)

typedef enum {
    NVN_SLOT_FIXED,    // the console's clock: slots one period apart from the first present, a late one takes the next
    NVN_SLOT_FOLLOW,   // the slots slide toward the game's present plus the target; a late one is shown a target later
} NvnSlotPhase;

// The slots: pure arithmetic on a clock the caller gives (self-tested with a made-up one).
typedef struct {
    uint64_t phase;                    // the last present's slot; 0 before the first present
    uint64_t late, phase_restarts;     // presents late for their slot by less than a period; by a period or more
    // follow only: presents whose slot moved earlier, later, or stayed on the grid because the game's acquire of
    // their texture waited for the display (the game is then paced by these slots, and following it would speed it
    // up); the sum of the moves (negative: earlier)
    uint64_t moved_earlier, moved_later, held;
    int64_t moved_ns;
    uint64_t after_skip;   // presents placed by nvn_pace_after_skip (each after steps without a picture)
    // One display period: 0 is NVN_PERIOD_NS (60 Hz); the window sets the step rate's before each present (a match at
    // N steps a second shows N pictures a second, frame-pipeline.md#pacing-above-60)
    uint64_t period;
} NvnPace;

// fixed: the display time of a present at now with the window's present interval: interval 0 shows at once; on time,
// the slot interval periods after the phase; late by less than a period, the slot after that (the picture before
// stays two periods, as on the console); late by a period or more, now (a new phase).
uint64_t nvn_pace_slot(NvnPace *p, uint64_t now, int interval);
// follow: interval 0 shows at once; the first present and a late one (after the slot interval periods past the phase)
// show target after now, which becomes the phase; one on time takes that slot moved toward now + target by
// 1/NVN_FOLLOW_GAIN of the difference, at most NVN_FOLLOW_STEP_NS, unless acquire_waited (its slot stays on the grid).
uint64_t nvn_pace_follow(NvnPace *p, uint64_t now, int interval, uint64_t target, int acquire_waited);
// The present after steps without a picture (draw_skip.h), in either mode: on time, its slot on the grid; late, target
// after now, the phase from now on (follow's late rule: no picture held a period more while the game catches up).
// doc: docs/dev/reference/frame-pipeline.md#pacing-after-steps-without-a-picture
uint64_t nvn_pace_after_skip(NvnPace *p, uint64_t now, int interval, uint64_t target);
// follow's target for a recent cost (the back end's present-to-GPU-done 95th percentile; 0: not known yet).
uint64_t nvn_pace_target(uint64_t cost_ns);

// The slot-phase setting: the module's copy, set by its applier (nvn_pace_settings, nvn_front.h).
// doc: docs/dev/reference/frame-pipeline.md#pacing
NvnSlotPhase nvn_pace_mode(void);
const char *nvn_pace_mode_name(NvnSlotPhase m);
