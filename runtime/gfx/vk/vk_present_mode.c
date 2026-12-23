// Select the swapchain mode and the host wait for the window's display.
// FIFO is the default. Automatic and unavailable modes prefer FIFO on a variable display,
// or MAILBOX, FIFO_RELAXED, FIFO in that order on a fixed or unknown display.
// doc: docs/dev/reference/vk-present.md#variable-refresh
#include <stdio.h>
#include <string.h>

#include "base/latency.h"
#include "base/log.h"
#include "vk_int.h"

PlatVrr vk_vrr_parse(const char *value) {
    if (value && !strcmp(value, "on")) return PLAT_VRR_ON;
    if (value && !strcmp(value, "off")) return PLAT_VRR_OFF;
    if (value && strcmp(value, "auto")) rt_say("vk present: invalid vrr '%s', using auto", value);
    return PLAT_VRR_UNKNOWN;
}

// A move can keep exactly the same refresh rate, and a mode change can keep the same output.
int vk_present_display_changed(const PlatDisplay *a, const PlatDisplay *b) {
    return a->vrr != b->vrr || a->refresh_mhz != b->refresh_mhz || a->min_mhz != b->min_mhz ||
           a->max_mhz != b->max_mhz || strcmp(a->name, b->name);
}

void vk_present_display_event_text(const PlatDisplayEvent *e, char *out, size_t cap) {
    char what[48] = "monitor removed";
    if (e->kind == PLAT_DISPLAY_ARRIVED) snprintf(what, sizeof what, "monitor arrived");
    else if (e->kind == PLAT_DISPLAY_CHANGED) snprintf(what, sizeof what, "display change %dx%d", e->width, e->height);
    snprintf(out, cap, "desktop: %s at %.3f ms", what, e->ns / 1e6);   // shown_ms's clock in <log>-vk-frames.tsv
}

// doc: docs/dev/reference/vk-present.md#variable-refresh
PlatVrr vk_vrr_resolve(PlatVrr declaration, PlatVrr detected) {
    return declaration == PLAT_VRR_UNKNOWN ? detected : declaration;
}

// doc: docs/dev/reference/vk-present.md#variable-refresh
VkPictureWait vk_present_wait(PlatVrr vrr, VkPresentModeKHR mode, int paced, int timed, int replay) {
    if (replay) return VK_WAIT_CONSOLE;
    if (paced == LAT_DISPLAY_SLOT && timed && vrr != PLAT_VRR_ON) return VK_WAIT_PROVIDER;
    if (paced || (vrr == PLAT_VRR_ON && mode == VK_PRESENT_MODE_FIFO_KHR)) return VK_WAIT_READY;
    return VK_WAIT_CONSOLE;
}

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

VkPresentModeKHR vk_present_mode_pick(int want, PlatVrr vrr, const VkPresentModeKHR *offered, uint32_t n, const char **why) {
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
    if (vrr == PLAT_VRR_ON) {
        *why = fell ? "not offered here; FIFO for variable refresh" : "auto: FIFO for variable refresh";
        return VK_PRESENT_MODE_FIFO_KHR;
    }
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
