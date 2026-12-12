// Offline-capable vertex module rewrite. The shader supplies the words and their translated binding metadata.
#pragma once
#include "vk_position_inputs.h"

typedef struct {
    uint32_t bank, source_binding, set, binding;
} VkPreviousBinding;

typedef struct {
    uint32_t *words; // caller frees on success
    size_t count;
    const char *reason; // static storage; NULL on success
    int is_static;      // Position has no constant-bank dependencies
} VkPreviousModule;

// facts must describe this exact valid input module. Map each live descriptor view of every non-shared possible bank.
VkPreviousModule vk_spirv_previous(const VkShader *vs, const VkPositionFacts *facts, uint32_t shared,
                                   const VkPreviousBinding *bindings, size_t count, uint32_t location);
