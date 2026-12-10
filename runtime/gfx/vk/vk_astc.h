// ASTC LDR 2D blocks to RGBA8 on the CPU (vk_astc.c; ported, THIRD_PARTY_NOTICES.md).
#ifndef VK_ASTC_H
#define VK_ASTC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// blocks: row-major 16-byte blocks covering ceil(width/bw) x ceil(height/bh); rgba_out: width*height*4 bytes. srgb
// only selects the sRGB endpoint expansion (the bytes stay sRGB-encoded for an sRGB image). Error blocks and HDR
// content decode to magenta. Bit-exact with ARM astcenc's 8-bit decode (as its source measured).
void astc_decode_ldr(const uint8_t *blocks, uint32_t width, uint32_t height, uint32_t bw, uint32_t bh, bool srgb,
                     uint8_t *rgba_out);
bool astc_decode_block(const uint8_t block[16], uint32_t bw, uint32_t bh, bool srgb, uint8_t *rgba_out);
// 1 when every texel of the block decodes to alpha 255, from its endpoints alone (no texel is decoded).
bool astc_block_alpha_one(const uint8_t block[16], uint32_t bw, uint32_t bh);

// Replay thread only. Large levels split on whole block rows; all output is ready before return.
void vk_astc_decode_upload(const uint8_t *blocks, uint32_t width, uint32_t height, uint32_t bw, uint32_t bh,
                           bool srgb, uint8_t *rgba);
void vk_astc_workers_stop(void);

#endif
