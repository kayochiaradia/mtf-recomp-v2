// Replay-thread observations for the temporal-input census.
#pragma once
#include "vk_exec.h"

// Zero-initialised SSA lanes have no decoded source.
typedef enum {
    POS_UNSUPPORTED, POS_OK, POS_NO_MODULE, POS_MODULE, POS_ALLOCATION, POS_ENTRY, POS_CALL, POS_LOOP, POS_BRANCH, POS_PHI,
    POS_POINTER, POS_INDEX, POS_MEMORY, POS_RESOURCE, POS_INCOMPLETE
} VkPositionReason;
typedef struct {
    uint32_t banks, attributes;
    VkPositionReason reason;
    uint32_t builtins; // vertex/instance index, base vertex/instance and draw index (bits 0..4)
} VkPositionInputs;
VkPositionInputs vk_position_inputs(const VkShader *vs);

extern int vk_temporal_active;     // replay only, set before the first submission
extern uint64_t vk_temporal_first; // nonzero while a file is open
void vk_temporal_start(const char *run_log, uint64_t first, uint64_t frames);
void vk_temporal_stop(void);
void vk_temporal_present(const GfxPresent *p);
void vk_temporal_clear(uint32_t target, VkClearRect rect, float depth);
void vk_temporal_draw(const VkRec *r, const VkPipe *p, const VkGfxKey *key, const Draw *d, uint64_t pass);
void vk_temporal_bind(void);
void vk_temporal_sample(const VkTexView *view);
