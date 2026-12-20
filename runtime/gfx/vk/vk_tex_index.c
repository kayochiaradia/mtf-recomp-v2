// Search live textures by address without walking every Vulkan image at each first use and buffer write.
// doc: docs/dev/reference/vk-backend.md#texture-addresses
#include <stdlib.h>
#include <string.h>

#include "vk_int.h"
#include "vk_tex_index.h"

// Starts and prefix maxima are both sorted. Equal starts put the newest description first.
static size_t lower(const VkTexIndex *index, uint64_t gpu, int ends) {
    size_t lo = 0, hi = index->count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        const VkTexRange *r = &index->ranges[mid];
        if ((ends ? r->high : r->start) < gpu) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

size_t vk_tex_lower(const VkTexIndex *index, uint64_t address) { return lower(index, address, 0); }

static uint64_t last_byte(uint64_t gpu, uint64_t size) {
    return size - 1 > UINT64_MAX - gpu ? UINT64_MAX : gpu + (size - 1);
}

// Stop as soon as the unchanged suffix has the same maximum. Always recompute an inserted row.
static void repair(VkTexIndex *index, size_t pos, int inserted) {
    uint64_t high = pos ? index->ranges[pos - 1].high : 0;
    for (; pos < index->count; pos++) {
        VkTexRange *r = &index->ranges[pos];
        if (r->last > high) high = r->last;
        if (!inserted && r->high == high) break;
        r->high = high;
        inserted = 0;
    }
}

void vk_tex_insert(VkTexIndex *index, uint64_t gpu, uint64_t size, VkTex *tex) {
    if (index->count == index->capacity) {
        size_t n = index->capacity ? 2 * index->capacity : 256;
        VkTexRange *p = n > index->capacity && n <= SIZE_MAX / sizeof *p ? realloc(index->ranges, n * sizeof *p) : NULL;
        if (!p) rt_fatal("vk tex: out of memory indexing live images");
        index->ranges = p, index->capacity = n;
    }
    size_t pos = vk_tex_lower(index, gpu);
    VkTexRange *r = index->ranges + pos;
    memmove(r + 1, r, (index->count - pos) * sizeof *r);
    *r = (VkTexRange){gpu, last_byte(gpu, size), 0, tex};
    index->count++;
    repair(index, pos, 1);
}

void vk_tex_remove(VkTexIndex *index, size_t pos) {
    VkTexRange *r = index->ranges + pos;
    index->count--;
    memmove(r, r + 1, (index->count - pos) * sizeof *r);
    repair(index, pos, 0);
}

// Earlier large images can cover a write even when the closest smaller image ends before it.
VkTexMatches vk_tex_overlaps(const VkTexIndex *index, uint64_t gpu, uint64_t size) {
    if (!size) return (VkTexMatches){index, index->count};
    return (VkTexMatches){index, lower(index, gpu, 1), gpu, last_byte(gpu, size)};
}

VkTex *vk_tex_next(VkTexMatches *matches) {
    while (matches->pos < matches->index->count) {
        const VkTexRange *r = &matches->index->ranges[matches->pos++];
        if (r->start > matches->last) break;
        if (r->last >= matches->start) return r->tex;
    }
    return NULL;
}
