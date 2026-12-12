// Shared checks for the synthetic modules constructed in test_vk_temporal.c.
#pragma once
#include "vk/vk_spirv_prev.h"

void st_previous(VkShader shader, uint32_t shared);
// The rewrite of one program with every non-shared bank moved to a previous binding; the caller frees the words.
VkPreviousModule st_previous_try(VkShader shader, uint32_t shared, VkPositionReason *analysis);
// Rewrite when the analysis and the rewrite allow it and prove the result; otherwise the refusal must carry a reason.
void st_previous_any(VkShader shader);
void st_previous_refusals(VkShader shader);
