// A PNG writer for screenshots: 8-bit RGB, stored (uncompressed) deflate blocks. doc: docs/dev/reference/vk-present.md#screenshots
#pragma once
#include <stdint.h>

// Writes w x h pixels of RGB (rows of row_bytes) to path. 1 on success.
int png_write_rgb(const char *path, const uint8_t *rgb, uint32_t w, uint32_t h, uint64_t row_bytes);
