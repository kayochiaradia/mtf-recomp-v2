// Decoder image pools: the guest memory nn::codec's decoders write pictures into, one image per index, each image
// named by a native image handle. doc: docs/dev/reference/movies.md#image-pools
//
// What the console does: InitializeDecoderImagePool maps the game's buffer for the GPU (nn::gs::sdk::CreateNativeMemory)
// and asks the graphics service (gsv) for native images in it, in the hardware's layout; the decoder service fills
// the image a native image handle names, and ReadDecoderOutputImageNv12 / Rgba copy a region out through gsv. The
// game never reads the pool's bytes itself.
// What we do: the images lie one after the other in the game's buffer, pitch-linear: RGBA8 rows of width x 4 bytes
// for output format 2, NV12 (a luma plane, then interleaved Cb Cr at half height) for formats 3 and 6, each image
// rounded up to 4 KiB. That size is ours: the console's (gsv's answer to CalculateDecoderImagePoolBuffer) was not
// measured, so the game may give a buffer of a different size than on the console (an assumption,
// docs/dev/reference/movies.md#assumptions).
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "video_decoder.h"

// nn::codec::VideoDecoderOutputFormat values the game's movie library uses (its read path, main+0x8a774).
enum { VFMT_RGBA = 2, VFMT_NV12 = 3, VFMT_NV12_ALT = 6 };

typedef struct {
    uint64_t mem;                // the game's buffer (guest address = host address)
    uint64_t mem_size;
    uint32_t w, h, format, mode, count;
    uint32_t image_handle;       // the first image's native image handle; image i is image_handle + i
    uint64_t image_size;         // bytes per image, 4 KiB multiple
} VidPool;

// One image's size (0 for a format we do not know); a pool of count images takes count times that.
uint64_t vpool_image_size(uint32_t w, uint32_t h, uint32_t format);
#define VPOOL_ALIGN 4096u

// Registers a pool (p->image_handle is assigned); 0 when the table is full.
int vpool_add(VidPool *p);
void vpool_remove(uint32_t image_handle);
// The pool that holds the image with this native image handle (copied into *out), and the image's index: 1, or 0.
int vpool_find(uint32_t image_handle, VidPool *out, uint32_t *index);
int vpool_count(void);

// Writes a decoded picture into image index of the pool (top-left; a picture larger than the image is fatal), then
// calls the write hook with the image's bytes. RGBA uses the matrix vpool_matrix picks.
void vpool_write(const VidPool *p, uint32_t index, const VdecPicture *pic);
// The hook the layer above sets (the composition root: the NVN front end, which tells the graphics back end that the
// host wrote memory a texture may read). Called on the decoder's thread for each picture written into a pool, and on
// the caller's thread for the bytes a read below wrote (the game copies each picture into its own texture memory:
// measured, 2026-12-07). NULL: none.
void vpool_set_write_hook(void (*fn)(uint64_t addr, uint64_t size));
// The matrix a picture is converted to RGBA with: the stream's (VP9 colour space 1 and 3: BT.601; 2: BT.709); a stream
// that declares none: BT.709 from 720 lines up, else BT.601 (an assumption: what the console's decoder does with an
// undeclared matrix was not measured). Returns 601 or 709; 0 for a matrix the game's movies do not use.
int vpool_matrix(const VdecPicture *pic);

// The reads of ReadDecoderOutputImageNv12 / Rgba: the region x, y, w, h of image index into the caller's planes, then
// the write hook with each plane's written span. 0 with a reason when the request does not fit (the region, the
// sizes, the pool's format).
int vpool_read_nv12(const VidPool *p, uint32_t index, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint8_t *luma,
                    uint64_t luma_pitch, uint64_t luma_size, uint8_t *chroma, uint64_t chroma_pitch,
                    uint64_t chroma_size, char *why, size_t cap);
int vpool_read_rgba(const VidPool *p, uint32_t index, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint8_t *dst,
                    uint64_t pitch, uint64_t size, char *why, size_t cap);

// One pixel of YCbCr to RGBA (matrix 601 or 709, limited or full range): the conversion vpool_write uses.
uint32_t vpool_yuv_to_rgba(int y, int cb, int cr, int matrix, int full_range);
