// AMD Anti-Lag 2 uses the first pad read and the real WSI present. Zero leaves its FPS limiter disabled.
#include "vk_latency.h"

static int mode(int on, int boost) {
    (void)boost;
    VkAntiLagDataAMD data = {VK_STRUCTURE_TYPE_ANTI_LAG_DATA_AMD, NULL,
                             on ? VK_ANTI_LAG_MODE_ON_AMD : VK_ANTI_LAG_MODE_OFF_AMD};
    vkAntiLagUpdateAMD(g_vk.dev, &data);
    return 1;
}

static void mark(LatencyMarker event, uint64_t frame) {
    if (event != LAT_INPUT && event != LAT_PRESENT_START) return;
    VkAntiLagPresentationInfoAMD stage = {VK_STRUCTURE_TYPE_ANTI_LAG_PRESENTATION_INFO_AMD, NULL,
        event == LAT_INPUT ? VK_ANTI_LAG_STAGE_INPUT_AMD : VK_ANTI_LAG_STAGE_PRESENT_AMD, frame};
    VkAntiLagDataAMD data = {VK_STRUCTURE_TYPE_ANTI_LAG_DATA_AMD, NULL, VK_ANTI_LAG_MODE_ON_AMD, 0, &stage};
    vkAntiLagUpdateAMD(g_vk.dev, &data);
}

const LatencyProvider vk_anti_lag = {"Anti-Lag 2", 0, mode, NULL, mark};
