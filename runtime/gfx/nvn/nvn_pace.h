// The window's pacing: the 60 Hz display slots of its presents (the late-frame rule) and, with low-latency on, how
// late an acquire may return so the frame it starts is younger when shown. doc: docs/dev/reference/frame-pipeline.md#pacing
#pragma once
#include <stdint.h>

#include "platform/platform.h"

#define NVN_PERIOD_NS 16666667ull   // 60 Hz

// ---- the slots: pure arithmetic on a clock the caller gives (self-tested with a made-up one)
typedef enum {
    NVN_LATE_NOW,    // a present late by less than a period is shown at once and the slot phase is kept (PC default)
    NVN_LATE_SLOT,   // ... takes the next slot, as the console's display does: the picture before shows two periods
} NvnLateRule;
typedef struct {
    uint64_t phase;                    // the last present's slot on the 60 Hz grid; 0 before the first present
    uint64_t late, phase_restarts;     // presents late by less than a period; by a period or more (a new phase)
} NvnPace;
// The display time of a present at now with the window's present interval: interval 0 shows at once; on time, the
// slot interval periods after the phase; late by a period or more, now (a new phase); late by less, see NvnLateRule.
uint64_t nvn_pace_slot(NvnPace *p, uint64_t now, int interval, NvnLateRule rule);
NvnLateRule nvn_pace_rule(void);   // the late-frame setting (read once)

// ---- low latency: the acquire waits until the next slot minus what a frame needs (mkw-recomp's frame_jit.c, MIT)
enum { NVN_JIT_WORKS = 32, NVN_JIT_PENDING = 8 };
typedef struct {
    PlatMutex lock;
    struct { uint64_t slot, acquired; } pend[NVN_JIT_PENDING];   // presented frames waiting for their GPU's finish
    unsigned npend;
    int64_t work[NVN_JIT_WORKS];       // acquire to GPU done of the last frames (ns)
    unsigned nwork, late, frames;      // since the last log line: frames done after their slot, frames done
    uint64_t late_all, frames_all, log_at;
} NvnJit;
#define NVN_JIT_MARGIN_NS 4000000ll    // mkw's margin, a hypothesis each A/B's late count checks (ours: docs/tested)
// A frame presented for slot whose texture was acquired at acquired (nvn_now_ns clock; 0: unknown).
void nvn_jit_present(NvnJit *j, uint64_t slot, uint64_t acquired);
// The back end: the frame for slot finished its GPU work at done (the same clock).
void nvn_jit_done(NvnJit *j, uint64_t slot, uint64_t done);
// What a frame needs: the 90th percentile of the last NVN_JIT_WORKS works plus the margin; 0 until that many came.
int64_t nvn_jit_budget(NvnJit *j);
// When an acquire for the present due at next_slot may return: next_slot minus the budget; 0 when there is no budget
// (too few frames measured, or no slot yet).
uint64_t nvn_jit_start(NvnJit *j, uint64_t next_slot);
int nvn_jit_on(void);              // the low-latency setting (read at every acquire: it may change during a run)
NvnJit *nvn_jit(void);             // the run's
void nvn_jit_report(const char *when);
