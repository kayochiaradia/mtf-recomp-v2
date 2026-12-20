// Immutable once returned to the replay thread. The compiler borrows only a translation, never draw bindings.
// doc: docs/dev/reference/vk-pipelines.md#motion-pipelines
#pragma once
#include "vk_position_inputs.h"
#include "vk_spirv_prev.h"

typedef struct {
    VkShader *vs;
    VkPositionFacts facts;
    VkDescriptorSetLayout bindings;
    VkPipelineLayout layout;
    VkPipeline pipeline;
    VkPreviousBinding previous[VK_STAGE_BINDINGS];
    unsigned count, banks, location;
} VkMotionProgram;

void vk_motion_start(void);
int vk_motion_candidate(const VkGfxKey *key);
void vk_motion_progress(uint64_t *finished, uint64_t *queued, uint64_t *failed);
void vk_motion_warm(const VkGfxKey *key, VkShader *const stages[6]);
const VkMotionProgram *vk_motion_for_draw(VkPipe *pipe, const VkGfxKey *key, int *waiting);
void vk_motion_stop(void);
VkGfxKey vk_motion_key(const VkGfxKey *key, uint64_t vertex_translation);
