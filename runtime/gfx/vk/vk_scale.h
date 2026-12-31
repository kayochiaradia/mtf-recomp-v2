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
// 1: while the reduced view is drawn, v's image is this smaller one of it.
int vk_scale_source(const VkTexView *v, VkImage *image, VkExtent2D *size);
float vk_scale_texture_bias(const VkRec *r, const VkTexView *v);   // 0 outside the reduced view
VkImageView vk_scale_depth(VkImageView original);
VkImageView vk_scale_light(VkImageView original);
int vk_scale_output(ViewSurface *out);   // light attachment for a spatial resolve on failure
void vk_scale_finish(VkRec *r, const SceneFrame *f);
void vk_scale_present(void);
int vk_scale_original(VkImage image);   // 1: one of the game's images the active reduced view stands in for
void vk_scale_stop(void);

// The reduced view's maths, pure (self-tested without a GPU: gfx-vk-scale-maths, runtime/tests/test_vk_scene.c).
// A rectangle of from's pixels in to's: each edge rounded to the nearest pixel and clamped to [0, to], so two
// rectangles that touch still touch and the whole of from is the whole of to.
VkRect2D vk_scale_rect(VkRect2D rect, VkExtent2D from, VkExtent2D to);
// A stored reciprocal size (1/width, 1/height) of the display becomes the render's: 1, or 0 when it is not the
// display's (within 1e-5 of 1 a component) and stays as it is.
int vk_scale_inverse(float inv[2], VkExtent2D display, VkExtent2D render);
// What a mipmapped texture's level is lowered by in the reduced view, so that it keeps the detail of the output size.
float vk_scale_bias(VkExtent2D display, VkExtent2D render);
