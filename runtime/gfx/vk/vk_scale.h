// Only the proven main G-buffer and its light/depth readers use reduced images.
// doc: docs/dev/reference/vk-backend.md#the-scene-producer
#pragma once
#include "vk_scene.h"

int vk_scale_camera(const VkRec *r, const VkBinding *b, VkRange range, uint8_t data[1024]);
int vk_scale_compatible(const VkRec *r, const SceneFrame *f);
int vk_scale_begin(VkRec *r, const SceneFrame *f);
void vk_scale_rendering(VkRec *r, VkRenderingInfo *info, VkRenderingAttachmentInfo color[8],
                        VkRenderingAttachmentInfo *depth, VkRenderingAttachmentInfo *stencil);
void vk_scale_viewports(VkRec *r);
VkRect2D vk_scale_scissor(const VkRec *r, VkRect2D rect);
VkImageView vk_scale_sample(const VkTexView *v);
VkImageView vk_scale_depth(VkImageView original);
VkImageView vk_scale_light(VkImageView original);
int vk_scale_output(ViewSurface *out);   // light attachment for a spatial resolve on failure
void vk_scale_finish(VkRec *r, const SceneFrame *f);
void vk_scale_present(void);
void vk_scale_stop(void);
