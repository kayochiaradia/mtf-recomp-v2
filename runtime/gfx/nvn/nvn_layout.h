// Texture descriptions and the block-linear storage layout of NVN textures: size, alignment, block height per level,
// offset of a level or a layer. doc: docs/dev/reference/nvn-objects.md#texture-storage
#pragma once
#include <stdint.h>

// NVNtextureFlags the layout depends on
#define NVN_TEX_FLAG_SPARSE 0x20
#define NVN_TEX_FLAG_LINEAR 0x10
#define NVN_TEX_FLAG_LINEAR_RT 0x40
#define NVN_TEX_FLAG_MINIMAL_LAYOUT 0x200

// What a texture is: the builder's fields (driver offsets in nvn_texture.c).
typedef struct {
    int32_t target, format, flags, samples;
    uint32_t width, height, depth, levels, stride;
    int32_t swizzle[4], ds_mode;
    uint8_t pkg_byte0;     // byte 0 of the packaged layout: block height (low nibble), block depth (high nibble)
    uint8_t has_pkg;       // a packaged layout was set
    uint8_t pad_[2];
} NvnTexDesc;

typedef struct {
    uint64_t size, layer_size;   // bytes of the whole texture, of one layer (all its levels)
    uint32_t align, layers, bpb; // bytes per block; 0: format unknown here
    uint8_t tile_h, tile_d;      // log2 of the block height / depth in GOBs (level 0)
    uint8_t linear, pad_;
} NvnLayout;

// One interned texture view (nvn_obj.h nvn_texdesc_intern): the texture, where it is stored, and the view on it.
typedef struct {
    NvnTexDesc d;
    NvnLayout L;
    uint64_t gpu;                // storage GPU address
    int32_t target, format, ds_mode;   // the view's, or the texture's when the view does not set them
    int32_t swizzle[4];
    uint32_t base_level, num_levels, min_layer, num_layers;
} NvnTexView;

void nvn_layout(const NvnTexDesc *d, NvnLayout *o);
uint64_t nvn_layout_level_offset(const NvnTexDesc *d, unsigned level);
void nvn_layout_level_tiles(const NvnTexDesc *d, unsigned level, unsigned *tile_h, unsigned *tile_d);
int nvn_format_bpb(int format, int *block_w, int *block_h);   // bytes per block; 0 unknown
int nvn_layout_is_linear(const NvnTexDesc *d);
