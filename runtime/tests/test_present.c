// Self-tests of how pictures reach the screen, without a GPU or a window:
//   present-mode           the present mode picked for each setting from the modes a surface offers (vk_present_mode.c)
//   present-precise-wait   plat_sleep_until: never early; precise, within 0.2 ms of the deadline
//                          (kernel.md#sleeping-until-a-deadline)
//   present-slots          the window's 60 Hz slots on a made-up clock, the console's late rule (nvn_pace.c)
//   present-slot-follow    slot-phase = follow on a made-up clock: the bounded slide, the late present re-phased, the
//                          30 fps interval, the slot kept on the grid when the game waited; fixed unchanged bit for bit
//   present-window-size    the window-size setting's values and the drawable area each asks for (vk_window_size.c)
// doc: docs/dev/reference/vk-present.md#how-to-test-it
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/log.h"
#include "nvn/nvn_pace.h"
#include "platform/platform.h"
#include "selftest.h"
#include "vk/vk_backend.h"
#include "vk/vk_int.h"

#define N(a) ((uint32_t)(sizeof(a) / sizeof(a)[0]))

static void t_present_mode(Cpu *c) {
    (void)c;
    // what NVIDIA's Windows driver offers a window, what some AMD drivers offer (no MAILBOX), and FIFO alone
    static const VkPresentModeKHR all[] = {VK_PRESENT_MODE_FIFO_KHR, VK_PRESENT_MODE_FIFO_RELAXED_KHR,
                                           VK_PRESENT_MODE_MAILBOX_KHR, VK_PRESENT_MODE_IMMEDIATE_KHR};
    static const VkPresentModeKHR no_mailbox[] = {VK_PRESENT_MODE_IMMEDIATE_KHR, VK_PRESENT_MODE_FIFO_KHR,
                                                  VK_PRESENT_MODE_FIFO_RELAXED_KHR};
    static const VkPresentModeKHR fifo[] = {VK_PRESENT_MODE_FIFO_KHR};
    const char *why = NULL;
    CHECK_EQ(vk_present_mode_pick(VK_PM_AUTO, all, N(all), &why), VK_PRESENT_MODE_MAILBOX_KHR);
    CHECK(why && strstr(why, "auto"));
    CHECK_EQ(vk_present_mode_pick(VK_PM_AUTO, no_mailbox, N(no_mailbox), &why), VK_PRESENT_MODE_FIFO_RELAXED_KHR);
    CHECK_EQ(vk_present_mode_pick(VK_PM_AUTO, fifo, N(fifo), &why), VK_PRESENT_MODE_FIFO_KHR);
    CHECK_EQ(vk_present_mode_pick(VK_PM_AUTO, NULL, 0, &why), VK_PRESENT_MODE_FIFO_KHR);   // none listed: FIFO
    for (int w = VK_PM_AUTO; w <= VK_PM_IMMEDIATE; w++)
        CHECK_EQ(vk_present_mode_pick(w, all, N(all), &why), w == VK_PM_AUTO ? VK_PRESENT_MODE_MAILBOX_KHR
                                                                               : vk_present_mode_asked(w));
    CHECK_EQ(vk_present_mode_pick(VK_PM_FIFO, fifo, N(fifo), &why), VK_PRESENT_MODE_FIFO_KHR);
    // a mode asked for that the surface lacks: auto's choice, and the why says so
    CHECK_EQ(vk_present_mode_pick(VK_PM_MAILBOX, no_mailbox, N(no_mailbox), &why), VK_PRESENT_MODE_FIFO_RELAXED_KHR);
    CHECK(strstr(why, "not offered"));
    CHECK_EQ(vk_present_mode_pick(VK_PM_IMMEDIATE, fifo, N(fifo), &why), VK_PRESENT_MODE_FIFO_KHR);
    CHECK_EQ(vk_present_mode_pick(VK_PM_IMMEDIATE, no_mailbox, N(no_mailbox), &why), VK_PRESENT_MODE_IMMEDIATE_KHR);
    CHECK_EQ(vk_present_mode_pick(99, all, N(all), &why), VK_PRESENT_MODE_MAILBOX_KHR);     // out of range: auto
    // the setting's words
    CHECK_EQ(vk_present_mode_parse("auto"), VK_PM_AUTO);
    CHECK_EQ(vk_present_mode_parse("fifo"), VK_PM_FIFO);
    CHECK_EQ(vk_present_mode_parse("mailbox"), VK_PM_MAILBOX);
    CHECK_EQ(vk_present_mode_parse("immediate"), VK_PM_IMMEDIATE);
    CHECK_EQ(vk_present_mode_parse("vsync"), VK_PM_FIFO);   // not a word of this setting: the default
    CHECK(!strcmp(vk_present_want_name(VK_PM_MAILBOX), "mailbox"));
    CHECK(!strcmp(vk_present_mode_name(VK_PRESENT_MODE_FIFO_RELAXED_KHR), "FIFO_RELAXED"));
}

// ---- present-window-size: auto is the picture's size, each listed size its own, a size larger than the work area
// made smaller keeping its shape, a bad text refused (and Automatic used meanwhile). The full screen case (the size
// kept for leaving it, the row hidden) is ui-appliers'. doc: docs/dev/reference/window.md#the-size
static void t_window_size(Cpu *c) {
    (void)c;
    int w = -1, h = -1;
    CHECK(vk_window_size_parse("auto", &w, &h) && w == 0 && h == 0);
    CHECK(vk_window_size_parse("1700x956", &w, &h) && w == 1700 && h == 956);   // a drag's: any size in range
    CHECK(vk_window_size_parse("640x360", &w, &h) && vk_window_size_parse("7680x4320", &w, &h));
    static const char *const BAD[] = {"", "1920", "1920x", "x1080", "639x360", "640x359", "7681x4320", "7680x4321",
                                      "1920x1080x", "1920X1080", "-1920x1080", "1920 x 1080", "big", "Auto"};
    for (uint32_t i = 0; i < N(BAD); i++) CHECK(!vk_window_size_parse(BAD[i], &w, &h));
    // Automatic: the picture's size; on the owner's 2560 x 1440 monitor less the taskbar and the frame (plano-10 D3)
    CHECK_EQ(vk_window_size_want("auto", 2560, 1440, 3840, 2100, &w, &h), 0);
    CHECK(w == 2560 && h == 1440);
    CHECK_EQ(vk_window_size_want("auto", 2560, 1440, 2546, 1353, &w, &h), 0);
    CHECK(w == 2405 && h == 1353);
    CHECK_EQ(vk_window_size_want("auto", 3840, 2160, 0, 0, &w, &h), 0);   // the work area not known: as asked
    CHECK(w == 3840 && h == 2160);
    // each listed size: itself where the work area holds it, the player's (kept in pixels)
    static const int LISTED[5][2] = {{1280, 720}, {1600, 900}, {1920, 1080}, {2560, 1440}, {3840, 2160}};
    for (int i = 0; i < 5; i++) {
        char v[24];
        snprintf(v, sizeof v, "%dx%d", LISTED[i][0], LISTED[i][1]);
        CHECK_EQ(vk_window_size_want(v, 2560, 1440, 3840, 2100, &w, &h), 1);
        CHECK(i < 4 ? w == LISTED[i][0] && h == LISTED[i][1] : w == 3733 && h == 2100);   // 4K: 2100 lines fit
    }
    // larger than the work area: as large as fits, still 16:9 (within a pixel of rounding)
    CHECK_EQ(vk_window_size_want("3840x2160", 2560, 1440, 2546, 1353, &w, &h), 1);
    CHECK(h == 1353 && w == 2405 && w <= 2546);
    CHECK(abs(w * 9 - h * 16) <= 16);
    CHECK_EQ(vk_window_size_want("1920x1080", 2560, 1440, 1266, 680, &w, &h), 1);   // a 1280 x 720 laptop's
    CHECK(w == 1208 && h == 680);
    // a bad value: Automatic's size, not the player's
    CHECK_EQ(vk_window_size_want("320x200", 2560, 1440, 3840, 2100, &w, &h), 0);
    CHECK(w == 2560 && h == 1440);
}

// ---- precise-wait: plat_sleep_until never returns early; precise, it returns close to the deadline
static int cmp_u64(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return (x > y) - (x < y);
}

static uint64_t median_lateness(int precise) {
    plat_sleep_precise(precise);
    uint64_t late[15];
    for (int i = 0; i < 15; i++) {
        uint64_t deadline = plat_now_ns() + 2000000 + (uint64_t)i * 37000;   // 2 ms and a little, off any tick
        plat_sleep_until(deadline);
        uint64_t now = plat_now_ns();
        CHECK(now >= deadline);
        late[i] = now - deadline;
    }
    qsort(late, 15, sizeof *late, cmp_u64);
    return late[7];
}

static void t_precise_wait(Cpu *c) {
    (void)c;
    int was = plat_sleep_is_precise();
    uint64_t precise = median_lateness(1), coarse = median_lateness(0);
    // The precise wait spins its last stretch: within 0.2 ms even on a busy PC (typically a few microseconds). The old
    // wait is only checked not to return early: its lateness depends on the system's timer (about 0.05 to 1 ms).
    CHECK(precise < 200000);
    rt_log("selftest: precise-wait: median lateness %.3f ms precise, %.3f ms the old way", precise / 1e6, coarse / 1e6);
    plat_sleep_precise(was);
    uint64_t t = plat_now_ns();
    plat_sleep_until(t - 1);   // a deadline already past: at once
    CHECK(plat_now_ns() - t < 1000000);
}

// ---- present-slots: the slot arithmetic on a made-up clock (ms in ns), the console's rule
#define MS 1000000ull
#define P NVN_PERIOD_NS
static void t_slots(Cpu *c) {
    (void)c;
    NvnPace p = {0};
    uint64_t t0 = 1000 * MS;
    CHECK_EQ(nvn_pace_slot(&p, t0, 1), t0);                    // the first present: shown at once
    CHECK_EQ(nvn_pace_slot(&p, t0 + 5 * MS, 1), t0 + P);       // early: its slot
    CHECK_EQ(nvn_pace_slot(&p, t0 + P + 3 * MS, 1), t0 + 2 * P);
    // late by 5 ms (less than a period) for the slot t0 + 3P: the next slot, the picture before shows 33 ms
    CHECK_EQ(nvn_pace_slot(&p, t0 + 3 * P + 5 * MS, 1), t0 + 4 * P);
    CHECK_EQ(p.late, 1);
    CHECK_EQ(nvn_pace_slot(&p, t0 + 4 * P - MS, 1), t0 + 5 * P);
    CHECK_EQ(p.phase_restarts, 0);
    // a period late or more: a new phase
    uint64_t last = p.phase;
    CHECK_EQ(nvn_pace_slot(&p, last + 2 * P + 2 * MS, 1), last + 2 * P + 2 * MS);
    CHECK_EQ(p.phase_restarts, 1);
    CHECK_EQ(nvn_pace_slot(&p, last + 2 * P + 4 * MS, 1), last + 3 * P + 2 * MS);
    // interval 2 (30 Hz) and interval 0 (at once)
    last = p.phase;
    CHECK_EQ(nvn_pace_slot(&p, last + MS, 2), last + 2 * P);
    CHECK_EQ(nvn_pace_slot(&p, last + 2 * P + 7 * MS, 0), last + 2 * P + 7 * MS);
    // a late stream: how long each picture stays (the slot steps); one late frame holds its picture two periods
    NvnPace q = {0};
    uint64_t prev = nvn_pace_slot(&q, 100 * MS, 1), steps[4];
    const uint64_t at[4] = {100 * MS + P - MS, 100 * MS + 2 * P + 6 * MS, 100 * MS + 3 * P - 2 * MS,
                            100 * MS + 4 * P - 2 * MS};
    for (int k = 0; k < 4; k++) {
        uint64_t s = nvn_pace_slot(&q, at[k], 1);
        steps[k] = s - prev, prev = s;
    }
    CHECK(steps[1] == 2 * P && steps[2] == P && steps[3] == P);
}

// ---- present-slot-follow: slot-phase = follow on a made-up clock (frame-pipeline.md#pacing)

// The console's rule as it was written before slot-phase existed (tree 3146598): fixed must give the same slot for
// every present, whatever follow's code does beside it.
static uint64_t slot_before(NvnPace *p, uint64_t now, int interval) {
    if (!interval) return p->phase = now;
    uint64_t want = p->phase + (uint64_t)interval * P;
    if (!p->phase || now >= want + P) {
        if (p->phase) p->phase_restarts++;
        return p->phase = now;
    }
    if (now <= want) return p->phase = want;
    p->late++;
    return p->phase = want + P;
}

static void t_follow(Cpu *c) {
    (void)c;
    const uint64_t target = 5 * MS;
    // the target: the recent cost's p95 plus 2 ms, 2 to 8 ms; unknown (0): 8 ms
    CHECK_EQ(nvn_pace_target(0), 8 * MS);
    CHECK_EQ(nvn_pace_target(1), 2 * MS + 1);
    CHECK_EQ(nvn_pace_target(3 * MS), 5 * MS);
    CHECK_EQ(nvn_pace_target(6 * MS + 1), 8 * MS);
    CHECK_EQ(nvn_pace_target(40 * MS), 8 * MS);
    // the first present: a target after it; interval 0: at once
    NvnPace p = {0};
    uint64_t t0 = 1000 * MS;
    CHECK_EQ(nvn_pace_follow(&p, t0, 1, target, 0), t0 + target);
    // the game presents on its own 60 Hz clock 20 ms before the slot (the phase a fixed clock can leave): each
    // present moves its slot 0.25 ms earlier, then 1/8 of what is left, until the slot is a target after the present;
    // no step between two slots is more than 0.25 ms off the period
    p.phase = t0 + 20 * MS;
    uint64_t prev = p.phase, game = t0;
    int k, steps_off = 0;
    for (k = 1; k <= 200; k++) {
        game += P;
        uint64_t s = nvn_pace_follow(&p, game, 1, target, 0);
        int64_t step = (int64_t)(s - prev) - (int64_t)P;
        if (step < -NVN_FOLLOW_STEP_NS || step > NVN_FOLLOW_STEP_NS) steps_off++;
        if (k <= 50) CHECK_EQ(step, -NVN_FOLLOW_STEP_NS);   // 15 ms too early: the clamp, 50 presents in a row
        prev = s;
    }
    CHECK_EQ(steps_off, 0);
    CHECK(prev - game >= target && prev - game < target + 20000);   // there, within 20 us after 200 presents
    CHECK_EQ(p.late + p.phase_restarts + p.held, 0);
    CHECK(p.moved_earlier >= 50 && p.moved_ns < -14 * (int64_t)MS);
    // the game's present 3 ms later than its clock for good (the slot still ahead): the slot moves later, 3/8 then
    // 0.25 ms clamped, again within 0.25 ms a step
    game += 3 * MS;
    for (k = 0; k < 120; k++) {
        game += P;
        uint64_t s = nvn_pace_follow(&p, game, 1, target, 0);
        int64_t step = (int64_t)(s - prev) - (int64_t)P;
        CHECK(step >= 0 && step <= NVN_FOLLOW_STEP_NS);
        prev = s;
    }
    CHECK(prev - game >= target - 20000 && prev - game <= target + 20000);
    CHECK(p.moved_later > 0);
    // a present late for its slot (the game's slow frame, 9 ms after it): shown a target after the present, which
    // becomes the phase: the picture before stays 9 ms + target longer, not a whole period more
    uint64_t want = prev + P, late_at = want + 9 * MS;
    uint64_t s = nvn_pace_follow(&p, late_at, 1, target, 0);
    CHECK_EQ(s, late_at + target);
    CHECK_EQ(p.late, 1);
    CHECK(s - prev < 2 * P);
    // the next present on the game's clock again: one period after it, on time, already at the target
    CHECK_EQ(nvn_pace_follow(&p, late_at + P, 1, target, 0), s + P);
    // a period late or more: the same, counted as a new phase
    uint64_t far = p.phase + P + P + 4 * MS;
    CHECK_EQ(nvn_pace_follow(&p, far, 1, target, 0), far + target);
    CHECK_EQ(p.phase_restarts, 1);
    // the game had to wait for its texture (the slots pace it): the slot stays on the grid, even far ahead
    prev = p.phase;
    CHECK_EQ(nvn_pace_follow(&p, prev + MS, 1, target, 1), prev + P);
    CHECK_EQ(p.held, 1);
    // interval 2 (30 fps): slots two periods apart, moved 0.25 ms at most a present
    prev = p.phase;
    game = prev - target;   // the present that slot was for
    for (k = 0; k < 10; k++) {
        game += 2 * P - 3 * MS * (k == 0);   // the game's clock 3 ms earlier from here on
        uint64_t s2 = nvn_pace_follow(&p, game, 2, target, 0);
        int64_t step = (int64_t)(s2 - prev) - (int64_t)(2 * P);
        CHECK(step >= -NVN_FOLLOW_STEP_NS && step <= NVN_FOLLOW_STEP_NS);
        CHECK(s2 > game);
        prev = s2;
    }
    CHECK(prev - game < target + 3 * MS);
    CHECK_EQ(nvn_pace_follow(&p, game + 7 * MS, 0, target, 0), game + 7 * MS);   // interval 0: at once
    // fixed is the console's rule bit for bit: a made-up stream of on-time, early, late, very late presents and
    // interval changes gives the same slots and counts as the rule before slot-phase
    NvnPace a = {0}, b = {0};
    uint64_t now = 500 * MS, seed = 12345;
    int same = 1;
    for (k = 0; k < 20000; k++) {
        seed = seed * 6364136223846793005ull + 1442695040888963407ull;
        uint64_t r = seed >> 20;   // 44 bits
        int interval = r % 97 == 0 ? 0 : r % 13 == 0 ? 2 : 1;
        uint64_t extra = r % 7 == 0 ? (r >> 4) % (40 * MS) : (r >> 4) % (2 * MS);   // 1 in 7 up to 40 ms late
        now += (uint64_t)interval * P + extra + (interval ? 0 : MS) - MS;
        same &= slot_before(&a, now, interval) == nvn_pace_slot(&b, now, interval);
    }
    CHECK(same);
    CHECK(a.phase == b.phase && a.late == b.late && a.phase_restarts == b.phase_restarts);
    CHECK(a.late > 100 && a.phase_restarts > 100);   // the stream reached every branch
    CHECK_EQ(b.moved_earlier + b.moved_later + b.held, 0);
}

const SelfTest st_present[] = {
    {"present-mode", NULL, t_present_mode},
    {"present-precise-wait", NULL, t_precise_wait},
    {"present-slots", NULL, t_slots},
    {"present-slot-follow", NULL, t_follow},
    {"present-window-size", NULL, t_window_size},
    {NULL, NULL, NULL},
};
