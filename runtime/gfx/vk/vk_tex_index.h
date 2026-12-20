// Non-owning index of live texture storages. Callers hold vk_tex.c's lock across each search and use.
// doc: docs/dev/reference/vk-backend.md#texture-addresses
#pragma once

#include <stddef.h>
#include <stdint.h>

struct VkTex;
typedef struct {
    uint64_t start, last, high;   // inclusive end, then the greatest end through this entry
    struct VkTex *tex;
} VkTexRange;

typedef struct {
    VkTexRange *ranges;
    size_t count, capacity;
} VkTexIndex;

typedef struct {
    const VkTexIndex *index;
    size_t pos;
    uint64_t start, last;
} VkTexMatches;

size_t vk_tex_lower(const VkTexIndex *index, uint64_t address);
void vk_tex_insert(VkTexIndex *index, uint64_t gpu, uint64_t size, struct VkTex *tex);
void vk_tex_remove(VkTexIndex *index, size_t pos);
VkTexMatches vk_tex_overlaps(const VkTexIndex *index, uint64_t gpu, uint64_t size);
struct VkTex *vk_tex_next(VkTexMatches *matches);
