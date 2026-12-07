// nn::codec's decoder image pools, overridden by name (decision 0009). doc: docs/dev/reference/movies.md#image-pools
//
// What the console does (the game's sdk, docs/dev/game/movies.md#the-sdk-protocol): MakeDecodeImagePreference (lifted:
// it only fills the 64-byte preference) puts a format descriptor and the size minus one in it;
// CalculateDecoderImagePoolBuffer asks the graphics service (gsv command 1007) for the buffer's size and alignment
// (alignment at least 4 KiB, the size rounded up to it); InitializeDecoderImagePool maps the buffer
// (gs::sdk::CreateNativeMemory) and asks gsv (927) for the native images; ReadDecoderOutputImageNv12 / Rgba ask gsv
// to copy a region out (977 for NV12); FinalizeDecoderImagePool (928) frees them. The pool type: +0 the native memory
// handle, +4 the first native image handle, +8 the image count, +0x10 the buffer. GetDecoderImagePoolNativeImageHandle
// (lifted) is +4 plus the index.
// What we do: the same pool type; the images are image_pool.c's, in the game's buffer.
#include "video.h"

#include <stdio.h>
#include <string.h>

#include "abi.h"
#include "base/log.h"
#include "dispatch.h"
#include "image_pool.h"

// The format descriptor's high word (MakeDecodeImagePreference's tables at sdk+0xb43a80, mode 1, and +0xb43ab0, mode 2,
// indexed by output format - 1) back to the output format and codec mode; 0 for a format the game's movie library
// does not read (1, 4, 5).
static int format_of(uint64_t desc, uint32_t *format, uint32_t *mode) {
    static const struct { uint32_t kind, format, mode; } K[] = {
        {2, VFMT_RGBA, 1}, {1, VFMT_NV12, 1}, {0xe, VFMT_NV12_ALT, 1},
        {5, VFMT_RGBA, 2}, {4, VFMT_NV12, 2}, {0xf, VFMT_NV12_ALT, 2},
    };
    for (size_t i = 0; i < sizeof K / sizeof *K; i++)
        if ((uint32_t)(desc >> 32) == K[i].kind && !(uint32_t)desc) return *format = K[i].format, *mode = K[i].mode, 1;
    return 0;
}

static void preference(uint64_t pref, const char *proc, uint32_t *w, uint32_t *h, uint32_t *format, uint32_t *mode) {
    uint64_t desc = LD64(pref), dims = LD64(pref + 8);
    if (!format_of(desc, format, mode))
        rt_fatal("nn::codec::%s: image format descriptor %#llx (an output format the game's movie library does not "
                 "read: not established)",
                 proc, (unsigned long long)desc);
    *w = (uint32_t)(dims & 0xffff) + 1, *h = (uint32_t)((dims >> 16) & 0xffff) + 1;
}

// nn::Result CalculateDecoderImagePoolBuffer(size_t *size, size_t *alignment, const VideoDecoderImagePreference&, u32 n)
static void pool_size(Cpu *c) {
    uint32_t w, h, format, mode, n = (uint32_t)arg_x(c, 3);
    preference(arg_x(c, 2), "CalculateDecoderImagePoolBuffer", &w, &h, &format, &mode);
    ST64(arg_x(c, 0), vpool_image_size(w, h, format) * n);
    ST64(arg_x(c, 1), VPOOL_ALIGN);
    ret_x(c, 0);
}

// nn::Result InitializeDecoderImagePool(VideoDecoderImagePoolType*, void *buffer, size_t size,
//                                        const VideoDecoderImagePreference&, u32 n, CodecMode)
static void pool_init(Cpu *c) {
    uint64_t pool = arg_x(c, 0), buf = arg_x(c, 1), size = arg_x(c, 2);
    uint32_t n = (uint32_t)arg_x(c, 4), cmode = (uint32_t)arg_x(c, 5);
    memset((void *)(uintptr_t)pool, 0, 0x18);   // the SDK clears the type first
    VidPool p = {.mem = buf, .mem_size = size, .count = n};
    preference(arg_x(c, 3), "InitializeDecoderImagePool", &p.w, &p.h, &p.format, &p.mode);
    p.image_size = vpool_image_size(p.w, p.h, p.format);
    if (!n || !buf || size < p.image_size * n || (buf & (VPOOL_ALIGN - 1)))
        rt_fatal("nn::codec::InitializeDecoderImagePool: %u images of %ux%u in %#llx bytes at %#llx (what gsv answers "
                 "is not established)",
                 n, p.w, p.h, (unsigned long long)size, (unsigned long long)buf);
    if (!vpool_add(&p)) rt_fatal("nn::codec::InitializeDecoderImagePool: the pool table is full");
    static uint32_t memory_handles;
    ST32(pool, ++memory_handles);
    ST32(pool + 4, p.image_handle);
    ST32(pool + 8, n);
    ST64(pool + 0x10, buf);
    rt_log("video: image pool %#llx: %u images of %ux%u, output format %u, codec mode %u (preference %u), images %#x..",
           (unsigned long long)pool, n, p.w, p.h, p.format, cmode, p.mode, p.image_handle);
    ret_x(c, 0);
}

// void FinalizeDecoderImagePool(VideoDecoderImagePoolType*)
static void pool_finalize(Cpu *c) {
    uint64_t pool = arg_x(c, 0);
    vpool_remove(LD32(pool + 4));
    ST64(pool, 0), ST32(pool + 8, 0), ST64(pool + 0x10, 0);
}

static VidPool pool_of(uint64_t pool, uint32_t index, const char *proc) {
    VidPool p;
    uint32_t first;
    if (!vpool_find(LD32(pool + 4), &p, &first) || first)
        rt_fatal("nn::codec::%s: %#llx is not an initialized image pool", proc, (unsigned long long)pool);
    (void)index;
    return p;
}

static uint64_t g_nv12_reads, g_rgba_reads;

void ov_pool_reads(uint64_t *nv12, uint64_t *rgba) {
    *nv12 = __atomic_load_n(&g_nv12_reads, __ATOMIC_RELAXED);
    *rgba = __atomic_load_n(&g_rgba_reads, __ATOMIC_RELAXED);
}

// nn::Result ReadDecoderOutputImageNv12(const VideoDecoderImagePoolType*, u32 index, u16 x, u16 y, u16 w, u16 h,
//                                        void *luma, size_t luma_pitch, size_t luma_size,
//                                        void *chroma, size_t chroma_pitch, size_t chroma_size)
static void read_nv12(Cpu *c) {
    uint32_t index = (uint32_t)arg_x(c, 1);
    VidPool p = pool_of(arg_x(c, 0), index, "ReadDecoderOutputImageNv12");
    if (__atomic_fetch_add(&g_nv12_reads, 1, __ATOMIC_RELAXED) == 0)   // the caller's contract, once
        rt_log("video: first ReadDecoderOutputImageNv12: image %u, region %u,%u %ux%u, luma pitch %llu size %#llx, "
               "chroma pitch %llu size %#llx",
               index, (unsigned)(uint16_t)arg_x(c, 2), (unsigned)(uint16_t)arg_x(c, 3), (unsigned)(uint16_t)arg_x(c, 4),
               (unsigned)(uint16_t)arg_x(c, 5), (unsigned long long)arg_x(c, 7), (unsigned long long)arg_x(c, 8),
               (unsigned long long)arg_x(c, 10), (unsigned long long)arg_x(c, 11));
    char why[200];
    if (!vpool_read_nv12(&p, index, (uint16_t)arg_x(c, 2), (uint16_t)arg_x(c, 3), (uint16_t)arg_x(c, 4),
                         (uint16_t)arg_x(c, 5), arg_p(c, 6), arg_x(c, 7), arg_x(c, 8), arg_p(c, 9), arg_x(c, 10),
                         arg_x(c, 11), why, sizeof why))
        rt_fatal("nn::codec::ReadDecoderOutputImageNv12: %s (gsv's answer is not established)", why);
    ret_x(c, 0);
}

// nn::Result ReadDecoderOutputImageRgba(const VideoDecoderImagePoolType*, u32 index, u16 x, u16 y, u16 w, u16 h,
//                                        void *dst, size_t pitch, size_t size)
static void read_rgba(Cpu *c) {
    uint32_t index = (uint32_t)arg_x(c, 1);
    VidPool p = pool_of(arg_x(c, 0), index, "ReadDecoderOutputImageRgba");
    if (__atomic_fetch_add(&g_rgba_reads, 1, __ATOMIC_RELAXED) == 0)
        rt_log("video: first ReadDecoderOutputImageRgba: image %u, region %u,%u %ux%u, pitch %llu size %#llx", index,
               (unsigned)(uint16_t)arg_x(c, 2), (unsigned)(uint16_t)arg_x(c, 3), (unsigned)(uint16_t)arg_x(c, 4),
               (unsigned)(uint16_t)arg_x(c, 5), (unsigned long long)arg_x(c, 7), (unsigned long long)arg_x(c, 8));
    char why[200];
    if (!vpool_read_rgba(&p, index, (uint16_t)arg_x(c, 2), (uint16_t)arg_x(c, 3), (uint16_t)arg_x(c, 4),
                         (uint16_t)arg_x(c, 5), arg_p(c, 6), arg_x(c, 7), arg_x(c, 8), why, sizeof why))
        rt_fatal("nn::codec::ReadDecoderOutputImageRgba: %s (gsv's answer is not established)", why);
    ret_x(c, 0);
}

#define WHY "the image pool's memory and native images come from the graphics service (gsv), which this runtime does not have (decision 0007); the pool is the host's (decision 0009)"
#define TEST "test_video"
const OvrEntry ov_pool_entries[] = {
    {"_ZN2nn5codec31CalculateDecoderImagePoolBufferEPmS1_RKNS0_27VideoDecoderImagePreferenceEj", pool_size, WHY, TEST},
    {"_ZN2nn5codec26InitializeDecoderImagePoolEPNS0_25VideoDecoderImagePoolTypeEPvmRKNS0_27VideoDecoderImagePreferenceEjNS0_9CodecModeE", pool_init, WHY, TEST},
    {"_ZN2nn5codec24FinalizeDecoderImagePoolEPNS0_25VideoDecoderImagePoolTypeE", pool_finalize, WHY, TEST},
    {"_ZN2nn5codec26ReadDecoderOutputImageNv12EPKNS0_25VideoDecoderImagePoolTypeEjttttPvmmS4_mm", read_nv12, WHY, TEST},
    {"_ZN2nn5codec26ReadDecoderOutputImageRgbaEPKNS0_25VideoDecoderImagePoolTypeEjttttPvmm", read_rgba, WHY, TEST},
};
const int ov_pool_count = (int)(sizeof ov_pool_entries / sizeof *ov_pool_entries);
