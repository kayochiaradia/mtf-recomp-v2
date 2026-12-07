// VideoDecoder: the Video decoder seam (ARCHITECTURE.md section 4). One compressed stream in, its shown pictures out,
// on whatever thread calls it (nn::codec's decoder service, runtime/video/decoder.c, calls it from a worker thread
// of its own that holds no virtual core). doc: docs/dev/reference/video-decoder.md
//
// Implementations: libvpx for VP9 (vdec_vpx.c, the one codec the game's 164 movies use: decision 0009) and a scripted
// decoder whose packets describe their picture (vdec_script.c), so the decoder service's protocol is tested without a
// codec library or the game. Codecs without an implementation say why when asked (vdec_available).
#pragma once
#include <stddef.h>
#include <stdint.h>

// The codecs nn::codec's video API names (its per-codec entry points: Vp8, Vp9, H264, Av1).
typedef enum { VCODEC_VP8, VCODEC_VP9, VCODEC_H264, VCODEC_AV1, VCODEC_N } VideoCodec;
const char *vcodec_name(VideoCodec k);   // "VP8", "VP9", "H.264", "AV1"

// A decoded picture, 8-bit 4:2:0 in three planes (Y, then Cb and Cr at half size, rounded up). The planes belong to the
// decoder and stay valid until its next send, reset or close.
typedef struct {
    uint32_t w, h;
    const uint8_t *plane[3];
    uint32_t stride[3];
    int colour;                  // the stream's matrix as VP9 codes it (0 unknown, 1 BT.601, 2 BT.709, ...)
    int full_range;              // 1: full range; 0: limited (studio) range
} VdecPicture;

typedef struct VideoDecoder VideoDecoder;
typedef struct {
    const char *name;            // "libvpx 1.17.0", "scripted"
    // 1 when codec k can be decoded; else 0 with the reason in why.
    int (*available)(VideoCodec k, char *why, size_t cap);
    // A decoder for codec k using up to `threads` threads of its own; NULL with the reason in why.
    VideoDecoder *(*open)(VideoCodec k, int threads, char *why, size_t cap);
    // Decodes one packet (a whole compressed frame or superframe). 1 on success; 0 with the reason in err (the stream
    // goes on: the next key frame recovers it).
    int (*send)(VideoDecoder *d, const uint8_t *data, size_t size, char *err, size_t cap);
    // The next picture the packets sent so far show: 1 and *out filled, 0 when there is none.
    int (*receive)(VideoDecoder *d, VdecPicture *out);
    void (*reset)(VideoDecoder *d);   // forgets the stream (the next packet must be a key frame)
    void (*close)(VideoDecoder *d);
} VideoDecoderClass;

extern const VideoDecoderClass vdec_vpx_class, vdec_script_class;

// Threads for one libvpx decoder: 4 on a host with 8 logical processors or more, else 2 (mkw-recomp's and nxnative's
// setup: libvpx decodes tile columns, and with row threading the rows of one tile, on them).
int vdec_threads_for(uint32_t logical_processors);

// The scripted decoder's packets (vdec_script.c): "MTFV", u16 width, u16 height, u8 seed, u8 flags (bit 0: shows a
// picture; bit 1: corrupt, send fails). Its picture: Y = (x + 2y + seed) & 0xff, Cb = (x + seed) & 0xff,
// Cr = (y + seed) & 0xff at chroma coordinates.
size_t vdec_script_packet(uint8_t *out, uint16_t w, uint16_t h, uint8_t seed, uint8_t flags);   // 12 bytes
uint8_t vdec_script_luma(uint32_t x, uint32_t y, uint8_t seed);
uint8_t vdec_script_chroma(int plane, uint32_t cx, uint32_t cy, uint8_t seed);   // plane 1 Cb, 2 Cr
