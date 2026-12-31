// The replay thread owns each batch until its render pass ends.
// doc: docs/dev/reference/vk-backend.md#object-history
#pragma once
#include "vk_exec.h"
#include "vk_position_inputs.h"

VkPositionFacts vk_scene_facts(const VkShader *s);
// *n is the scratch capacity on entry and the readable byte count on return. Consume immediately.
// Only the private object history owns its bytes across draws.
const uint8_t *vk_scene_bank(unsigned bank, uint32_t at, uint8_t *scratch, size_t *n);
void vk_objects_bind(const VkPipe *p, const VkWriteDescriptorSet *bindings, unsigned count);
void vk_objects_draw(VkRec *r, VkPipe *p, const VkGfxKey *k, const Draw *d);
void vk_objects_flush(VkRec *r);
VkImageView vk_objects_vectors(VkRec *r, VkExtent2D extent, int *ready);
int vk_objects_waiting(void);
void vk_objects_present(void);
void vk_objects_release(unsigned index);   // a view that is no longer drawn
void vk_objects_stop(void);
