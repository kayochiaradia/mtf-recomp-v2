// Self-tests of how pictures reach the screen, without a GPU or a window:
//   present-mode           the present mode picked for each setting from the modes a surface offers (vk_present_mode.c)
//   present-precise-wait   plat_sleep_until: never early; precise, within 0.2 ms of the deadline
//                          (kernel.md#sleeping-until-a-deadline)
//   present-slots          the window's 60 Hz slots on a made-up clock, the console's late rule (nvn_pace.c)
//   present-slot-follow    slot-phase = follow on a made-up clock: the bounded slide, the late present re-phased, the
//                          30 fps interval, the slot kept on the grid when the game waited; fixed unchanged bit for bit
//   present-slots-at-n     the slots at a match's rate above 60 (a period of 1/N s): the console's rule and follow's
//                          slide as at 60, a period that changes between presents, 1/96 s's rounding (nvn_pace.c)
//   present-slot-rate      the catch-up path by display refreshes only with two or more per picture: at
//                          1/60 s from 120 Hz as before, at 1/120 s only from 240 Hz; a late picture at 120 at 120 Hz
//                          kept on the game's grid (frame-pipeline.md#pacing-above-60)
//   present-acquire        a display that keeps its images: the game goes on, the swapchain made again once after 3 s
//   present-refused        the window's calls refused: tried again, with a new surface where it is lost, ended after 5 s
//   present-submit-retry   a submission refused for want of memory made again, any other error returned at once (vk_submit.c)
//   present-window-size    the window-size setting's values and the drawable area each asks for (vk_window_size.c)
//   present-display-events the monitors' events kept, counted and lost in order (plat_display_events.h), and their lines
// doc: docs/dev/reference/vk-present.md#how-to-test-it
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/latency.h"
#include "base/log.h"
#include "nvn/nvn_pace.h"
#include "nvn/nvn_work.h"
#include "platform/plat_display_events.h"
#include "platform/platform.h"
#include "selftest.h"
#include "vk/vk_backend.h"
#include "vk/vk_int.h"
#include "vk/vk_present_slot.h"
#include "vk/vk_wsi_rule.h"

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
    CHECK_EQ(vk_present_mode_pick(VK_PM_AUTO, PLAT_VRR_UNKNOWN, all, N(all), &why), VK_PRESENT_MODE_MAILBOX_KHR);
    CHECK(why && strstr(why, "auto"));
    CHECK_EQ(vk_present_mode_pick(VK_PM_AUTO, PLAT_VRR_UNKNOWN, no_mailbox, N(no_mailbox), &why), VK_PRESENT_MODE_FIFO_RELAXED_KHR);
    CHECK_EQ(vk_present_mode_pick(VK_PM_AUTO, PLAT_VRR_UNKNOWN, fifo, N(fifo), &why), VK_PRESENT_MODE_FIFO_KHR);
    CHECK_EQ(vk_present_mode_pick(VK_PM_AUTO, PLAT_VRR_UNKNOWN, NULL, 0, &why), VK_PRESENT_MODE_FIFO_KHR);   // none listed: FIFO
    for (int w = VK_PM_AUTO; w <= VK_PM_IMMEDIATE; w++)
        CHECK_EQ(vk_present_mode_pick(w, PLAT_VRR_UNKNOWN, all, N(all), &why), w == VK_PM_AUTO ? VK_PRESENT_MODE_MAILBOX_KHR
                                                                               : vk_present_mode_asked(w));
    CHECK_EQ(vk_present_mode_pick(VK_PM_FIFO, PLAT_VRR_UNKNOWN, fifo, N(fifo), &why), VK_PRESENT_MODE_FIFO_KHR);
    // a mode asked for that the surface lacks: auto's choice, and the why says so
    CHECK_EQ(vk_present_mode_pick(VK_PM_MAILBOX, PLAT_VRR_UNKNOWN, no_mailbox, N(no_mailbox), &why), VK_PRESENT_MODE_FIFO_RELAXED_KHR);
    CHECK(strstr(why, "not offered"));
    CHECK_EQ(vk_present_mode_pick(VK_PM_IMMEDIATE, PLAT_VRR_UNKNOWN, fifo, N(fifo), &why), VK_PRESENT_MODE_FIFO_KHR);
    CHECK_EQ(vk_present_mode_pick(VK_PM_IMMEDIATE, PLAT_VRR_UNKNOWN, no_mailbox, N(no_mailbox), &why), VK_PRESENT_MODE_IMMEDIATE_KHR);
    CHECK_EQ(vk_present_mode_pick(99, PLAT_VRR_UNKNOWN, all, N(all), &why), VK_PRESENT_MODE_MAILBOX_KHR);     // out of range: auto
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
    const VkFormat rgba = VK_FORMAT_R8G8B8A8_UNORM, bgra = VK_FORMAT_B8G8R8A8_UNORM;
    VkExtent2D native = {2560, 1440};
    VkPictureTransfer p = vk_present_transfer(native, native, rgba, rgba);
    CHECK(p.copy && !p.bars && !p.scale);
    CHECK_EQ(p.rect.extent.width, 2560);
    CHECK_EQ(p.rect.extent.height, 1440);
    p = vk_present_transfer(native, native, rgba, bgra);
    CHECK(!p.copy && !p.bars && !p.scale);
    p = vk_present_transfer(native, (VkExtent2D){1280, 720}, rgba, rgba);
    CHECK(!p.copy && !p.bars && p.scale);
    p = vk_present_transfer(native, (VkExtent2D){1024, 768}, rgba, bgra);
    CHECK(!p.copy && p.bars && p.scale);
    CHECK(p.rect.offset.y == 96 && p.rect.extent.height == 576);
    p = vk_present_transfer(native, (VkExtent2D){2561, 1440}, bgra, bgra);
    CHECK(p.copy && p.bars && !p.scale && p.rect.offset.x == 0);   // one uncovered column on the right
    p = vk_present_transfer(native, (VkExtent2D){3440, 1440}, bgra, bgra);
    CHECK(p.copy && p.bars && p.rect.offset.x == 440);
    p = vk_present_transfer(native, (VkExtent2D){1, 1}, rgba, rgba);
    CHECK(p.scale && !p.bars && p.rect.extent.height == 1);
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

// The console's rule as it was written before slot-phase existed (tree 69085c3): fixed must give the same slot for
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

// ---- present-slots-at-n: the slots at N pictures a second (frame-pipeline.md#pacing-above-60)

// The console's rule (slot_before) with any period.
static uint64_t slot_at(NvnPace *p, uint64_t now, int interval, uint64_t per) {
    if (!interval) return p->phase = now;
    uint64_t want = p->phase + (uint64_t)interval * per;
    if (!p->phase || now >= want + per) {
        if (p->phase) p->phase_restarts++;
        return p->phase = now;
    }
    if (now <= want) return p->phase = want;
    p->late++;
    return p->phase = want + per;
}

static void t_slots_at_n(Cpu *c) {
    (void)c;
    static const int rates[] = {80, 90, 96, 120, 144, 240};
    const uint64_t t0 = 1000 * MS, target = 3 * MS;
    for (size_t r = 0; r < sizeof rates / sizeof rates[0]; r++) {
        const uint64_t per = 1000000000ull / (uint64_t)rates[r];
        // fixed: early takes its slot one 1/N after the last; late by less than 1/N the slot after; by 1/N or more
        // a new phase; interval 2 two of them
        NvnPace p = {.period = per};
        CHECK_EQ(nvn_pace_slot(&p, t0, 1), t0);
        CHECK_EQ(nvn_pace_slot(&p, t0 + MS / 4, 1), t0 + per);
        CHECK_EQ(nvn_pace_slot(&p, t0 + per + per / 2, 1), t0 + 2 * per);
        CHECK_EQ(nvn_pace_slot(&p, t0 + 3 * per + per / 2, 1), t0 + 4 * per);
        CHECK_EQ(p.late, 1);
        CHECK_EQ(nvn_pace_slot(&p, t0 + 6 * per + 1, 1), t0 + 6 * per + 1);
        CHECK_EQ(p.phase_restarts, 1);
        CHECK_EQ(nvn_pace_slot(&p, t0 + 6 * per + 2, 2), t0 + 8 * per + 1);
        // the rule at 1/N is the console's at 1/N, present for present, through every branch
        NvnPace a = {.period = per}, b = {0};
        uint64_t now = 500 * MS, seed = 777 + r;
        int same = 1;
        for (int k = 0; k < 5000; k++) {
            seed = seed * 6364136223846793005ull + 1442695040888963407ull;
            uint64_t x = seed >> 20;
            int interval = x % 97 == 0 ? 0 : x % 13 == 0 ? 2 : 1;
            uint64_t extra = x % 7 == 0 ? (x >> 4) % (3 * per) : (x >> 4) % (per / 8);
            now += (uint64_t)interval * per + extra + (interval ? 0 : MS) - per / 16;
            same &= slot_at(&b, now, interval, per) == nvn_pace_slot(&a, now, interval);
        }
        CHECK(same);
        CHECK(a.late == b.late && a.phase_restarts == b.phase_restarts && a.late > 10 && a.phase_restarts > 10);
        // follow: a slot 2 ms past the target slides back by 0.25 ms a present at most, whatever the period, and
        // settles a target after the game's present; no step between slots more than 0.25 ms off 1/N
        NvnPace f = {.period = per};
        uint64_t game = t0, prev = nvn_pace_follow(&f, game, 1, target, 0) + 2 * MS;
        CHECK_EQ(prev, game + target + 2 * MS);
        f.phase = prev;
        int off = 0;
        for (int k = 0; k < 400; k++) {
            game += per;
            uint64_t s = nvn_pace_follow(&f, game, 1, target, 0);
            int64_t step = (int64_t)(s - prev) - (int64_t)per;
            off += step < -NVN_FOLLOW_STEP_NS || step > NVN_FOLLOW_STEP_NS;
            prev = s;
        }
        CHECK_EQ(off, 0);
        CHECK(prev - game + 20000 >= target && prev - game <= target + 20000);
        CHECK_EQ(f.late + f.phase_restarts + f.held, 0);
        // late by half a period: a target after the present, the phase from there
        uint64_t late_at = f.phase + per + per / 2;
        CHECK_EQ(nvn_pace_follow(&f, late_at, 1, target, 0), late_at + target);
        CHECK_EQ(f.late, 1);
    }
    // the period changes between two presents (the match starts): the next slot is one new period after the last
    NvnPace p = {0};
    CHECK_EQ(nvn_pace_slot(&p, t0, 1), t0);
    CHECK_EQ(nvn_pace_slot(&p, t0 + MS, 1), t0 + P);
    p.period = 1000000000ull / 120;
    CHECK_EQ(nvn_pace_slot(&p, t0 + P + MS, 1), t0 + P + 1000000000ull / 120);
    p.period = 0;   // back to 60
    CHECK_EQ(nvn_pace_slot(&p, t0 + P + 9 * MS, 1), t0 + 2 * P + 1000000000ull / 120);
    // 1/96 s is 10416666.67 ns: the slots step a whole 10416666 ns, 64 ns a second short of the display's 96 Hz;
    // a minute on time drifts 3.8 us, far inside a slot's margin
    NvnPace q = {.period = 1000000000ull / 96};
    uint64_t s = nvn_pace_slot(&q, t0, 1);
    for (int k = 1; k <= 96 * 60; k++) s = nvn_pace_slot(&q, t0 + (uint64_t)k * 1000000000ull / 96 - MS, 1);
    CHECK_EQ(s, t0 + 96 * 60 * (1000000000ull / 96));
    CHECK(t0 + 60000000000ull - s < 4000);
    CHECK_EQ(q.late + q.phase_restarts, 0);
}

// A 60 Hz producer, GPU readiness on a host clock, console deadlines on an independent clock.
static void t_provider_slots(Cpu *c) {
    (void)c;
    VkPresentSlot g = {0};
    uint64_t call = 1000 * MS, cost = 6 * MS, console = 17, slot = 0;
    const uint64_t margin = NVN_FOLLOW_MARGIN_NS;
    for (int i = 0; i < 64; i++, call += P) {
        slot = vk_present_slot(&g, 1, console, 1, 60000, call, call + cost, cost);
        CHECK_EQ(slot, call + cost + margin);
        vk_present_slot_issued(&g, slot);
    }
    // One isolated 60 ms GPU hitch. Its first feasible tick is four ticks after its normal one.
    // The producer resumes on the first free tick. Everything after the hitch is at steady latency.
    slot = vk_present_slot(&g, 1, console, 1, 60000, call, call + 60 * MS, cost);
    CHECK_EQ(slot, call + cost + margin + 4 * P);
    CHECK_EQ(g.misses, 1);
    CHECK(g.slack_ns < 0);
    VkPresentSlot pending = g;
    vk_present_slot_issued(&g, slot);
    call += 4 * P;
    for (int i = 0; i < 120; i++) {
        call += P;
        slot = vk_present_slot(&g, 1, console, 1, 60000, call, call + cost, cost);
        CHECK_EQ(slot - call, cost + margin);
        vk_present_slot_issued(&g, slot);
    }

    // The same hitch with an active producer. The newest completed picture can revoke a reservation
    // outside its own budget as soon as the old job completes. A different session is an ordering barrier.
    uint64_t hitch = pending.call_ns, dropped = 0;
    VkSlotCandidate queue[] = {{4, 1}, {2, 1}, {3, 1}};
    CHECK_EQ(vk_present_slot_latest(queue, N(queue), 1, 1, 4, &dropped), 4);
    CHECK_EQ(dropped, 3);
    CHECK_EQ(vk_present_slot_take(&pending, 1, hitch + 3 * P, hitch + 60 * MS, cost), hitch + 4 * P + cost + margin);
    vk_present_slot_issued(&pending, pending.deadline_ns);
    // The following picture cannot meet its bounded slot and the previous issue spacing. It expires.
    CHECK_EQ(vk_present_slot(&pending, 1, console, 1, 60000, hitch + 4 * P, hitch + 4 * P + cost, cost), 0);
    for (int i = 5; i < 120; i++) {
        uint64_t present = hitch + i * P;
        uint64_t at = vk_present_slot(&pending, 1, console, 1, 60000, present, present + cost, cost);
        CHECK_EQ(at - present, cost + margin);
        vk_present_slot_issued(&pending, at);
    }
    CHECK_EQ(pending.misses, 1);
    VkSlotCandidate next[] = {{6, 2}, {7, 1}, {5, 1}};
    CHECK_EQ(vk_present_slot_latest(next, N(next), 4, 1, 4, &dropped), 4);
    CHECK_EQ(vk_present_slot_latest(next, N(next), 4, 1, 7, &dropped), 5);
    CHECK_EQ(dropped, 4);
    // The nominal reserve, at most the jitter margin, trims 0.25 ms after 16 qualifying pictures.
    for (int i = 1; i <= 16; i++) {
        call += P;
        slot = vk_present_slot(&g, 1, console, 1, 60000, call, call + cost - MS, cost - MS);
        CHECK_EQ(g.nominal_ns - call, cost + margin - (i == 16 ? NVN_FOLLOW_STEP_NS : 0));
        if (slot) vk_present_slot_issued(&g, slot);
    }
    // A pause or new session clears the old phase. A late queue lock counts once and cannot shift the grid.
    call += 100 * P;
    slot = vk_present_slot(&g, 2, console, 2, 60000, call, call + cost, cost);
    CHECK_EQ(slot, call + cost + margin);
    CHECK_EQ(g.misses + g.early, 0);
    vk_present_slot_issued(&g, slot + 9 * MS);
    CHECK_EQ(g.misses, 1);
    CHECK_EQ(g.slack_ns, -(int64_t)(9 * MS));
    call += 2 * P;
    CHECK_EQ(vk_present_slot(&g, 2, console, 2, 60000, call, call + cost, cost), slot + 2 * P);
    NvnPace fixed = {0}, before = {0};
    for (int i = 0; i < 20000; i++) {
        int interval = i % 11 == 0 ? 0 : i % 3 == 0 ? 2 : 1;
        call += P + (i % 17 == 0 ? 2 * P : 0);
        console = nvn_pace_slot(&fixed, call, interval);
        CHECK_EQ(vk_present_slot(&g, 0, console, interval, 60000, call, call + cost, cost), slot_before(&before, call, interval));
    }
    CHECK_EQ(vk_present_slot(&g, 3, 0, 1, 60000, call, call + cost, cost), 0);
    CHECK_EQ(g.session, 0);

    // At 165 Hz a 60 Hz game's picture that finishes 1 ms late can still be presented this tick.
    // A late OS issue also leaves a full display refresh before the next picture or its replacement.
    const uint32_t hz_milli = 165000;
    uint64_t refresh = 1000000000000ull / hz_milli;
    call += P;
    uint64_t late = call + cost + margin + MS;
    CHECK_EQ(vk_present_slot(&g, 4, 17, 1, hz_milli, call, late, cost), late);
    vk_present_slot_issued(&g, late + 13 * MS);
    call += P;
    slot = vk_present_slot(&g, 4, 17, 1, hz_milli, call, call + cost, cost);
    CHECK_EQ(slot, late + 13 * MS + refresh);
    CHECK_EQ(vk_present_slot_take(&g, 1, call, call + cost, cost), slot);
    vk_present_slot_issued(&g, slot);
    call += P;
    CHECK_EQ(vk_present_slot(&g, 4, 17, 1, hz_milli, call, call + cost, cost), call + cost + margin);
}

// At high rates partial refresh headroom can absorb a small miss. Equal or slower displays stay on the grid.
static void t_slot_rate(Cpu *c) {
    (void)c;
    static const struct {
        uint64_t period;
        uint32_t mhz;
        int refresh;
    } cases[] = {
        {0, 120000, 1},          {0, 119880, 0},        {0, 60000, 0},         {0, 165000, 1},   // 1/60 s, as before
        {8333333, 0, 0},         {8333333, 100000, 0},  {8333333, 122000, 0},
        {8333333, 120000, 0},    {8333333, 144000, 1},  {8333333, 240000, 1},                    // 120 a second
        {11111111, 144000, 1},   {11111111, 165000, 1}, {12500000, 165000, 1},                   // 90 and 80
    };
    const uint64_t cost = 3 * MS;
    for (uint32_t i = 0; i < N(cases); i++) {
        VkPresentSlot g = {.period_ns = cases[i].period};
        uint64_t call = 1000 * MS;
        vk_present_slot(&g, 1, 17, 1, cases[i].mhz, call, call + cost, cost);
        CHECK_EQ(g.refresh_ns != 0, cases[i].refresh);
    }
    // A 120 fps sequence on a 164.55 Hz display has 2.26 ms of headroom each picture.
    // A 1 ms miss can use that time without moving the next picture or discarding it.
    VkPresentSlot fast = {.period_ns = 8333333};
    uint64_t start_fast = 1000 * MS;
    uint64_t first_fast = vk_present_slot(&fast, 1, 17, 1, 164550, start_fast, start_fast + cost, cost);
    vk_present_slot_issued(&fast, first_fast);
    for (unsigned i = 1; i <= 16; i++) {
        uint64_t call_fast = start_fast + i * fast.period_ns;
        uint64_t target = first_fast + i * fast.period_ns;
        uint64_t ready = (i & 1) ? target + MS : call_fast + cost;
        uint64_t next = vk_present_slot(&fast, 1, 17, 1, 164550, call_fast, ready, cost);
        CHECK_EQ(next, (i & 1) ? ready : target);
        vk_present_slot_issued(&fast, next);
    }
    CHECK_EQ(fast.misses, 8);
    // 30 fps on a 60 or 165 Hz display. A picture ready just 0.5 ms late used to wait another 16.7 ms,
    // then the next picture expired. Keep the original phase and recover on the very next picture.
    const uint32_t displays[] = {60000, 164550};
    for (uint32_t i = 0; i < N(displays); i++) {
        VkPresentSlot grid = {0};
        uint64_t start = 1000 * MS;
        uint64_t first = vk_present_slot(&grid, 1, 17, 2, displays[i], start, start + cost, cost);
        vk_present_slot_issued(&grid, first);
        uint64_t late = first + 2 * P + MS / 2;
        CHECK_EQ(vk_present_slot(&grid, 1, 17, 2, displays[i], start + 2 * P, late, cost), late);
        vk_present_slot_issued(&grid, late);
        CHECK_EQ(vk_present_slot(&grid, 1, 17, 2, displays[i], start + 4 * P, start + 4 * P + cost, cost),
                 first + 4 * P);
        CHECK_EQ(grid.misses, 1);
        // The call moves 17 ms later once. Issue as soon as ready without adding the margin all over again.
        uint64_t moved = start + 6 * P + 17 * MS;
        CHECK_EQ(vk_present_slot(&grid, 1, 17, 2, displays[i], moved, moved + cost, cost), moved + cost);
        vk_present_slot_issued(&grid, moved + cost);
        uint64_t back = start + 8 * P;
        CHECK_EQ(vk_present_slot(&grid, 1, 17, 2, displays[i], back, back + cost, cost),
                 first + 8 * P + NVN_FOLLOW_STEP_NS);
        vk_present_slot(&grid, 1, 17, 2, 0, start + 10 * P, start + 10 * P + cost, cost);
        CHECK_EQ(grid.refresh_ns, 0);
    }
    // 120 a second at 120 Hz: a picture ready a third of a period late waits for the grid's next point, not one refresh
    // after the last issue
    const uint64_t period = 8333333;
    VkPresentSlot g = {.period_ns = period};
    uint64_t call = 1000 * MS, slot = 0;
    for (int i = 0; i < 32; i++, call += period) {
        slot = vk_present_slot(&g, 1, 17, 1, 120000, call, call + cost, cost);
        vk_present_slot_issued(&g, slot);
    }
    uint64_t nominal = g.nominal_ns + period, late = nominal + period / 3;
    slot = vk_present_slot(&g, 1, 17, 1, 120000, call, late, cost);
    CHECK_EQ(slot, nominal + period);
    CHECK_EQ(g.misses, 1);

    // fps21mkw: a cap of 240 on a 165 Hz display, each picture ready in 12 ms. The second
    // grid point is already past and the third is out of bounds. Never starve the display.
    g = (VkPresentSlot){.period_ns = 4166667};
    for (int i = 0; i < 16; i++, call += 12 * MS) {
        late = call + 12 * MS;
        slot = vk_present_slot(&g, 1, 17, 1, 164550, call, late, 12 * MS);
        CHECK_EQ(slot, late);
        vk_present_slot_issued(&g, slot);
    }
}

// ---- the whole present thread on a made-up clock: pick the oldest submitted picture, wait for its work, decide its
// slot, then (as wait_picture does) sleep to it, taking the newest completed picture at each wake. One run is a
// stream of guest presents (call) with the time their GPU work finishes (done, in order on one queue).
enum { SIM_MAX = 2000, SIM_WARMUP = 64, PHASES = 101 };

typedef struct {
    uint64_t call[SIM_MAX], done[SIM_MAX];
    unsigned n;
} SimStream;

typedef struct {
    uint64_t delay[SIM_MAX];   // draw -> flip of each picture shown after the warm-up, in order
    uint64_t at[SIM_MAX];      // its index in the stream
    unsigned shown, replaced, expired;
    uint64_t misses, max_delay;
} SimRun;

static uint64_t sim_rand(uint64_t *seed) {
    *seed = *seed * 6364136223846793005ull + 1442695040888963407ull;
    return *seed >> 33;
}

// cost: base +- spread; every spike_every-th picture (offset 7) costs spike instead; the guest call jitters by +-1 ms.
// A GPU work waits for the one before it (one queue), half a millisecond apart at the least.
static void sim_stream(SimStream *s, unsigned n, uint64_t base, uint64_t spread, uint64_t spike, unsigned every,
                       unsigned hitch_at, uint64_t hitch, uint64_t seed) {
    s->n = n;
    for (unsigned i = 0; i < n; i++) {
        uint64_t jitter = spread ? sim_rand(&seed) % (2 * spread + 1) : spread;
        uint64_t cost = base - spread + jitter;
        if (every && i % every == 7) cost = spike;
        if (hitch && i == hitch_at) cost = hitch;
        s->call[i] = 1000 * MS + i * P + (sim_rand(&seed) % (2 * MS + 1)) - MS;
        s->done[i] = s->call[i] + cost;
        if (i && s->done[i] < s->done[i - 1] + MS / 2) s->done[i] = s->done[i - 1] + MS / 2;
    }
}

static void sim_run(const SimStream *s, int estimate_p95, PlatVrr vrr, SimRun *o) {
    VkPresentSlot grid = {0};
    VkPresentCosts costs = {0};
    uint64_t free_at = 0, base_misses = 0;
    uint64_t last_issue = 0;
    memset(o, 0, sizeof *o);
    for (unsigned i = 0; i < s->n;) {
        uint64_t now = free_at > s->call[i] ? free_at : s->call[i];
        if (now < s->done[i]) now = s->done[i];
        vk_present_cost_sample(&costs, s->done[i] - s->call[i]);
        uint64_t est = estimate_p95 ? costs.p95 : costs.p80;
        int use_grid = vk_present_wait(vrr, VK_PRESENT_MODE_FIFO_KHR, LAT_DISPLAY_SLOT, 1, 0) == VK_WAIT_PROVIDER;
        uint64_t slot = use_grid ? vk_present_slot(&grid, 1, 17, 1, 60000, s->call[i], s->done[i], est) : now;
        if (!slot) {
            if (i >= SIM_WARMUP) o->expired++;
            free_at = now, i++;
            continue;
        }
        while (use_grid) {   // wait_picture
            uint64_t before = now;
            unsigned j = i;
            while (j + 1 < s->n && s->call[j + 1] <= before && s->done[j + 1] <= before) j++;
            if (j != i) {
                for (unsigned k = i + 1; k <= j; k++) vk_present_cost_sample(&costs, s->done[k] - s->call[k]);
                if (i >= SIM_WARMUP) o->replaced += j - i;
                i = j;
                slot = vk_present_slot_take(&grid, 1, s->call[i], s->done[i], estimate_p95 ? costs.p95 : costs.p80);
            } else if (before >= slot) break;
            if (now < slot) now = slot;
        }
        if (use_grid) {
            CHECK(now >= last_issue + P - MS);
            vk_present_slot_issued(&grid, now);
        }
        last_issue = now;
        free_at = now + 300000ull;
        if (i >= SIM_WARMUP) {
            if (!o->shown) base_misses = grid.misses;
            o->at[o->shown] = i;
            o->delay[o->shown++] = now - s->call[i];
            if (now - s->call[i] > o->max_delay) o->max_delay = now - s->call[i];
        }
        i++;
    }
    o->misses = grid.misses - base_misses;
}

static uint64_t sim_percentile(const uint64_t *v, unsigned n, unsigned pct) {
    uint64_t *c = malloc(n * sizeof *c), r;
    memcpy(c, v, n * sizeof *c);
    qsort(c, n, sizeof *c, cmp_u64);
    r = c[(uint64_t)n * pct / 100 < n ? (uint64_t)n * pct / 100 : n - 1];
    free(c);
    return r;
}

// A press is uniform over the tick before the guest reads it, 2 ms before the picture's present call.
static uint64_t sim_press_median(const SimRun *o) {
    static uint64_t all[SIM_MAX * PHASES];
    unsigned n = 0;
    for (unsigned i = 0; i < o->shown; i++)
        for (unsigned j = 0; j < PHASES; j++) all[n++] = o->delay[i] + 2 * MS + j * P / (PHASES - 1);
    return sim_percentile(all, n, 50);
}

static void sim_print(const char *name, const char *estimate, const SimStream *s, const SimRun *o) {
    double seconds = (double)(s->n - SIM_WARMUP) / 60.0;
    rt_say("selftest: %-26s %s draw->flip median %.2f p95 %.2f max %.2f ms, press->flip median %.2f ms; "
           "shown %u replaced %u expired %u misses %llu (%.2f per s)", name, estimate,
           sim_percentile(o->delay, o->shown, 50) / 1e6, sim_percentile(o->delay, o->shown, 95) / 1e6,
           o->max_delay / 1e6, sim_press_median(o) / 1e6, o->shown, o->replaced, o->expired,
           (unsigned long long)o->misses, o->misses / seconds);
}

// Every picture shown leaves no more than one interval and a margin after its GPU work (the bound), and every
// picture is accounted for: shown, replaced by a newer completed one, or expired.
static void sim_check(const SimStream *s, const SimRun *o) {
    CHECK_EQ(o->shown + o->replaced + o->expired, s->n - SIM_WARMUP);
    for (unsigned k = 0; k < o->shown; k++) {
        uint64_t wait = o->delay[k] - (s->done[o->at[k]] - s->call[o->at[k]]);
        CHECK(wait <= P + NVN_FOLLOW_MARGIN_NS);
    }
}

// the largest draw->flip of the pictures shown in [from, to)
static uint64_t sim_max_delay(const SimRun *o, unsigned from, unsigned to) {
    uint64_t m = 0;
    for (unsigned k = 0; k < o->shown; k++)
        if (o->at[k] >= from && o->at[k] < to && o->delay[k] > m) m = o->delay[k];
    return m;
}

// Costs of pictures [from, to) set to cost, the GPU queue chained again.
static void sim_heavy(SimStream *s, unsigned from, unsigned to, uint64_t cost) {
    for (unsigned i = from; i < to; i++) s->done[i] = s->call[i] + cost;
    for (unsigned i = 1; i < s->n; i++)
        if (s->done[i] < s->done[i - 1] + MS / 2) s->done[i] = s->done[i - 1] + MS / 2;
}

// One 60 ms hitch in a steady 6 ms stream, and a burst of five 14 ms frames: lateness never beyond one interval and
// a margin, and the pictures after are at the steady value at once (no ramp, 0.25 ms a picture would be 36 ms).
static void t_slot_recovery(Cpu *c) {
    (void)c;
    static SimStream s;
    static SimRun o;
    sim_stream(&s, 300, 6 * MS, 200000ull, 0, 0, 120, 60 * MS, 9);
    sim_run(&s, 0, PLAT_VRR_OFF, &o);
    sim_check(&s, &o);
    uint64_t steady = sim_max_delay(&o, SIM_WARMUP, 120);
    sim_print("hitch 60 ms in 6 ms", "p80", &s, &o);
    CHECK(steady <= 6 * MS + 200000ull + 2 * NVN_FOLLOW_MARGIN_NS);
    CHECK_EQ(o.misses, 1);
    CHECK_EQ(o.expired, 0);
    CHECK(o.replaced >= 3);                                  // the pictures finished with the hitch: the newest shown
    CHECK(sim_max_delay(&o, 124, s.n) <= steady + MS);       // the first picture after the hitch is at the steady value
    sim_stream(&s, 300, 6 * MS, 200000ull, 0, 0, 0, 0, 10);
    sim_heavy(&s, 120, 125, 14 * MS);
    sim_run(&s, 0, PLAT_VRR_OFF, &o);
    sim_check(&s, &o);
    steady = sim_max_delay(&o, SIM_WARMUP, 120);
    sim_print("five 14 ms frames in 6 ms", "p80", &s, &o);
    CHECK(sim_max_delay(&o, 125, s.n) <= steady + MS);
    CHECK(o.max_delay <= 14 * MS + 200000ull + P + NVN_FOLLOW_MARGIN_NS);
}

// Menu-like and match-like streams: the numbers the docs quote. Steady streams drop nothing.
static void t_slot_latency(Cpu *c) {
    (void)c;
    static SimStream s;
    static SimRun o;
    sim_stream(&s, 600, 2 * MS, 200000ull, 0, 0, 0, 0, 1);
    sim_run(&s, 0, PLAT_VRR_OFF, &o);
    sim_check(&s, &o);
    sim_print("menu 2 ms", "p80", &s, &o);
    CHECK_EQ(o.replaced + o.expired + o.misses, 0);
    CHECK(o.max_delay <= 2 * MS + 200000ull + 2 * NVN_FOLLOW_MARGIN_NS);
    sim_stream(&s, 600, 8 * MS, 500000ull, 0, 0, 0, 0, 2);
    sim_run(&s, 0, PLAT_VRR_OFF, &o);
    sim_check(&s, &o);
    sim_print("match 8 ms", "p80", &s, &o);
    CHECK_EQ(o.replaced + o.expired + o.misses, 0);
    CHECK(sim_percentile(o.delay, o.shown, 50) <= 8 * MS + 3 * NVN_FOLLOW_MARGIN_NS);
    sim_stream(&s, 1200, 8 * MS, 2500000ull, 0, 0, 0, 0, 5);
    sim_run(&s, 0, PLAT_VRR_OFF, &o);
    sim_check(&s, &o);
    sim_print("match 8 +- 2.5 ms", "p80", &s, &o);
    CHECK_EQ(o.replaced + o.expired + o.misses, 0);
    sim_run(&s, 1, PLAT_VRR_OFF, &o);
    sim_print("match 8 +- 2.5 ms", "p95", &s, &o);
    // A 14 ms frame in 64: each is one miss and one repeated picture whatever the estimate (it is rarer than the
    // window), and p80 keeps the 10 ms median. One in 16 is the case for the p95 the console keeps.
    sim_stream(&s, 1200, 8 * MS, 500000ull, 14 * MS, 64, 0, 0, 3);
    sim_run(&s, 0, PLAT_VRR_OFF, &o);
    sim_check(&s, &o);
    sim_print("match 8 ms, 14 ms 1 in 64", "p80", &s, &o);
    CHECK(o.misses <= (s.n - SIM_WARMUP) / 64 + 1);
    CHECK_EQ(o.expired, 0);
    sim_run(&s, 1, PLAT_VRR_OFF, &o);
    sim_print("match 8 ms, 14 ms 1 in 64", "p95", &s, &o);
    sim_stream(&s, 1200, 8 * MS, 500000ull, 14 * MS, 16, 0, 0, 4);
    sim_run(&s, 0, PLAT_VRR_OFF, &o);
    sim_check(&s, &o);
    sim_print("match 8 ms, 14 ms 1 in 16", "p80", &s, &o);
    sim_run(&s, 1, PLAT_VRR_OFF, &o);
    sim_print("match 8 ms, 14 ms 1 in 16", "p95", &s, &o);
}

// A monitor that drops off and comes back, then more events than are kept.
static void t_display_events(Cpu *c) {
    (void)c;
    static PlatDisplayLog l = {.lock = PLAT_MUTEX_INIT};
    const PlatDisplayEvent drop[] = {{1000500000, PLAT_DISPLAY_REMOVED, 0, 0},
                                     {3000000000, PLAT_DISPLAY_ARRIVED, 0, 0},
                                     {3250000000, PLAT_DISPLAY_CHANGED, 2560, 1440}};
    const char *const lines[] = {"desktop: monitor removed at 1000.500 ms", "desktop: monitor arrived at 3000.000 ms",
                                 "desktop: display change 2560x1440 at 3250.000 ms"};
    PlatDisplayEvent e;
    char line[96];
    CHECK(!plat_display_nth(&l, 0, &e));   // nothing yet
    for (uint32_t i = 0; i < N(drop); i++) plat_display_note(&l, drop[i]);
    for (uint32_t i = 0; i < N(drop); i++) {
        CHECK(plat_display_nth(&l, i, &e) && e.ns == drop[i].ns && e.kind == drop[i].kind);
        vk_present_display_event_text(&e, line, sizeof line);
        CHECK(!strcmp(line, lines[i]));
    }
    CHECK(!plat_display_nth(&l, N(drop), &e));   // not happened
    for (uint32_t i = 0; i < PLAT_DISPLAY_KEPT; i++)
        plat_display_note(&l, (PlatDisplayEvent){.ns = 4000000000u + i, .kind = PLAT_DISPLAY_CHANGED});
    CHECK_EQ(l.total, N(drop) + PLAT_DISPLAY_KEPT);
    CHECK(!plat_display_nth(&l, N(drop) - 1, &e));   // its place was taken
    CHECK(plat_display_nth(&l, N(drop), &e) && e.ns == 4000000000u);
    CHECK_EQ(l.count[PLAT_DISPLAY_REMOVED], 1);
    CHECK_EQ(l.count[PLAT_DISPLAY_ARRIVED], 1);
    CHECK_EQ(l.count[PLAT_DISPLAY_CHANGED], 1 + PLAT_DISPLAY_KEPT);
}

// Simulated outputs in the order a running window visits them, including a same-Hz monitor change.
static void t_present_vrr(Cpu *c) {
    (void)c;
    const PlatDisplay displays[] = {
        {"fixed", 165000, 0, 0, PLAT_VRR_OFF}, {"variable", 165000, 48000, 165000, PLAT_VRR_ON},
        {"unknown", 164550, 0, 0, PLAT_VRR_UNKNOWN}, {"fixed", 165000, 0, 0, PLAT_VRR_OFF}};
    const PlatVrr declarations[] = {vk_vrr_parse("auto"), vk_vrr_parse("on"), vk_vrr_parse("off")};
    const VkPresentModeKHR full[] = {VK_PRESENT_MODE_FIFO_KHR, VK_PRESENT_MODE_MAILBOX_KHR,
                                     VK_PRESENT_MODE_IMMEDIATE_KHR, VK_PRESENT_MODE_FIFO_RELAXED_KHR};
    const char *why;
    PlatDisplay previous = {0};
    for (unsigned d = 0; d < N(displays); d++) {
        CHECK(vk_present_display_changed(&previous, &displays[d]));
        previous = displays[d];
        CHECK(!vk_present_display_changed(&previous, &displays[d]));
        for (unsigned j = 0; j < N(declarations); j++) {
            PlatVrr resolved = vk_vrr_resolve(declarations[j], displays[d].vrr);
            CHECK_EQ(resolved, j == 0 ? displays[d].vrr : j == 1 ? PLAT_VRR_ON : PLAT_VRR_OFF);
            for (unsigned n = 1; n <= N(full); n += N(full) - 1) {
                for (int w = VK_PM_AUTO; w <= VK_PM_IMMEDIATE; w++) {
                    VkPresentModeKHR mode = vk_present_mode_pick(w, resolved, full, n, &why);
                    VkPresentModeKHR automatic = resolved == PLAT_VRR_ON ? VK_PRESENT_MODE_FIFO_KHR : VK_PRESENT_MODE_MAILBOX_KHR;
                    CHECK_EQ(mode, n == 1 ? VK_PRESENT_MODE_FIFO_KHR : w == VK_PM_AUTO ? automatic : vk_present_mode_asked(w));
                    CHECK_EQ(vk_present_wait(resolved, mode, LAT_CONSOLE, 1, 0),
                             resolved == PLAT_VRR_ON && mode == VK_PRESENT_MODE_FIFO_KHR ? VK_WAIT_READY : VK_WAIT_CONSOLE);
                    CHECK_EQ(vk_present_wait(resolved, mode, LAT_DISPLAY_SLOT, 1, 0),
                             resolved == PLAT_VRR_ON ? VK_WAIT_READY : VK_WAIT_PROVIDER);
                    CHECK_EQ(vk_present_wait(resolved, mode, LAT_DRIVER_WAIT, 1, 0), VK_WAIT_READY);
                    CHECK_EQ(vk_present_wait(resolved, mode, LAT_DISPLAY_SLOT, 0, 0), VK_WAIT_READY);
                }
            }
        }
    }
    CHECK_EQ(vk_present_wait(PLAT_VRR_ON, VK_PRESENT_MODE_FIFO_KHR, LAT_CONSOLE, 1, 1), VK_WAIT_CONSOLE);
    PlatDisplay changed = previous;
    changed.refresh_mhz = 60000;
    CHECK(vk_present_display_changed(&previous, &changed));
    // Explicit IMMEDIATE unavailable, even though MAILBOX is offered.
    CHECK_EQ(vk_present_mode_pick(VK_PM_IMMEDIATE, PLAT_VRR_ON, full, 2, &why), VK_PRESENT_MODE_FIFO_KHR);
    static SimStream stream;
    static SimRun fixed, variable;
    sim_stream(&stream, 1200, 8 * MS, MS / 2, 14 * MS, 16, 0, 0, 4);
    sim_run(&stream, 0, PLAT_VRR_OFF, &fixed);
    sim_run(&stream, 0, PLAT_VRR_ON, &variable);
    sim_print("VRR A/B fixed", "p80", &stream, &fixed);
    sim_print("VRR A/B declared", "ready", &stream, &variable);
    CHECK_EQ(variable.shown, stream.n - SIM_WARMUP);
    CHECK_EQ(variable.expired + variable.replaced + variable.misses, 0);
    CHECK(fixed.misses > 0 && sim_press_median(&variable) < sim_press_median(&fixed));
    sim_run(&stream, 0, PLAT_VRR_UNKNOWN, &variable);
    CHECK(!memcmp(&fixed, &variable, sizeof fixed));
    // Vary only picture production around the panel range. Measure handoff to WSI;
    // LFC and the physical ceiling belong to the output and cannot be observed here.
    const unsigned rates[] = {40, 48, 60, 166};
    for (unsigned j = 0; j < N(rates); j++) {
        for (unsigned i = 0; i < stream.n; i++) {
            stream.call[i] = 1000 * MS + i * 1000000000ull / rates[j];
            stream.done[i] = stream.call[i] + 2 * MS;
        }
        sim_run(&stream, 0, PLAT_VRR_ON, &variable);
        CHECK_EQ(variable.shown, stream.n - SIM_WARMUP);
        CHECK_EQ(variable.max_delay, 2 * MS);
        CHECK_EQ(variable.misses, 0);
    }
}

enum { LINK_STEPS = 20000 };
static uint64_t link_now;
static uint64_t link_clock(void) { return link_now; }
static uint64_t expected_slots[LINK_STEPS + 1], expected_signals[LINK_STEPS + 1];
static FrameLink worker_link;

typedef struct { FrameLink acquired, picture; uint64_t slot; } LinkHandoff;

static void link_worker(void *arg) {
    LinkHandoff *handoff = arg;
    FrameLink background;
    frame_link_queue_call(&background, 1, link_now);
    worker_link = frame_link_queue(100000, link_now);
    handoff->picture = frame_link_picture(handoff->acquired, handoff->slot);
}

static void link_stream(void) {
    int observe = FRAME_LINK_ON();
    NvnPace pace = {0};
    NvnSync sync = {0};
    uint64_t frame = 0, signal = 0;
    link_now = P;
    if (observe) frame_link_swapchain();
    for (uint64_t i = 1; i <= LINK_STEPS; i++) {
        link_now += P + (i % 131 == 0 ? P : 0);
        if (i == 10001) link_now += 3 * 1000 * MS;   // paused: the virtual clock moves, no logic or draw
        if (observe) {
            // Only the synthetic source outruns real time. Drain outside the simulated schedule.
            while (frame_link_buffered() > 1024) plat_sleep_ns(MS);
            frame_link_event((FrameLinkEvent){.event = "sample", .ns = link_now - MS, .style = 1,
                .sample = i * 4, .buttons = i & 1});
            frame_link_step();
            frame_link_read(0, 1, i * 4, i & 1, link_now);
        }
        if (i % 5 != 0) {
            if (observe) frame_link_draw();
            frame++;
            signal++;
            FrameLink job = {0};
            if (observe) {
                job = frame_link_queue(signal, link_now);
                if (i == 3) frame_link_parts(worker_link, 100000, 1, link_now);   // frame 1 has ended
                frame_link_parts(job, signal, frame % 2 == 0, link_now);
            }
            nvn_sync_fence(&sync, signal);
            uint64_t slot = nvn_pace_slot(&pace, link_now, i % 5 == 1 && i > 1 ? 2 : 1);
            if (observe) {
                FrameLink picture;
                if (i == 1) {
                    LinkHandoff handoff = {.acquired = job, .slot = slot};
                    PlatThread *t = plat_thread_start(link_worker, &handoff, 0, "test link producer");
                    CHECK(t != NULL);
                    if (t) plat_thread_join(t);
                    picture = handoff.picture;
                } else picture = frame_link_picture(job, slot);
                frame_link_flip(picture, signal, slot, frame % 3, frame, 1, link_now, link_now);
                if (i == 9999) {
                    frame_link_swapchain();
                    frame_link_flip(picture, signal, slot, 0, frame, 1, link_now + P, link_now + P);
                }
            }
        } else if (observe) frame_link_skip();
        uint64_t fence_state = sync.fence << 1 | (unsigned)sync.fenced;
        if (observe) {
            CHECK_EQ(expected_slots[i], pace.phase);
            CHECK_EQ(expected_signals[i], fence_state);
        } else {
            expected_slots[i] = pace.phase;
            expected_signals[i] = fence_state;
        }
    }
    if (observe) frame_link_leave();
}

// Inspect the wire format from both producers. Uniqueness and all expected rows are checked per step.
static void check_link_file(FILE *f) {
    enum { STEP = 1, READ = 2, SKIP = 4, DRAW = 8, QUEUE = 16, SUBMIT = 32, PRE = 64, PICTURE = 128, FLIP = 256 };
    static unsigned seen[LINK_STEPS + 1];
    char line[512], event[48];
    unsigned repeat = 0, worker = 0, background = 0, ended = 0, samples = 0;
    int correct = fgets(line, sizeof line, f) != NULL;
    while (fgets(line, sizeof line, f)) {
        unsigned long long ns, step, frame, job, slot, generation, sample, buttons;
        unsigned tid, uncertain, part, pad, style;
        if (sscanf(line, "%47s %llu %u %llu %llu %u %llu %u %llu %llu %u %u %llu %llu", event, &ns, &tid, &step,
                   &frame, &uncertain, &job, &part, &slot, &generation, &pad, &style, &sample, &buttons) != 14) {
            correct = 0;
            break;
        }
        if (!strcmp(event, "end")) { ended++; correct &= sample == 0; continue; }
        if (!strcmp(event, "sample")) {
            samples++;
            correct &= sample == 4ull * samples && buttons == (samples & 1) && !step && !frame;
            continue;
        }
        if (!strcmp(event, "background")) {
            background++;
            correct &= !step && !frame && !uncertain && (job >> 63);
            continue;
        }
        if (job == 100000) {
            correct &= step == 0 && frame == 1 && uncertain && tid != 0;
            worker += !strcmp(event, "queue") || !strcmp(event, "submit-pre") || !strcmp(event, "submit");
            continue;
        }
        if (!step || step > LINK_STEPS) { correct = 0; break; }
        uint64_t id = step - step / 5;
        unsigned bit = 0;
        if (!strcmp(event, "step")) bit = STEP;
        else if (!strcmp(event, "read")) {
            bit = READ;
            correct &= sample == 4 * step && buttons == (step & 1) && !pad && style == 1;
        } else if (!strcmp(event, "skip")) bit = SKIP;
        else if (!strcmp(event, "draw")) bit = DRAW;
        else if (!strcmp(event, "queue")) bit = QUEUE;
        else if (!strcmp(event, "submit-pre")) bit = PRE;
        else if (!strcmp(event, "submit")) { bit = SUBMIT; correct &= part == (id % 2 == 0); }
        else if (!strcmp(event, "picture")) bit = PICTURE;
        else if (!strcmp(event, "flip")) { bit = FLIP; correct &= generation == (step > 10000 ? 2u : 1u); }
        else if (!strcmp(event, "repeat")) { repeat++; correct &= step == 9999 && generation == 2; }
        else if (strcmp(event, "flip-end")) correct = 0;
        correct &= !uncertain && frame == (bit == STEP || bit == READ || bit == SKIP ? 0 : id);
        if (job) correct &= job == id;
        if (slot) correct &= slot == expected_slots[step];
        correct &= !(seen[step] & bit);
        seen[step] |= bit;
    }
    for (unsigned i = 1; i <= LINK_STEPS; i++) {
        unsigned id = i - i / 5;
        unsigned wanted = STEP | READ | (i % 5 ? DRAW | QUEUE | SUBMIT | PICTURE | FLIP | (id % 2 ? 0 : PRE) : SKIP);
        correct &= seen[i] == wanted;
    }
    CHECK(correct);
    CHECK_EQ(repeat, 1);
    CHECK_EQ(worker, 3);
    CHECK_EQ(background, 1);
    CHECK_EQ(ended, 1);
    CHECK_EQ(samples, LINK_STEPS);
}

static void t_frame_link(Cpu *c) {
    (void)c;
    char dir[1024], path[1100];
    CHECK(!FRAME_LINK_ON());
    link_stream();
    if (!st_folder("frame-link", dir, sizeof dir) || !plat_mkdir_p(dir)) { CHECK(0); return; }
    snprintf(path, sizeof path, "%s/trace.tsv", dir);
    if (!frame_link_start(fopen(path, "w"), link_clock)) { CHECK(0); return; }
    link_stream();
    frame_link_finish();
    FILE *f = fopen(path, "r");
    CHECK(f != NULL);
    if (f) { check_link_file(f); fclose(f); }
}

// The display gives an image every `period` (0: none); the game presents every 33 ms unless an acquire holds it.
typedef struct { VkAcquireRule rule; uint64_t now, next, period; int shown, out, remakes; } Shown;

static int shown_in(Shown *d, uint64_t ms) {
    int frames = 0;
    d->shown = d->out = d->remakes = 0;
    for (uint64_t end = d->now + ms * 1000000ull; d->now < end; frames++) {
        uint64_t t0 = d->now, wait = vk_acquire_wait(&d->rule);
        VkResult r = wait ? VK_TIMEOUT : VK_NOT_READY;
        if (d->period && d->next <= t0 + wait) {
            if (d->next > d->now) d->now = d->next;
            d->next = d->now + d->period, d->shown++, r = VK_SUCCESS;
        } else d->now += wait, d->out++;
        d->remakes += (vk_acquire_done(&d->rule, r, t0, d->now) & VK_ACQUIRE_REMAKE) != 0;
        if (d->now < t0 + 33000000ull) d->now = t0 + 33000000ull;
    }
    return frames;
}

// The cases are those of mkw-recomp's test_gfx_acquire.py (MIT, 417543e1).
static void t_acquire(Cpu *c) {
    (void)c;
    Shown d = {.now = 1000000000ull, .period = 8000000};
    CHECK_EQ(shown_in(&d, 9900), 300);
    CHECK_EQ(d.shown, 300);
    d.next = d.now + 150000000ull;   // one slow image leaves out a few pictures only
    CHECK(shown_in(&d, 9900) >= 295 && d.out <= 3 && !d.remakes);
    d.period = 500000000ull;         // one every 500 ms: the game keeps its speed
    CHECK(shown_in(&d, 9900) >= 290 && d.shown >= 18 && !d.remakes);
    d.period = 8000000;
    shown_in(&d, 1000);
    CHECK_EQ(shown_in(&d, 9900), 300);
    CHECK_EQ(d.out, 0);
    d.period = 0;                    // none at all
    CHECK(shown_in(&d, 9900) >= 295 && !d.shown);
    CHECK_EQ(d.remakes, 1);
}

static void t_refused(Cpu *c) {
    (void)c;
    const uint64_t ms = 1000000ull, t = 9000 * ms;
    VkRefusal f = {0};
    CHECK_EQ(vk_refused(&f, VK_ERROR_UNKNOWN, t), VK_REFUSED_AGAIN);
    CHECK_EQ(vk_refused(&f, VK_ERROR_SURFACE_LOST_KHR, t + 16 * ms), VK_REFUSED_SURFACE);
    CHECK_EQ(vk_refused(&f, VK_ERROR_UNKNOWN, t + 1100 * ms), VK_REFUSED_SURFACE);   // a second of it: once
    CHECK_EQ(vk_refused(&f, VK_ERROR_UNKNOWN, t + 1200 * ms), VK_REFUSED_AGAIN);
    for (uint64_t at = 1300; at <= 5000; at += 100) CHECK_EQ(vk_refused(&f, VK_ERROR_UNKNOWN, t + at * ms), VK_REFUSED_AGAIN);
    CHECK_EQ(vk_refused(&f, VK_ERROR_UNKNOWN, t + 5001 * ms), VK_REFUSED_END);
    CHECK_EQ(vk_refused(&f, VK_ERROR_UNKNOWN, t + 9000 * ms), VK_REFUSED_AGAIN);     // another event, later
    CHECK_EQ(vk_refused(&f, VK_ERROR_DEVICE_LOST, t + 9010 * ms), VK_REFUSED_END);
}

static VkResult g_answer;
static int g_refusals, g_submits;
static VKAPI_ATTR VkResult VKAPI_CALL fake_submit(VkQueue q, uint32_t n, const VkSubmitInfo2 *s, VkFence f) {
    (void)q, (void)n, (void)s, (void)f;
    return g_submits++ < g_refusals ? g_answer : VK_SUCCESS;
}

static VkResult submit_with(VkResult answer, int refusals) {
    PFN_vkQueueSubmit2 real = vkQueueSubmit2;
    VkSubmitInfo2 s = {VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
    g_answer = answer, g_refusals = refusals, g_submits = 0;
    vkQueueSubmit2 = fake_submit;
    VkResult r = vk_submit(VK_NULL_HANDLE, &s, VK_NULL_HANDLE);
    vkQueueSubmit2 = real;
    return r;
}

static void t_submit_retry(Cpu *c) {
    (void)c;
    CHECK_EQ(submit_with(VK_SUCCESS, 0), VK_SUCCESS);
    CHECK_EQ(g_submits, 1);
    CHECK_EQ(submit_with(VK_ERROR_OUT_OF_DEVICE_MEMORY, 3), VK_SUCCESS);
    CHECK_EQ(g_submits, 4);
    CHECK_EQ(submit_with(VK_ERROR_OUT_OF_HOST_MEMORY, 2), VK_SUCCESS);
    CHECK_EQ(submit_with(VK_ERROR_DEVICE_LOST, 9), VK_ERROR_DEVICE_LOST);
    CHECK_EQ(g_submits, 1);
}

const SelfTest st_present[] = {
    {"present-acquire", NULL, t_acquire},
    {"present-refused", NULL, t_refused},
    {"present-submit-retry", NULL, t_submit_retry},
    {"present-frame-link", NULL, t_frame_link},
    {"present-vrr", NULL, t_present_vrr},
    {"present-display-events", NULL, t_display_events},
    {"present-mode", NULL, t_present_mode},
    {"present-precise-wait", NULL, t_precise_wait},
    {"present-slots", NULL, t_slots},
    {"present-slots-at-n", NULL, t_slots_at_n},
    {"present-slot-latency", NULL, t_slot_latency},
    {"present-slot-recovery", NULL, t_slot_recovery},
    {"present-provider-slots", NULL, t_provider_slots},
    {"present-slot-rate", NULL, t_slot_rate},
    {"present-slot-follow", NULL, t_follow},
    {"present-window-size", NULL, t_window_size},
    {NULL, NULL, NULL},
};
