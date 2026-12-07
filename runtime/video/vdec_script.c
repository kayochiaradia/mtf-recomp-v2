// The scripted implementation of VideoDecoder: each packet says what picture it shows, so the decoder service
// (decoder.c) is tested without a codec library or the game: picture order, sizes, packets that show nothing, packets that
// fail. Every codec is "available" here. Also the codec names and the thread rule shared by the implementations.
// doc: docs/dev/reference/video-decoder.md#the-scripted-decoder
#include <stdlib.h>
#include <string.h>

#include "video_decoder.h"

const char *vcodec_name(VideoCodec k) {
    static const char *const names[VCODEC_N] = {"VP8", "VP9", "H.264", "AV1"};
    return (unsigned)k < VCODEC_N ? names[k] : "?";
}

int vdec_threads_for(uint32_t logical_processors) { return logical_processors >= 8 ? 4 : 2; }

uint8_t vdec_script_luma(uint32_t x, uint32_t y, uint8_t seed) { return (uint8_t)(x + 2 * y + seed); }
uint8_t vdec_script_chroma(int plane, uint32_t cx, uint32_t cy, uint8_t seed) {
    return (uint8_t)((plane == 1 ? cx : cy) + seed);
}

size_t vdec_script_packet(uint8_t *out, uint16_t w, uint16_t h, uint8_t seed, uint8_t flags) {
    memcpy(out, "MTFV", 4);
    out[4] = (uint8_t)w, out[5] = (uint8_t)(w >> 8), out[6] = (uint8_t)h, out[7] = (uint8_t)(h >> 8);
    out[8] = seed, out[9] = flags, out[10] = out[11] = 0;
    return 12;
}

struct VideoDecoder {
    uint8_t *planes;             // the last picture
    uint32_t w, h, cap;
    int ready;                   // a picture waits for receive
};

static int script_available(VideoCodec k, char *why, size_t cap) {
    (void)k, (void)why, (void)cap;
    return 1;
}

static VideoDecoder *script_open(VideoCodec k, int threads, char *why, size_t cap) {
    (void)k, (void)threads, (void)why, (void)cap;
    return calloc(1, sizeof(VideoDecoder));
}

static int script_send(VideoDecoder *d, const uint8_t *data, size_t size, char *err, size_t cap) {
    d->ready = 0;
    if (size < 12 || memcmp(data, "MTFV", 4) || (data[9] & 2)) {
        strncpy(err, "scripted: corrupt packet", cap);
        if (cap) err[cap - 1] = 0;
        return 0;
    }
    uint32_t w = data[4] | (uint32_t)data[5] << 8, h = data[6] | (uint32_t)data[7] << 8;
    uint8_t seed = data[8];
    if (!(data[9] & 1)) return 1;   // a packet that shows nothing (a hidden frame)
    uint32_t cw = (w + 1) / 2, ch = (h + 1) / 2, need = w * h + 2 * cw * ch;
    if (need > d->cap) {
        free(d->planes);
        if (!(d->planes = malloc(need ? need : 1))) {
            d->cap = 0;
            strncpy(err, "scripted: out of memory", cap);
            if (cap) err[cap - 1] = 0;
            return 0;
        }
        d->cap = need;
    }
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++) d->planes[y * w + x] = vdec_script_luma(x, y, seed);
    for (int p = 1; p < 3; p++) {
        uint8_t *o = d->planes + w * h + (size_t)(p - 1) * cw * ch;
        for (uint32_t y = 0; y < ch; y++)
            for (uint32_t x = 0; x < cw; x++) o[y * cw + x] = vdec_script_chroma(p, x, y, seed);
    }
    d->w = w, d->h = h, d->ready = 1;
    return 1;
}

static int script_receive(VideoDecoder *d, VdecPicture *out) {
    if (!d->ready) return 0;
    d->ready = 0;
    uint32_t cw = (d->w + 1) / 2, ch = (d->h + 1) / 2;
    *out = (VdecPicture){.w = d->w, .h = d->h, .colour = 2};
    out->plane[0] = d->planes, out->stride[0] = d->w;
    out->plane[1] = d->planes + d->w * d->h, out->stride[1] = cw;
    out->plane[2] = d->planes + d->w * d->h + cw * ch, out->stride[2] = cw;
    return 1;
}

static void script_reset(VideoDecoder *d) { d->ready = 0; }

static void script_close(VideoDecoder *d) {
    free(d->planes);
    free(d);
}

const VideoDecoderClass vdec_script_class = {
    .name = "scripted",
    .available = script_available,
    .open = script_open,
    .send = script_send,
    .receive = script_receive,
    .reset = script_reset,
    .close = script_close,
};
