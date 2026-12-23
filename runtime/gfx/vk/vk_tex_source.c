// A virtual NVN pool can map successive 64 KiB pages to unrelated physical addresses.
// doc: docs/dev/reference/vk-formats.md#virtual-textures
#include <stdlib.h>
#include <string.h>

#include "nvn/nvn_obj.h"
#include "vk_int.h"

// Check every byte, including the tail. Neither page residency nor the first mapped page proves zero.
// Runs on the replay thread over whole render targets: 256 bytes at a time, which the compiler turns into vectors.
static int zeros(const uint8_t *p, uint64_t n) {
    if (n >= 4096 && vk_pool_never_written(p, n)) return 1;
    uint64_t i = 0, any = 0;
    for (; i + 256 <= n; i += 256) {
        uint64_t w[32];
        memcpy(w, p + i, sizeof w);
        for (int j = 0; j < 32; j++) any |= w[j];
        if (any) return 0;
    }
    for (; i < n; i++) any |= p[i];
    return !any;
}

// doc: docs/dev/reference/vk-formats.md#virtual-textures
VkTexSource vk_tex_source(uint64_t gpu, uint64_t size, int check_zero) {
    uint64_t avail = 0;
    const uint8_t *src = gfx_gpu_to_host(gpu, &avail);
    uint64_t span = avail < size ? gfx_gpu_virtual_bytes(gpu) : 0;
    if (!span) {
        uint64_t n = avail < size ? avail : size;
        return (VkTexSource){src, NULL, n, check_zero && src && n == size && zeros(src, n)};
    }
    if (size > span) size = span;
    uint8_t *copy = NULL;
    for (uint64_t at = 0; at < size;) {
        if (at) src = gfx_gpu_to_host(gpu + at, &avail);
        uint64_t n = NVN_SPARSE_PAGE - (gpu + at) % NVN_SPARSE_PAGE;
        if (n > size - at) n = size - at;
        uint64_t have = src ? (avail < n ? avail : n) : 0;
        // Holes and a verified zero prefix need no backing until some bytes must be uploaded.
        if (!copy && (!check_zero || !zeros(src, have))) {
            copy = calloc(1, size);
            if (!copy) rt_fatal("vk tex: no memory for a %llu-byte virtual texture", (unsigned long long)size);
        }
        if (copy && have) memcpy(copy + at, src, have);
        at += n;
    }
    return (VkTexSource){copy, copy, size, !copy};
}
