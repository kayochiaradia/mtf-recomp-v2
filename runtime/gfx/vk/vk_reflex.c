// VK_NV_low_latency2 revision 3. The presenter changes swap only after retiring the published provider.
#include "vk_latency.h"

static VkSwapchainKHR swap;
static VkSemaphore timeline;
static unsigned sleep_due;
static uint64_t reported;

int vk_reflex_surface(VkSurfaceKHR surface, VkPresentModeKHR mode) {
    if (!vkGetPhysicalDeviceSurfaceCapabilities2KHR || !vkSetLatencySleepModeNV || !vkLatencySleepNV ||
        !vkSetLatencyMarkerNV) return 0;
    VkPresentModeKHR modes[32];
    VkLatencySurfaceCapabilitiesNV latency = {VK_STRUCTURE_TYPE_LATENCY_SURFACE_CAPABILITIES_NV, NULL, 32, modes};
    VkSurfaceCapabilities2KHR caps = {VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_2_KHR, &latency};
    VkPhysicalDeviceSurfaceInfo2KHR info = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SURFACE_INFO_2_KHR, NULL, surface};
    if (vkGetPhysicalDeviceSurfaceCapabilities2KHR(g_vk.pd, &info, &caps) != VK_SUCCESS) return 0;
    for (uint32_t i = 0; i < latency.presentModeCount; i++) if (modes[i] == mode) return 1;
    return 0;
}

int vk_reflex_attach(VkSwapchainKHR chain) {
    swap = chain;
    if (timeline) return 1;
    VkSemaphoreTypeCreateInfo type = {VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, NULL, VK_SEMAPHORE_TYPE_TIMELINE};
    VkSemaphoreCreateInfo info = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &type};
    return vkCreateSemaphore(g_vk.dev, &info, NULL, &timeline) == VK_SUCCESS;
}

void vk_reflex_stop(void) {
    if (timeline) vkDestroySemaphore(g_vk.dev, timeline, NULL);
    timeline = VK_NULL_HANDLE;
    swap = VK_NULL_HANDLE;
    reported = 0;
}

static int mode(int on, int boost) {
    VkLatencySleepModeInfoNV info = {VK_STRUCTURE_TYPE_LATENCY_SLEEP_MODE_INFO_NV, NULL, on, boost, 0};
    __atomic_store_n(&sleep_due, 1, __ATOMIC_RELEASE);
    return vkSetLatencySleepModeNV(g_vk.dev, swap, &info) == VK_SUCCESS;
}

static int sleep_until_ready(uint64_t frame) {
    if (!__atomic_exchange_n(&sleep_due, 0, __ATOMIC_ACQ_REL)) return 0;
    VkLatencySleepInfoNV sleep = {VK_STRUCTURE_TYPE_LATENCY_SLEEP_INFO_NV, NULL, timeline, frame};
    VkResult r = vkLatencySleepNV(g_vk.dev, swap, &sleep);
    VkSemaphoreWaitInfo wait = {VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, NULL, 0, 1, &timeline, &frame};
    if (r == VK_SUCCESS) r = vkWaitSemaphores(g_vk.dev, &wait, 100000000);
    if (r == VK_SUCCESS) return 1;
    rt_say("Reflex: sleep failed (%s); using own pacing", vk_result_name(r));
    return -1;
}

static void timings(void) {
    if (!FRAME_LINK_ON() || !vkGetLatencyTimingsNV) return;
    VkLatencyTimingsFrameReportNV times[64] = {0};
    for (unsigned i = 0; i < 64; i++) times[i].sType = VK_STRUCTURE_TYPE_LATENCY_TIMINGS_FRAME_REPORT_NV;
    VkGetLatencyMarkerInfoNV info = {VK_STRUCTURE_TYPE_GET_LATENCY_MARKER_INFO_NV, NULL, 64, times};
    vkGetLatencyTimingsNV(g_vk.dev, swap, &info);
    for (unsigned i = 0; i < info.timingCount; i++) {
        const VkLatencyTimingsFrameReportNV *t = &times[i];
        if (t->presentID <= reported) continue;
        reported = t->presentID;
        rt_log("Reflex: frame %llu GPU start/end %llu/%llu us, driver start/end %llu/%llu us",
               (unsigned long long)t->presentID, (unsigned long long)t->gpuRenderStartTimeUs,
               (unsigned long long)t->gpuRenderEndTimeUs, (unsigned long long)t->driverStartTimeUs,
               (unsigned long long)t->driverEndTimeUs);
    }
}

static void mark(LatencyMarker event, uint64_t frame) {
    static const VkLatencyMarkerNV markers[] = {VK_LATENCY_MARKER_SIMULATION_START_NV,
        VK_LATENCY_MARKER_SIMULATION_END_NV, VK_LATENCY_MARKER_INPUT_SAMPLE_NV, VK_LATENCY_MARKER_RENDERSUBMIT_START_NV,
        VK_LATENCY_MARKER_RENDERSUBMIT_END_NV, VK_LATENCY_MARKER_PRESENT_START_NV, VK_LATENCY_MARKER_PRESENT_END_NV};
    VkSetLatencyMarkerInfoNV info = {VK_STRUCTURE_TYPE_SET_LATENCY_MARKER_INFO_NV, NULL, frame, markers[event]};
    vkSetLatencyMarkerNV(g_vk.dev, swap, &info);
    if (event == LAT_PRESENT_END) {
        __atomic_store_n(&sleep_due, 1, __ATOMIC_RELEASE);
        if (!(frame % 32)) timings();
    }
}

const LatencyProvider vk_reflex = {"Reflex", 1, mode, sleep_until_ready, mark};
