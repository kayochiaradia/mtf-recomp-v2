// The present thread's display grid. Pure clock arithmetic, shared by WSI and the simulated-clock test.
#include "vk_present_slot.h"
#include <stdlib.h>
#include <string.h>
#include "nvn/nvn_pace.h"

// A quarter-ms correction is 1.5% of a tick. Only the jitter reserve can persist across pictures.
enum { HOLD = 16 };

// How far the phase may sit from this picture's own target before it counts as a change of phase and not as
// jitter: the game's present jitters -1.5..+1.1 ms (plano-17), so two calls come up to 2.6 ms closer than a tick,
// and the cost estimate wobbles besides. Inside the band the held phase stays and the picture takes the first tick
// the spacing allows; outside it the phase is a real move (a scene change) and costs one picture to make.
// Without the band a steady stream lost 1 picture in 100 to jitter (simulated, present-slot-latency).
#define PHASE_BAND_NS (2 * NVN_FOLLOW_MARGIN_NS)

static uint64_t grid_at_or_after(uint64_t origin, uint64_t earliest, uint64_t period) {
    if (origin >= earliest) return origin;
    uint64_t ticks = 1 + (earliest - origin - 1) / period;
    return origin + ticks * period;
}

// The game's display period: 1/60 s, or 1/N s in a match at N steps a second (frame-pipeline.md#pacing-above-60).
static uint64_t period_of(const VkPresentSlot *g) { return g->period_ns ? g->period_ns : NVN_PERIOD_NS; }

static uint64_t phase_target(uint64_t call, uint64_t ready, uint64_t estimate, uint64_t stride) {
    if (!estimate && ready > call) estimate = ready - call;
    return call + (estimate < stride ? estimate : stride) + NVN_FOLLOW_MARGIN_NS;
}

// doc: docs/dev/reference/latency.md#which-wait-paces-a-frame
uint64_t vk_present_slot(VkPresentSlot *g, uint64_t session, uint64_t console_ns, int interval, uint32_t refresh_mhz,
                         uint64_t call, uint64_t ready, uint64_t estimate) {
    uint64_t period = period_of(g);
    if (!session || !console_ns || interval <= 0) {
        *g = (VkPresentSlot){.period_ns = g->period_ns};
        return console_ns;
    }
    uint64_t stride = (uint64_t)interval * period;
    // Count refreshes per picture. At 30 fps on a 60 Hz display a picture spans two steps and two
    // refreshes. Waiting another step for a small miss expired the next picture (present-slot-rate).
    // At 120 fps on a 120 Hz display each picture still has only one refresh.
    // doc: docs/dev/reference/frame-pipeline.md#pacing-above-60
    uint64_t refresh = refresh_mhz ? 1000000000000ull / refresh_mhz : 0;
    // A 120 fps picture on a 164.55 Hz display has 2.26 ms to recover. Rounding every
    // small miss up by 8.33 ms expired 421 of 2100 pictures in p22a (present-slot-rate).
    // Above 60 allow recovery when even a trimmed interval fits a display refresh.
    if (period < NVN_PERIOD_NS ? refresh + NVN_FOLLOW_STEP_NS > stride : 2 * refresh > stride) refresh = 0;
    // Allow a late multi-step picture a whole picture interval to catch up, as for a one-step picture.
    uint64_t restart = stride + (refresh ? stride : period);
    if (session != g->session || call < g->call_ns || call - g->call_ns >= restart || period != g->stride_period)
        *g = (VkPresentSlot){.session = session, .period_ns = g->period_ns, .stride_period = period};
    g->refresh_ns = refresh;

    uint64_t target = phase_target(call, ready, estimate, stride);
    // Spacing may shrink by one trim step (1.5 % of a tick) so the phase can come back by that step.
    uint64_t earliest = g->last_slot_ns ? g->last_slot_ns + stride - NVN_FOLLOW_STEP_NS : 0;
    // The held grid: a tick after the last picture's phase while this call's own target is not later than that by
    // more than the band. A real move of the phase starts from this picture's target.
    uint64_t nominal = target;
    uint64_t next = g->nominal_ns + stride;
    if (g->nominal_ns && next > target && next - target <= PHASE_BAND_NS) {
        nominal = next;
        // Only the jitter reserve is trimmed, 0.25 ms after HOLD pictures with slack. Never a miss.
        if (next - target > NVN_FOLLOW_STEP_NS && ready + NVN_FOLLOW_MARGIN_NS + NVN_FOLLOW_STEP_NS < next) {
            if (++g->early >= HOLD) {
                nominal -= NVN_FOLLOW_STEP_NS;
                g->early = 0;
            }
        } else g->early = 0;
    } else {
        g->early = 0;
        // At 30 fps a late call followed by an early one produced a 50/16 ms pair (fps21high).
        // Use the spare refreshes to absorb a late call. Let a sustained change move the phase
        // gradually. Readiness below still prevents issuing early, even on the first late picture.
        if (interval > 1 && g->refresh_ns && g->nominal_ns && target > next && target - next < stride)
            nominal = target - next > NVN_FOLLOW_STEP_NS ? next + NVN_FOLLOW_STEP_NS : target;
    }

    g->slack_ns = (int64_t)nominal - (int64_t)ready;
    g->nominal_ns = nominal;
    g->call_ns = call;
    if (g->refresh_ns) {
        uint64_t slot = ready > nominal ? ready : nominal;
        if (ready > nominal) g->misses++, g->early = 0;
        if (g->last_issue_ns && slot < g->last_issue_ns + g->refresh_ns)
            slot = g->last_issue_ns + g->refresh_ns;
        return g->deadline_ns = slot;
    }
    // On the game grid, spacing an on-time picture a whole tick later would keep the stream one
    // tick behind. A late picture may wait one more interval and a younger one may take its tick.
    uint64_t cap = nominal + (ready > nominal ? stride : 0) + PHASE_BAND_NS;
    uint64_t slot;
    if (ready > nominal) {
        // A late picture waits for the next point of the same grid, not for an accumulated debt: the picture
        // before it stays up one more tick, a younger completed picture may take the tick (the newest wins), and the
        // next picture is back on the steady grid at once. The grid itself is not moved.
        g->misses++;
        g->early = 0;
        // At 240 a 12 ms render misses two grid points. The third exceeds the bound on every
        // picture (fps21mkw). Once a whole interval late, issue at readiness if spacing allows.
        if (period < NVN_PERIOD_NS && ready - nominal >= stride && ready >= earliest) slot = ready;
        else slot = grid_at_or_after(nominal, ready > earliest ? ready : earliest, period);
    } else if (nominal < earliest && earliest - nominal <= PHASE_BAND_NS) {
        slot = earliest;   // jitter, not a new phase: the spacing sets this tick, and the phase follows it
        g->nominal_ns = earliest;
    } else slot = grid_at_or_after(nominal, earliest, period);
    // No point within the bound between two issued pictures: this picture is not shown (the previous one stays up,
    // the next picture takes its own phase). GPU work that itself ends beyond the bound cannot be helped.
    if (slot > cap && ready <= cap) slot = 0;
    return g->deadline_ns = slot;
}

// A newer ready image can take the pending slot. Keep the reservation and its missed-picture count.
// If the new guest present has a later estimate, it is the first point of the re-anchored grid.
uint64_t vk_present_slot_take(VkPresentSlot *g, int interval, uint64_t call, uint64_t ready, uint64_t estimate) {
    uint64_t stride = (uint64_t)interval * period_of(g);
    uint64_t target = phase_target(call, ready, estimate, stride);
    // A long render can reserve a tick beyond even the younger image's budget. At handoff the
    // unissued reservation is revocable. Only an already issued slot constrains the next issue.
    if (g->deadline_ns > target + stride + PHASE_BAND_NS)
        g->deadline_ns = g->last_slot_ns ? g->last_slot_ns + stride : 0;
    g->call_ns = call;
    g->nominal_ns = target;
    g->early = 0;
    if (target > g->deadline_ns) g->deadline_ns = target;
    if (ready > g->deadline_ns) g->deadline_ns = ready;
    if (g->refresh_ns && g->last_issue_ns && g->deadline_ns < g->last_issue_ns + g->refresh_ns)
        g->deadline_ns = g->last_issue_ns + g->refresh_ns;
    g->slack_ns = (int64_t)g->deadline_ns - (int64_t)ready;
    return g->deadline_ns;
}

void vk_present_slot_issued(VkPresentSlot *g, uint64_t issued) {
    g->last_slot_ns = g->deadline_ns;
    g->last_issue_ns = issued;
    if (g->session && issued > g->deadline_ns + NVN_FOLLOW_MARGIN_NS) {
        if (g->slack_ns >= 0) g->misses++;
        g->slack_ns = (int64_t)g->deadline_ns - (int64_t)issued;
        g->early = 0;
    }
}

// doc: docs/dev/reference/latency.md#which-wait-paces-a-frame
uint64_t vk_present_slot_latest(const VkSlotCandidate *images, unsigned count, uint64_t seq,
                                uint64_t session, uint64_t completed, uint64_t *dropped) {
    uint64_t latest = seq, barrier = UINT64_MAX;
    for (unsigned i = 0; i < count; i++)
        if (images[i].seq > seq && images[i].session != session && images[i].seq < barrier)
            barrier = images[i].seq;
    for (unsigned i = 0; i < count; i++) {
        uint64_t id = images[i].seq;
        if (id > seq && id <= completed && id < barrier) {
            if (id > latest) latest = id;
            (*dropped)++;
        }
    }
    return latest;
}

static int cmp_cost(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

// The console's p95 of 64 (minimum 16) is also the control in present-slot-latency. One 14 ms frame
// in 16 keeps p95 at 14 ms. Provider p80 selects the usual 8 ms and the miss rule handles the outlier.
// doc: docs/dev/reference/latency.md#which-wait-paces-a-frame
void vk_present_cost_sample(VkPresentCosts *h, uint64_t cost) {
    enum { COSTS = sizeof h->samples / sizeof h->samples[0] };
    h->samples[h->count++ % COSTS] = cost;
    unsigned n = h->count < COSTS ? h->count : COSTS;
    if (n >= 16) {
        uint64_t sorted[COSTS];
        memcpy(sorted, h->samples, n * sizeof *sorted);
        qsort(sorted, n, sizeof *sorted, cmp_cost);
        h->p80 = sorted[n * 80 / 100];
        h->p95 = sorted[n * 95 / 100];
    }
}
