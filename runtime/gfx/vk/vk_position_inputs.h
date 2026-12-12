// CPU-only Position provenance of a translated vertex shader.
#pragma once
#include "vk_int.h"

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
VkPositionInputs vk_position_exact(const VkShader *vs);

typedef struct {
    // Each mask set is valid only when its own reason is POS_OK. Ranges and resources belong to may.
    VkPositionInputs may, exact;
    uint64_t resources; // vertex descriptor binding numbers, 0..63
    uint32_t whole, first[32], end[32]; // otherwise the enclosing half-open byte interval of the bank reads
} VkPositionFacts;
const char *vk_position_reason(VkPositionReason reason);
VkPositionFacts vk_position_inputs(const VkShader *vs);
// Possible inputs only, with a standalone output Location as the sink (for checking a rewritten module).
VkPositionFacts vk_position_output_inputs(const VkShader *vs, uint32_t location);
