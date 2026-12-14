// Spatial anti-aliasing of the composed host picture, before it is handed to the window or screenshot reader.
#include <string.h>

#include "base/cfg.h"
#include "base/cfg_hooks.h"
#include "vk_int.h"
#include "smaa/AreaTex.h"
#include "smaa/SearchTex.h"
#include "smaa/programs.h"

enum { EDGE, WEIGHT, BLEND, PASSES };
enum { OFF, LOW, MEDIUM, HIGH };
typedef struct { VkImage img; VkImageView view; VkAlloc alloc; } Surface;
static struct {
    VkDescriptorSetLayout bindings;
    VkPipelineLayout layout;
    VkPipeline edge[3], weight[3], blend;
    VkSampler linear;
    Surface area, search, work[PASSES];
    uint32_t width, height, failed_w, failed_h;
    uint64_t last_job;
    int initialized, available, uploaded;
} smaa;
static int wanted, active;

int vk_smaa_active(void) { return __atomic_load_n(&active, __ATOMIC_RELAXED); }

static void setting(void *ctx, const char *key, const char *value) {
    (void)ctx, (void)key;
    int level = !strcmp(value, "high") ? HIGH : !strcmp(value, "medium") ? MEDIUM : !strcmp(value, "low") ? LOW : OFF;
    __atomic_store_n(&wanted, level, __ATOMIC_RELAXED);
}

int vk_smaa_level(void) { return __atomic_load_n(&wanted, __ATOMIC_RELAXED); }

void vk_smaa_settings(void) {
    setting(NULL, NULL, cfg_choice("smaa"));
    cfg_watch("smaa", setting, NULL);
}

static void release_surface(Surface *surface) {
    vkDestroyImageView(g_vk.dev, surface->view, NULL);
    vkDestroyImage(g_vk.dev, surface->img, NULL);
    vk_mem_free(&surface->alloc);
    *surface = (Surface){0};
}

static int make_view(VkImage image, VkFormat format, VkImageView *view) {
    VkImageViewCreateInfo info = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = image,
        .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = format, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    return vkCreateImageView(g_vk.dev, &info, NULL, view) == VK_SUCCESS;
}

static int make_surface(Surface *surface, uint32_t w, uint32_t h, VkFormat format, VkImageUsageFlags usage) {
    VkImageCreateInfo image = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
        .format = format, .extent = {w, h, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = usage};
    if (vkCreateImage(g_vk.dev, &image, NULL, &surface->img) != VK_SUCCESS) return 0;
    VkMemoryRequirements memory;
    vkGetImageMemoryRequirements(g_vk.dev, surface->img, &memory);
    return vk_mem_alloc(&memory, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &surface->alloc, "SMAA image")
        && vkBindImageMemory(g_vk.dev, surface->img, surface->alloc.mem, surface->alloc.off) == VK_SUCCESS
        && make_view(surface->img, format, &surface->view);
}

static VkPipeline pipeline(const uint32_t *words, size_t bytes) {
    VkShaderModuleCreateInfo module = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = bytes, .pCode = words};
    VkShaderModule shader;
    if (vkCreateShaderModule(g_vk.dev, &module, NULL, &shader) != VK_SUCCESS) return VK_NULL_HANDLE;
    VkComputePipelineCreateInfo info = {.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .layout = smaa.layout,
        .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                  .module = shader, .pName = "main"}};
    VkPipeline result = VK_NULL_HANDLE;
    VkResult status = vkCreateComputePipelines(g_vk.dev, VK_NULL_HANDLE, 1, &info, NULL, &result);
    vkDestroyShaderModule(g_vk.dev, shader, NULL);
    return status == VK_SUCCESS ? result : VK_NULL_HANDLE;
}

static int init(void) {
    VkDescriptorSetLayoutBinding bindings[4];
    for (uint32_t i = 0; i < 4; i++)
        bindings[i] = (VkDescriptorSetLayoutBinding){i, i == 3 ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE :
            VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL};
    VkDescriptorSetLayoutCreateInfo descriptors = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 4, .pBindings = bindings};
    VkPushConstantRange metrics = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 4 * sizeof(float)};
    VkPipelineLayoutCreateInfo layout = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1,
        .pSetLayouts = &smaa.bindings, .pushConstantRangeCount = 1, .pPushConstantRanges = &metrics};
    VkSamplerCreateInfo sampler = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .minFilter = VK_FILTER_LINEAR,
        .magFilter = VK_FILTER_LINEAR, .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE};
    if (vkCreateDescriptorSetLayout(g_vk.dev, &descriptors, NULL, &smaa.bindings) != VK_SUCCESS ||
        vkCreatePipelineLayout(g_vk.dev, &layout, NULL, &smaa.layout) != VK_SUCCESS ||
        vkCreateSampler(g_vk.dev, &sampler, NULL, &smaa.linear) != VK_SUCCESS) return 0;
    VkImageUsageFlags lookup = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (!make_surface(&smaa.area, AREATEX_WIDTH, AREATEX_HEIGHT, VK_FORMAT_R8G8_UNORM, lookup) ||
        !make_surface(&smaa.search, SEARCHTEX_WIDTH, SEARCHTEX_HEIGHT, VK_FORMAT_R8_UNORM, lookup)) return 0;
    const uint32_t *e[] = {edges_low, edges_medium, edges_high}, *w[] = {weights_low, weights_medium, weights_high};
    const size_t es[] = {sizeof edges_low, sizeof edges_medium, sizeof edges_high};
    const size_t ws[] = {sizeof weights_low, sizeof weights_medium, sizeof weights_high};
    for (int i = 0; i < 3; i++) {
        smaa.edge[i] = pipeline(e[i], es[i]);
        smaa.weight[i] = pipeline(w[i], ws[i]);
        if (!smaa.edge[i] || !smaa.weight[i]) return 0;
    }
    smaa.blend = pipeline(blend, sizeof blend);
    return smaa.blend != VK_NULL_HANDLE;
}

static void release_work(void) {
    if (smaa.last_job) vk_sync_wait(smaa.last_job, UINT64_MAX);
    for (int i = 0; i < PASSES; i++) release_surface(&smaa.work[i]);
    smaa.width = smaa.height = 0;
    smaa.last_job = 0;
}

static void start_image(VkCommandBuffer cb, VkImage image) {
    VkImageMemoryBarrier2 barrier = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
        .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, .dstAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = image, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    VkDependencyInfo dep = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = 1,
                            .pImageMemoryBarriers = &barrier};
    vkCmdPipelineBarrier2(cb, &dep);
}

static int workspace(VkCommandBuffer cb, uint32_t w, uint32_t h) {
    if (smaa.width == w && smaa.height == h) return 1;
    if (smaa.failed_w == w && smaa.failed_h == h) return 0;
    release_work();
    for (int i = 0; i < PASSES; i++) {
        VkImageUsageFlags usage = VK_IMAGE_USAGE_STORAGE_BIT | (i == BLEND ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT :
                                                                 VK_IMAGE_USAGE_SAMPLED_BIT);
        if (!make_surface(&smaa.work[i], w, h, VK_FORMAT_R8G8B8A8_UNORM, usage)) {
            release_work();
            smaa.failed_w = w, smaa.failed_h = h;
            rt_log("vk SMAA: cannot allocate %ux%u targets; showing the original frame", w, h);
            return 0;
        }
    }
    for (int i = 0; i < PASSES; i++) start_image(cb, smaa.work[i].img);
    smaa.width = w, smaa.height = h;
    smaa.failed_w = smaa.failed_h = 0;
    return 1;
}

static void lookup(VkCommandBuffer cb, VkJob *job, VkImage image, const void *bytes, size_t size, uint32_t w, uint32_t h) {
    VkBuffer buffer;
    VkDeviceSize offset;
    memcpy(vk_arena_get(job->arena, size, 4, &buffer, &offset), bytes, size);
    start_image(cb, image);
    VkBufferImageCopy copy = {.bufferOffset = offset, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                              .imageExtent = {w, h, 1}};
    vkCmdCopyBufferToImage(cb, buffer, image, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
}

static void dispatch(VkCommandBuffer cb, VkJob *job, int pass, VkPipeline program, const VkImageView inputs[3]) {
    VkDescriptorSet set = vk_job_descriptor_set(job, smaa.bindings);
    VkDescriptorImageInfo images[4];
    VkWriteDescriptorSet writes[4];
    for (uint32_t i = 0; i < 4; i++) {
        images[i] = (VkDescriptorImageInfo){i == 3 ? VK_NULL_HANDLE : smaa.linear,
            i == 3 ? smaa.work[pass].view : inputs[i], VK_IMAGE_LAYOUT_GENERAL};
        writes[i] = (VkWriteDescriptorSet){.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set,
            .dstBinding = i, .descriptorCount = 1, .descriptorType = i == 3 ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE :
            VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &images[i]};
    }
    vkUpdateDescriptorSets(g_vk.dev, 4, writes, 0, NULL);
    float metrics[] = {1.f / smaa.width, 1.f / smaa.height, (float)smaa.width, (float)smaa.height};
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, program);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, smaa.layout, 0, 1, &set, 0, NULL);
    vkCmdPushConstants(cb, smaa.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof metrics, metrics);
    vkCmdDispatch(cb, (smaa.width + 7) / 8, (smaa.height + 7) / 8, 1);
    vk_exec_barrier(cb);
}

// doc: docs/dev/reference/vk-present.md#spatial-anti-aliasing
void vk_smaa_record(VkCommandBuffer cb, VkJob *job, VkImage frame, VkImageView *view, VkFormat format, uint32_t w, uint32_t h) {
    int level = vk_smaa_level();
    if (!level) {
        if (smaa.width) release_work();
        smaa.failed_w = smaa.failed_h = 0;
        if (vk_smaa_active()) __atomic_store_n(&active, OFF, __ATOMIC_RELAXED);
        return;
    }
    if (!smaa.initialized) {
        smaa.initialized = 1;
        smaa.available = init();
        if (!smaa.available) rt_log("vk SMAA: initialization failed; showing the original frame");
    }
    if (!smaa.available || !workspace(cb, w, h)) {
        __atomic_store_n(&active, OFF, __ATOMIC_RELAXED);
        return;
    }
    smaa.last_job = job->seq;
    if (!*view && !make_view(frame, format, view)) {
        smaa.available = 0;
        __atomic_store_n(&active, OFF, __ATOMIC_RELAXED);
        rt_log("vk SMAA: frame view unavailable; showing the original frame");
        return;
    }
    if (!smaa.uploaded) {
        lookup(cb, job, smaa.area.img, areaTexBytes, AREATEX_SIZE, AREATEX_WIDTH, AREATEX_HEIGHT);
        lookup(cb, job, smaa.search.img, searchTexBytes, SEARCHTEX_SIZE, SEARCHTEX_WIDTH, SEARCHTEX_HEIGHT);
        vk_exec_barrier(cb);
        smaa.uploaded = 1;
    }
    if (vk_smaa_active() != level) {
        const char *names[] = {"off", "low", "medium", "high"};
        rt_log("vk SMAA: %s, %ux%u", names[level], w, h);
        __atomic_store_n(&active, level, __ATOMIC_RELAXED);
    }
    const VkImageView edge_in[] = {*view, smaa.area.view, smaa.search.view};
    const VkImageView weight_in[] = {smaa.work[EDGE].view, smaa.area.view, smaa.search.view};
    const VkImageView blend_in[] = {*view, smaa.work[WEIGHT].view, smaa.search.view};
    dispatch(cb, job, EDGE, smaa.edge[level - 1], edge_in);
    dispatch(cb, job, WEIGHT, smaa.weight[level - 1], weight_in);
    dispatch(cb, job, BLEND, smaa.blend, blend_in);
    VkImageSubresourceLayers layer = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    VkOffset3D end = {(int32_t)w, (int32_t)h, 1};
    VkImageBlit back = {layer, {{0}, end}, layer, {{0}, end}};
    vkCmdBlitImage(cb, smaa.work[BLEND].img, VK_IMAGE_LAYOUT_GENERAL, frame, VK_IMAGE_LAYOUT_GENERAL, 1, &back, VK_FILTER_NEAREST);
    vk_exec_barrier(cb);
}

void vk_smaa_stop(void) {
    if (!smaa.initialized) return;
    release_work();
    release_surface(&smaa.area);
    release_surface(&smaa.search);
    for (int i = 0; i < 3; i++) {
        vkDestroyPipeline(g_vk.dev, smaa.edge[i], NULL);
        vkDestroyPipeline(g_vk.dev, smaa.weight[i], NULL);
    }
    vkDestroyPipeline(g_vk.dev, smaa.blend, NULL);
    vkDestroySampler(g_vk.dev, smaa.linear, NULL);
    vkDestroyPipelineLayout(g_vk.dev, smaa.layout, NULL);
    vkDestroyDescriptorSetLayout(g_vk.dev, smaa.bindings, NULL);
    __atomic_store_n(&active, OFF, __ATOMIC_RELAXED);
    memset(&smaa, 0, sizeof smaa);
}
