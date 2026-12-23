// Scratch images and compute pipelines shared by the spatial and temporal passes.
// doc: docs/dev/reference/vk-backend.md#the-scene-producer
#include "vk_post.h"

static struct {
    PlatThread *worker;
    int level, ao, vectors, ready, failed;
} warm;

// doc: docs/dev/reference/vk-pipelines.md#post-processing
static void prepare(void *unused) {
    (void)unused;
    plat_thread_background();
    uint64_t begin = plat_now_ns();
    if (g_vkcfg.prepare_only) {
        for (int i = 1; i <= 3; i++) warm.failed += !vk_smaa_prepare(i, i == 1);
    } else warm.failed += !vk_smaa_prepare(warm.level, warm.ao);
    uint64_t spatial = plat_now_ns();
    if (warm.vectors && !vk_scene_gpu_prepare()) {
        warm.failed++;
        rt_log("vk post: camera program unavailable on this device");
    }
    rt_log("vk post: preparing SMAA %s%d, GTAO %d took %.1f ms, camera %d took %.1f ms in the background",
           g_vkcfg.prepare_only ? "1.." : "", g_vkcfg.prepare_only ? 3 : warm.level, g_vkcfg.prepare_only || warm.ao,
           (spatial - begin) / 1e6, warm.vectors, (plat_now_ns() - spatial) / 1e6);
    __atomic_store_n(&warm.ready, 1, __ATOMIC_RELEASE);
}

int vk_post_ready(void) { return !warm.worker || __atomic_load_n(&warm.ready, __ATOMIC_ACQUIRE); }
int vk_post_failures(void) { return warm.failed; }   // after ready

void vk_post_warm(int vectors) {
    warm.ready = warm.failed = 0;
    warm.level = vk_smaa_level();
    warm.ao = vk_scene_gtao();
    warm.vectors = vectors;
    if (!warm.level && !warm.ao && !vectors) return;
    warm.worker = plat_thread_start(prepare, NULL, 1 << 20, "vk-post");
    if (!warm.worker) {
        warm.failed++;
        rt_log("vk post: no worker available, making programs at first use");
    }
}

// Only replay takes the handles, or shutdown after the last job. Neither thread holds a cache lock here.
void vk_post_join(void) {
    if (!warm.worker) return;
    plat_thread_join(warm.worker);
    warm.worker = NULL;
}

void vk_post_free(VkPostImage *surface) {
    vkDestroyImageView(g_vk.dev, surface->view, NULL);
    vkDestroyImage(g_vk.dev, surface->img, NULL);
    vk_mem_free(&surface->alloc);
    *surface = (VkPostImage){0};
}

static int make_view(VkImage image, VkFormat format, VkImageAspectFlags aspect, VkImageView *view) {
    VkImageViewCreateInfo info = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = image,
        .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = format, .subresourceRange = {aspect, 0, 1, 0, 1}};
    return vkCreateImageView(g_vk.dev, &info, NULL, view) == VK_SUCCESS;
}

int vk_post_view(VkImage image, VkFormat format, VkImageView *view) {
    return make_view(image, format, VK_IMAGE_ASPECT_COLOR_BIT, view);
}

int vk_post_make(VkPostImage *surface, uint32_t w, uint32_t h, VkFormat format, VkImageUsageFlags usage) {
    VkImageAspectFlags aspect = format == VK_FORMAT_D32_SFLOAT ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
    return vk_post_target(surface, (VkExtent2D){w, h}, format, usage, aspect, 0);
}

int vk_post_target(VkPostImage *surface, VkExtent2D size, VkFormat format, VkImageUsageFlags usage,
                   VkImageAspectFlags aspect, VkImageCreateFlags flags) {
    VkImageCreateInfo image = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
        .flags = flags, .format = format, .extent = {size.width, size.height, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = usage};
    if (vkCreateImage(g_vk.dev, &image, NULL, &surface->img) != VK_SUCCESS) return 0;
    VkMemoryRequirements memory;
    vkGetImageMemoryRequirements(g_vk.dev, surface->img, &memory);
    return vk_mem_alloc_image(&memory, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, &surface->alloc, "post-process image")
        && vkBindImageMemory(g_vk.dev, surface->img, surface->alloc.mem, surface->alloc.off) == VK_SUCCESS
        && make_view(surface->img, format, aspect, &surface->view);
}

VkPipeline vk_post_compute(VkPipelineLayout layout, const uint32_t *words, size_t bytes) {
    VkShaderModuleCreateInfo module = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = bytes, .pCode = words};
    VkShaderModule shader;
    if (vkCreateShaderModule(g_vk.dev, &module, NULL, &shader) != VK_SUCCESS) return VK_NULL_HANDLE;
    VkComputePipelineCreateInfo info = {.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .layout = layout,
        .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                  .module = shader, .pName = "main"}};
    VkPipeline result = vk_pipe_post_compute(&info);
    vkDestroyShaderModule(g_vk.dev, shader, NULL);
    return result;
}

void vk_post_start(VkCommandBuffer cb, VkImage image, VkImageAspectFlags aspect) {
    VkImageMemoryBarrier2 barrier = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
        .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, .dstAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = image, .subresourceRange = {aspect, 0, 1, 0, 1}};
    VkDependencyInfo dep = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = 1,
                            .pImageMemoryBarriers = &barrier};
    vkCmdPipelineBarrier2(cb, &dep);
}
