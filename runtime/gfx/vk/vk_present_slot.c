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

static uint64_t grid_at_or_after(uint64_t origin, uint64_t earliest) {
    if (origin >= earliest) return origin;
    uint64_t ticks = 1 + (earliest - origin - 1) / NVN_PERIOD_NS;
    return origin + ticks * NVN_PERIOD_NS;
}

static uint64_t phase_target(uint64_t call, uint64_t ready, uint64_t estimate, uint64_t stride) {
    if (!estimate && ready > call) estimate = ready - call;
    return call + (estimate < stride ? estimate : stride) + NVN_FOLLOW_MARGIN_NS;
}

// doc: docs/dev/reference/latency.md#which-wait-paces-a-frame
uint64_t vk_present_slot(VkPresentSlot *g, uint64_t session, uint64_t console_ns, int interval,
                         uint64_t call, uint64_t ready, uint64_t estimate) {
    if (!session || !console_ns || interval <= 0) {
        *g = (VkPresentSlot){0};
        return console_ns;
    }
    uint64_t stride = (uint64_t)interval * NVN_PERIOD_NS;
    if (session != g->session || call < g->call_ns || call - g->call_ns >= stride + NVN_PERIOD_NS)
        *g = (VkPresentSlot){.session = session};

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
    } else g->early = 0;

    // The latest slot this picture may take. On time, it is the steady slot (plus the jitter band): a picture
    // the spacing would push a whole tick later is not shown, or the whole stream would stay one tick late behind
    // it. A late picture may wait one more interval, and a younger completed picture takes the tick.
    uint64_t cap = nominal + (ready > nominal ? stride : 0) + PHASE_BAND_NS;
    g->slack_ns = (int64_t)nominal - (int64_t)ready;
    g->nominal_ns = nominal;
    g->call_ns = call;
    uint64_t slot;
    if (ready > nominal) {
        // A late picture waits for the next point of the same grid, not for an accumulated debt: the picture
        // before it stays up one more tick, a younger completed picture may take the tick (the newest wins), and the
        // next picture is back on the steady grid at once. The grid itself is not moved.
        g->misses++;
        g->early = 0;
        slot = grid_at_or_after(nominal, ready > earliest ? ready : earliest);
    } else if (nominal < earliest && earliest - nominal <= PHASE_BAND_NS) {
        slot = earliest;   // jitter, not a new phase: the spacing sets this tick, and the phase follows it
        g->nominal_ns = earliest;
    } else slot = grid_at_or_after(nominal, earliest);
    // No point within the bound between two issued pictures: this picture is not shown (the previous one stays up,
    // the next picture takes its own phase). GPU work that itself ends beyond the bound cannot be helped.
    if (slot > cap && ready <= cap) slot = 0;
    return g->deadline_ns = slot;
}

// A newer ready image can take the pending slot. Keep the reservation and its missed-picture count.
// If the new guest present has a later estimate, it is the first point of the re-anchored grid.
uint64_t vk_present_slot_take(VkPresentSlot *g, int interval, uint64_t call, uint64_t ready, uint64_t estimate) {
    uint64_t stride = (uint64_t)interval * NVN_PERIOD_NS;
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
    g->slack_ns = (int64_t)g->deadline_ns - (int64_t)ready;
    return g->deadline_ns;
}

void vk_present_slot_issued(VkPresentSlot *g, uint64_t issued) {
    g->last_slot_ns = g->deadline_ns;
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
