// Frame generation's clock rules. doc: docs/dev/reference/vk-framegen.md#how-many
#include "vk_fg_pace.h"

#include <string.h>

#include "base/log.h"

enum { HOLD = 30 };
#define GAP_NS 100000000ull      // frames further apart are not one motion (mkw-recomp's limit)
#define RESERVE_NS 1000000ull    // kept between a picture's readiness and its time: the generation's cost varies

int vk_fg_parse(const char *value) {
    static const char *const WORDS[] = {"off", "auto", "2", "3", "4"};
    for (int i = 0; i < (int)(sizeof WORDS / sizeof *WORDS); i++)
        if (value && !strcmp(value, WORDS[i])) return i;
    rt_say("vk framegen: framegen \"%s\" is not off, auto, 2, 3 or 4: off (the default) is used", value ? value : "");
    return VK_FG_OFF;
}

uint64_t vk_fg_interval(VkFgInterval *i, uint64_t t) {
    enum { N = sizeof i->step / sizeof *i->step };
    if (!i->last_ns || t <= i->last_ns || t - i->last_ns > GAP_NS) {
        *i = (VkFgInterval){.last_ns = t};
        return 0;
    }
    i->step[i->count++ % N] = t - i->last_ns;
    i->last_ns = t;
    unsigned n = i->count < N ? i->count : N;
    if (n < 3) return 0;
    uint64_t sorted[N];
    for (unsigned k = 0; k < n; k++) {
        unsigned at = k;
        for (; at && sorted[at - 1] > i->step[k]; at--) sorted[at] = sorted[at - 1];
        sorted[at] = i->step[k];
    }
    return sorted[n / 2];
}

// doc: docs/dev/reference/vk-framegen.md#the-games-rate
uint64_t vk_fg_steady(uint64_t interval, uint64_t asked) { return interval && interval < asked ? asked : interval; }

// doc: docs/dev/reference/vk-framegen.md#memory   (the idea is mkw-recomp's, MIT, 4a874bac)
int vk_fg_retry(uint64_t failed_ns, uint64_t now) { return now - failed_ns >= 10000000000ull; }

uint64_t vk_fg_last_step(const VkFgInterval *i) {
    return i->count ? i->step[(i->count - 1) % (sizeof i->step / sizeof *i->step)] : 0;
}

// doc: docs/dev/reference/vk-framegen.md#how-many
unsigned vk_fg_factor(VkFgRate *r, int want, uint64_t interval_ns, uint32_t refresh_mhz, unsigned room) {
    unsigned most = want == VK_FG_AUTO ? VK_FG_MAX : (unsigned)want;
    if (want <= VK_FG_OFF || want > VK_FG_MAX || !interval_ns) {
        *r = (VkFgRate){1, 0};
        return 1;
    }
    // Refreshes in one game frame, 2% over: a 59.94 Hz game on a 120 Hz display has 2, and so has 60 on 119.88.
    uint64_t fit = refresh_mhz ? interval_ns * refresh_mhz / 1000 * 102 / 100 / 1000000000ull : (want == VK_FG_AUTO ? 2 : most);
    if (most > fit) most = (unsigned)fit;
    if (most > room) most = room;
    if (!most) most = 1;
    if (!r->now) r->now = 1;
    if (most <= r->now) {
        r->now = most, r->held = 0;
    } else if (++r->held >= HOLD) {
        r->now = most, r->held = 0;
    }
    return r->now;
}

// doc: docs/dev/reference/vk-framegen.md#when-each-picture-is-shown
uint64_t vk_fg_first(uint64_t last, uint64_t step, uint64_t ideal, uint64_t now) {
    uint64_t due = last ? last + step : 0;
    if (due <= now) return now;
    uint64_t reserve = ideal + RESERVE_NS;
    if (due > reserve) {
        if (due - reserve > step * 2) return now;   // the clock belongs to another stretch of play
        uint64_t trim = step / 16;                  // half a millisecond at 120: not seen, and a backlog goes in a second
        due -= due - reserve < trim ? due - reserve : trim;
    }
    return due > now ? due : now;
}

void vk_fg_shown(VkFgShown *s, uint64_t now, uint64_t step) {
    if (s->last_ns && now > s->last_ns) {
        uint64_t took = now - s->last_ns, off = took > step ? took - step : step - took;
        s->n++, s->sum_ns += took, s->off_ns += off, s->over += off > 1000000;
    }
    s->last_ns = now;
}

void vk_fg_shown_break(VkFgShown *s) { s->last_ns = 0; }

void vk_fg_shown_log(const VkFgShown *s) {
    if (s->n) rt_log("vk framegen: %llu pictures shown %.2f ms apart (%.1f a second), %.3f ms from even on average, "
                     "%llu by more than 1 ms", (unsigned long long)s->n, s->sum_ns / 1e6 / (double)s->n,
                     s->n * 1e9 / (double)s->sum_ns, s->off_ns / 1e6 / (double)s->n, (unsigned long long)s->over);
}
