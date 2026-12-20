// Scratch images and compute pipelines shared by the spatial and temporal passes.
// doc: docs/dev/reference/vk-backend.md#the-scene-producer
#pragma once
#include "vk_int.h"

typedef struct { VkImage img; VkImageView view; VkAlloc alloc; } VkPostImage;
// The replay thread acquires the prepared resources once, on first use or at shutdown.
void vk_post_warm(int vectors);
int vk_post_failures(void);
int vk_post_ready(void);   // queried only during startup, before the first join
void vk_post_join(void);
int vk_smaa_prepare(int level, int ao);
int vk_scene_gpu_prepare(void);
void vk_post_free(VkPostImage *surface);
int vk_post_view(VkImage image, VkFormat format, VkImageView *view);
int vk_post_target(VkPostImage *surface, VkExtent2D size, VkFormat format, VkImageUsageFlags usage,
                   VkImageAspectFlags aspect, VkImageCreateFlags flags);
int vk_post_make(VkPostImage *surface, uint32_t w, uint32_t h, VkFormat format, VkImageUsageFlags usage);
VkPipeline vk_post_compute(VkPipelineLayout layout, const uint32_t *words, size_t bytes);
void vk_post_start(VkCommandBuffer cb, VkImage image, VkImageAspectFlags aspect);
