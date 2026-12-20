// doc: docs/dev/reference/vk-backend.md#court-lines
#pragma once
#include "vk_exec.h"

enum { COURT_STRIPE = 1, COURT_TURF, COURT_PAINT, COURT_SAMPLES = 11 };
int vk_court_program(const VkGfxKey *k, const VkShader *vs, const VkShader *fs);
int vk_court_mesh(int material, const Draw *d, const VkRecordedDepth *z);
int vk_court_neighbour(float xz[2]);
VkViewport vk_court_sample(VkViewport vp, int sample, int paint);
void vk_court_bind(int material, const VkWriteDescriptorSet *writes, uint32_t count);
// Paint goes over a solid floor. On success the caller restores dynamic state and draws the centre without RGB.
int vk_court_paint(VkRec *r, const VkPipe *p, const VkGfxKey *k, const Draw *d);
// On grass two consecutive meshes tile the ground. Both original centre draws precede the extra samples.
void vk_court_grass(VkRec *r, const VkPipe *p, const VkGfxKey *k, const Draw *d, uint64_t number);
