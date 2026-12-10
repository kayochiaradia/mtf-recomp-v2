// Self-tests of how pictures reach the screen, without a GPU or a window:
//   present-mode           the present mode picked for each setting from the modes a surface offers (vk_present_mode.c)
//   present-precise-wait   plat_sleep_until: never early; precise, within 0.2 ms of the deadline
//                          (kernel.md#sleeping-until-a-deadline)
//   present-late-frame     the window's 60 Hz slots on a made-up clock under both late-frame rules (nvn_pace.c)
//   present-low-latency    the acquire's budget from made-up frames (nvn_pace.c, mkw-recomp's frame_jit rule)
// doc: docs/dev/reference/vk-present.md#how-to-test-it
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
    CHECK_EQ(vk_present_mode_parse("vsync"), VK_PM_AUTO);
    CHECK(!strcmp(vk_present_want_name(VK_PM_MAILBOX), "mailbox"));
    CHECK(!strcmp(vk_present_mode_name(VK_PRESENT_MODE_FIFO_RELAXED_KHR), "FIFO_RELAXED"));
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

// ---- late-frame: the slot arithmetic on a made-up clock (ms in ns), the console's rule and the PC's
#define MS 1000000ull
#define P NVN_PERIOD_NS
static void t_late_frame(Cpu *c) {
    (void)c;
    for (int rule = NVN_LATE_NOW; rule <= NVN_LATE_SLOT; rule++) {
        NvnPace p = {0};
        uint64_t t0 = 1000 * MS;
        CHECK_EQ(nvn_pace_slot(&p, t0, 1, rule), t0);                    // the first present: shown at once
        CHECK_EQ(nvn_pace_slot(&p, t0 + 5 * MS, 1, rule), t0 + P);       // early: its slot
        CHECK_EQ(nvn_pace_slot(&p, t0 + P + 3 * MS, 1, rule), t0 + 2 * P);
        // late by 5 ms (less than a period) for the slot t0 + 3P
        uint64_t s = nvn_pace_slot(&p, t0 + 3 * P + 5 * MS, 1, rule);
        CHECK_EQ(p.late, 1);
        if (rule == NVN_LATE_SLOT) {
            CHECK_EQ(s, t0 + 4 * P);                                     // the next slot: the picture before shows 33 ms
            CHECK_EQ(nvn_pace_slot(&p, t0 + 4 * P - MS, 1, rule), t0 + 5 * P);
        } else {
            CHECK_EQ(s, t0 + 3 * P + 5 * MS);                            // at once: 21.7 ms after the one before
            CHECK_EQ(nvn_pace_slot(&p, t0 + 3 * P + 9 * MS, 1, rule), t0 + 4 * P);   // the phase kept
        }
        CHECK_EQ(p.phase_restarts, 0);
        // a period late or more: a new phase in both rules
        uint64_t last = p.phase;
        CHECK_EQ(nvn_pace_slot(&p, last + 2 * P + 2 * MS, 1, rule), last + 2 * P + 2 * MS);
        CHECK_EQ(p.phase_restarts, 1);
        CHECK_EQ(nvn_pace_slot(&p, last + 2 * P + 4 * MS, 1, rule), last + 3 * P + 2 * MS);
        // interval 2 (30 Hz) and interval 0 (at once)
        last = p.phase;
        CHECK_EQ(nvn_pace_slot(&p, last + MS, 2, rule), last + 2 * P);
        CHECK_EQ(nvn_pace_slot(&p, last + 2 * P + 7 * MS, 0, rule), last + 2 * P + 7 * MS);
    }
    // the same late stream under both rules: how long each picture stays (the slot steps), one late frame
    uint64_t steps[2][4];
    for (int rule = NVN_LATE_NOW; rule <= NVN_LATE_SLOT; rule++) {
        NvnPace p = {0};
        uint64_t prev = nvn_pace_slot(&p, 100 * MS, 1, rule);
        const uint64_t at[4] = {100 * MS + P - MS, 100 * MS + 2 * P + 6 * MS, 100 * MS + 3 * P - 2 * MS,
                                100 * MS + 4 * P - 2 * MS};
        for (int k = 0; k < 4; k++) {
            uint64_t s = nvn_pace_slot(&p, at[k], 1, rule);
            steps[rule][k] = s - prev, prev = s;
        }
    }
    CHECK(steps[NVN_LATE_SLOT][1] == 2 * P && steps[NVN_LATE_SLOT][2] == P);              // held 33 ms
    CHECK(steps[NVN_LATE_NOW][1] == P + 6 * MS && steps[NVN_LATE_NOW][2] == P - 6 * MS);   // 22.7 then 10.7 ms
    CHECK(steps[NVN_LATE_NOW][3] == P && steps[NVN_LATE_SLOT][3] == P);
}

// ---- low-latency: the budget from made-up frames (mkw-recomp's frame_jit rule)
static void t_low_latency(Cpu *c) {
    (void)c;
    static NvnJit j;   // zeroed: a ready lock
    uint64_t slot = 5000 * MS;
    for (int k = 0; k < NVN_JIT_WORKS - 1; k++, slot += P) {
        nvn_jit_present(&j, slot, slot - 12 * MS);   // acquired 12 ms before the slot
        nvn_jit_done(&j, slot, slot - 3 * MS);       // GPU done 3 ms before it: 9 ms of work
    }
    CHECK_EQ(nvn_jit_budget(&j), 0);                // 31 frames: no budget yet, the acquire is not delayed
    CHECK_EQ(nvn_jit_start(&j, slot + P), 0);
    nvn_jit_present(&j, slot, slot - 12 * MS);
    nvn_jit_done(&j, slot, slot - 3 * MS);
    CHECK_EQ(nvn_jit_budget(&j), (int64_t)(9 * MS) + NVN_JIT_MARGIN_NS);
    CHECK_EQ(nvn_jit_start(&j, slot + P), slot + P - 9 * MS - (uint64_t)NVN_JIT_MARGIN_NS);
    // four slow frames (20 ms of work, done after their slot) of 32: the 90th percentile takes the slow one
    for (int k = 0; k < 4; k++) {
        slot += P;
        nvn_jit_present(&j, slot, slot - 12 * MS);
        nvn_jit_done(&j, slot, slot + 8 * MS);
    }
    CHECK_EQ(nvn_jit_budget(&j), (int64_t)(20 * MS) + NVN_JIT_MARGIN_NS);
    CHECK_EQ(j.late_all, 4);
    nvn_jit_done(&j, slot + 77 * P, slot);           // a slot nobody presented: counted, no work
    CHECK_EQ(j.frames_all, NVN_JIT_WORKS + 5);
    CHECK_EQ(nvn_jit_start(&j, 0), 0);               // no slot yet
}

const SelfTest st_present[] = {
    {"present-mode", NULL, t_present_mode},
    {"present-precise-wait", NULL, t_precise_wait},
    {"present-late-frame", NULL, t_late_frame},
    {"present-low-latency", NULL, t_low_latency},
    {NULL, NULL, NULL},
};
