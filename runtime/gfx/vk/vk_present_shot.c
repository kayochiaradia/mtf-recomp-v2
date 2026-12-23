// Screenshots of what is shown. doc: docs/dev/reference/vk-present.md#screenshots
#include "vk_present_shot.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/log.h"
#include "base/png.h"
#include "vk_exec.h"

// "120,300", "100-200", "100-200/10"
int vk_shot_selected(const char *s, uint64_t frame) {
    while (s && *s) {
        char *end;
        unsigned long long a = strtoull(s, &end, 10), b = a, step = 1;
        if (end == s) return 0;
        if (*end == '-') b = strtoull(end + 1, &end, 10);
        if (*end == '/') step = strtoull(end + 1, &end, 10);
        if (frame >= a && frame <= b && step && (frame - a) % step == 0) return 1;
        s = *end == ',' ? end + 1 : NULL;
    }
    return 0;
}

int vk_shot_copy(VkCommandBuffer cb, VkImage img, uint32_t w, uint32_t h, VkBuf *b) {
    const VkMemoryPropertyFlags host = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    uint64_t n = (uint64_t)w * h * 4;
    if (!vk_buf_make(b, n, VK_BUFFER_USAGE_TRANSFER_DST_BIT, host | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, "screenshot") &&
        !vk_buf_make(b, n, VK_BUFFER_USAGE_TRANSFER_DST_BIT, host, "screenshot")) {
        rt_log("vk present: no host memory for a screenshot");
        return 0;
    }
    VkBufferImageCopy c = {0, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {w, h, 1}};
    vkCmdCopyImageToBuffer(cb, img, VK_IMAGE_LAYOUT_GENERAL, b->buf, 1, &c);
    vk_exec_barrier(cb);
    return 1;
}

int vk_shot_write(VkBuf *b, const VkShot *s) {
    uint8_t *rgb = malloc((size_t)s->w * s->h * 3);
    const uint8_t *px = b->a.map;
    int bgra = s->fmt == VK_FORMAT_B8G8R8A8_UNORM;
    for (uint64_t i = 0; rgb && i < (uint64_t)s->w * s->h; i++) {   // alpha dropped: the display shows colour only
        rgb[3 * i] = px[4 * i + (bgra ? 2 : 0)], rgb[3 * i + 1] = px[4 * i + 1], rgb[3 * i + 2] = px[4 * i + (bgra ? 0 : 2)];
    }
    char path[1400], which[8] = "";
    if (s->made) snprintf(which, sizeof which, "-g%u", s->made);
    snprintf(path, sizeof path, "%s/%s-f%05llu%s.png", s->dir, s->prefix, (unsigned long long)s->frame, which);
    plat_mkdir_p(s->dir);
    int ok = rgb && png_write_rgb(path, rgb, s->w, s->h, (uint64_t)s->w * 3);
    if (ok) rt_log("vk present: frame %llu saved: %s", (unsigned long long)s->frame, path);
    else rt_log("vk present: frame %llu could not be written to %s", (unsigned long long)s->frame, path);
    free(rgb);
    vk_buf_free(b);
    return ok;
}
