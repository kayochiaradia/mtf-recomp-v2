// The graphics queue lock protects submitted. Only vk-present updates presented. A Reflex submit ID must not
// decrease on its queue and a present ID must
// increase on its swapchain (VkLatencySubmissionPresentIdNV, VkPresentIdKHR), so each keeps its last value.
// doc: docs/dev/reference/latency.md#marker-placement
#include "vk_latency.h"

static uint64_t submitted, presented;

void vk_latency_reset(void) { submitted = presented = 0; }

int vk_latency_fresh(FrameLink link, uint64_t last) { return !link.uncertain && link.latency && link.frame > last; }

static int eligible(FrameLink link) {
    return !link.uncertain && link.latency && link.latency == latency_session() &&
           latency_provider() == &vk_reflex;
}

void vk_latency_submit(VkQueue queue, FrameLink link, VkSubmitInfo2 *sub, VkFence fence) {
    VkLatencySubmissionPresentIdNV tag = {VK_STRUCTURE_TYPE_LATENCY_SUBMISSION_PRESENT_ID_NV, sub->pNext};
    int tagged = eligible(link) && link.frame >= submitted;
    if (tagged) {
        tag.presentID = link.frame;
        submitted = link.frame;
        sub->pNext = &tag;
    }
    VK_CHECK(vkQueueSubmit2(queue, 1, sub, fence));
    if (tagged) sub->pNext = tag.pNext;
}

VkResult vk_latency_present(FrameLink link, VkPresentInfoKHR *info) {
    VkPresentIdKHR id = {VK_STRUCTURE_TYPE_PRESENT_ID_KHR, info->pNext, 1, &link.frame};
    int fresh = vk_latency_fresh(link, presented);
    int marked = fresh && latency_mark(link.latency, LAT_PRESENT_START, link.frame);
    if (marked) {
        presented = link.frame;
        if (latency_provider() == &vk_reflex) info->pNext = &id;
    }
    VkResult result = vkQueuePresentKHR(g_vk.present_queue, info);
    if (marked) latency_mark(link.latency, LAT_PRESENT_END, link.frame);
    info->pNext = id.pNext;
    return result;
}
