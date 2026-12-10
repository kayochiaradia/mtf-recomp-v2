// The present-mode setting: which VkPresentModeKHR the swapchain is made with, and why (vk_present.c logs it).
// doc: docs/dev/reference/vk-present.md#present-mode
//
// The game paces itself to its 60 Hz slots (nvn_window.c); the present mode only decides how a picture handed over at
// its slot meets the monitor's refresh. The default is fifo (V-Sync, the console's display; docs/research/
// present-modes.md#what-v2-measured). auto: MAILBOX where the surface offers it (the newest picture at each refresh:
// no tearing, no queue, no second wait on the monitor's clock), else FIFO_RELAXED (a picture late for a refresh is
// shown at once instead of a refresh later), else FIFO (every surface has it). A mode asked for that the surface lacks
// falls back to auto's choice; vk_present.c warns. docs/research/present-modes.md says why the references choose
// MAILBOX.
#include <string.h>

#include "base/log.h"
#include "vk_int.h"

static const char *const WANT[] = {"auto", "fifo", "mailbox", "immediate"};

int vk_present_mode_parse(const char *value) {
    for (int i = 0; i < (int)(sizeof WANT / sizeof *WANT); i++)
        if (value && !strcmp(value, WANT[i])) return i;
    static int said;
    if (!__atomic_exchange_n(&said, 1, __ATOMIC_RELAXED))
        rt_say("vk present: present-mode \"%s\" is not auto, fifo, mailbox or immediate: fifo (the default) is used", value ? value : "");
    return VK_PM_FIFO;
}

const char *vk_present_want_name(int want) { return want >= VK_PM_AUTO && want <= VK_PM_IMMEDIATE ? WANT[want] : "auto"; }

const char *vk_present_mode_name(VkPresentModeKHR m) {
    switch (m) {
    case VK_PRESENT_MODE_FIFO_KHR: return "FIFO";
    case VK_PRESENT_MODE_FIFO_RELAXED_KHR: return "FIFO_RELAXED";
    case VK_PRESENT_MODE_MAILBOX_KHR: return "MAILBOX";
    case VK_PRESENT_MODE_IMMEDIATE_KHR: return "IMMEDIATE";
    default: return "other";
    }
}

static int offers(const VkPresentModeKHR *offered, uint32_t n, VkPresentModeKHR m) {
    for (uint32_t i = 0; i < n; i++)
        if (offered[i] == m) return 1;
    return 0;
}

VkPresentModeKHR vk_present_mode_asked(int want) {
    switch (want) {
    case VK_PM_FIFO: return VK_PRESENT_MODE_FIFO_KHR;
    case VK_PM_MAILBOX: return VK_PRESENT_MODE_MAILBOX_KHR;
    case VK_PM_IMMEDIATE: return VK_PRESENT_MODE_IMMEDIATE_KHR;
    default: return VK_PRESENT_MODE_MAX_ENUM_KHR;   // auto: no one mode
    }
}

VkPresentModeKHR vk_present_mode_pick(int want, const VkPresentModeKHR *offered, uint32_t n, const char **why) {
    VkPresentModeKHR asked = vk_present_mode_asked(want);
    if (asked == VK_PRESENT_MODE_FIFO_KHR) {   // every surface has FIFO (the Vulkan specification)
        *why = "asked for: each picture waits in a queue for a refresh (V-Sync)";
        return asked;
    }
    if (asked != VK_PRESENT_MODE_MAX_ENUM_KHR && offers(offered, n, asked)) {
        *why = asked == VK_PRESENT_MODE_MAILBOX_KHR ? "asked for: the newest picture at each refresh"
                                                    : "asked for: each picture at once, which may tear";
        return asked;
    }
    int fell = asked != VK_PRESENT_MODE_MAX_ENUM_KHR;   // a mode this surface lacks: auto's choice instead
    if (offers(offered, n, VK_PRESENT_MODE_MAILBOX_KHR)) {
        *why = fell ? "not offered here; auto's choice: the newest picture at each refresh"
                    : "auto: the newest picture at each refresh, no tearing, no queue";
        return VK_PRESENT_MODE_MAILBOX_KHR;
    }
    if (offers(offered, n, VK_PRESENT_MODE_FIFO_RELAXED_KHR)) {
        *why = fell ? "not offered here; auto's choice without MAILBOX: a late picture is shown at once"
                    : "auto: no MAILBOX on this surface; a picture late for a refresh is shown at once";
        return VK_PRESENT_MODE_FIFO_RELAXED_KHR;
    }
    *why = fell ? "not offered here; auto's choice without MAILBOX or FIFO_RELAXED: FIFO"
                : "auto: no MAILBOX or FIFO_RELAXED on this surface: FIFO, which every surface has";
    return VK_PRESENT_MODE_FIFO_KHR;
}
