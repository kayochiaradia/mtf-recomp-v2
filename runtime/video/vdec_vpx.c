// The libvpx implementation of VideoDecoder: VP9, 8-bit 4:2:0 (profile 0, every movie of the game: decision 0009).
// libvpx 1.17.0 (BSD-3-Clause), built from its release by tools/build/deps.py for each CPU variant; it picks its SIMD
// paths by CPUID at run time. doc: docs/dev/reference/video-decoder.md
//
// Setup as mkw-recomp's runtime/sdk/ov/ov_codec.c vpx_open and nxnative's (docs/reference/movies.md, "One libvpx
// setup for both decoder paths"): the caller's thread count (vdec_threads_for) and row threading, so one 2560x1440
// picture decodes in 2.9 ms on average on 4 threads here (docs/dev/reference/video-decoder.md#measurements).
#include <stdio.h>
#include <stdlib.h>

#include "dispatch.h"
#include "video_decoder.h"

#include <vpx/vp8dx.h>
#include <vpx/vpx_decoder.h>

struct VideoDecoder {
    vpx_codec_ctx_t ctx;
    int threads;
    vpx_codec_iter_t iter;
};

static int vpx_available(VideoCodec k, char *why, size_t cap) {
    if (k == VCODEC_VP9) return 1;
    snprintf(why, cap, "%s: this build decodes VP9 only (libvpx); no movie of the game uses %s (decision 0009)",
             vcodec_name(k), vcodec_name(k));
    return 0;
}

static int vpx_init(VideoDecoder *d, char *why, size_t cap) {
    vpx_codec_dec_cfg_t cfg = {.threads = (unsigned)d->threads};
    if (vpx_codec_dec_init(&d->ctx, vpx_codec_vp9_dx(), &cfg, 0) != VPX_CODEC_OK) {
        snprintf(why, cap, "libvpx: vpx_codec_dec_init: %s", vpx_codec_error(&d->ctx));
        return 0;
    }
    vpx_codec_control(&d->ctx, VP9D_SET_ROW_MT, 1);
    d->iter = NULL;
    return 1;
}

static VideoDecoder *vpx_open(VideoCodec k, int threads, char *why, size_t cap) {
    if (!vpx_available(k, why, cap)) return NULL;
    VideoDecoder *d = calloc(1, sizeof *d);
    if (!d) {
        snprintf(why, cap, "out of memory");
        return NULL;
    }
    d->threads = threads < 1 ? 1 : threads;
    if (!vpx_init(d, why, cap)) {
        free(d);
        return NULL;
    }
    return d;
}

static int vpx_send(VideoDecoder *d, const uint8_t *data, size_t size, char *err, size_t cap) {
    d->iter = NULL;
    if (vpx_codec_decode(&d->ctx, data, (unsigned)size, NULL, 0) == VPX_CODEC_OK) return 1;
    const char *detail = vpx_codec_error_detail(&d->ctx);
    snprintf(err, cap, "libvpx: %s%s%s", vpx_codec_error(&d->ctx), detail ? ": " : "", detail ? detail : "");
    return 0;
}

static int vpx_receive(VideoDecoder *d, VdecPicture *out) {
    const vpx_image_t *img;
    while ((img = vpx_codec_get_frame(&d->ctx, &d->iter)) != NULL) {
        if (img->fmt != VPX_IMG_FMT_I420)   // profiles 1-3 (4:2:2, 4:4:4, high bit depth): no movie of the game
            rt_fatal("libvpx: a VP9 picture in layout %#x, not 8-bit 4:2:0 (no movie of the game is: decision 0009)",
                     (unsigned)img->fmt);
        *out = (VdecPicture){.w = img->d_w, .h = img->d_h, .colour = (int)img->cs,
                             .full_range = img->range == VPX_CR_FULL_RANGE};
        for (int p = 0; p < 3; p++) out->plane[p] = img->planes[p], out->stride[p] = (uint32_t)img->stride[p];
        return 1;
    }
    return 0;
}

static void vpx_reset(VideoDecoder *d) {
    char why[160];
    vpx_codec_destroy(&d->ctx);
    if (!vpx_init(d, why, sizeof why)) {
        // the same call succeeded at open; a failure here leaves a decoder that refuses every packet (each send fails
        // with libvpx's reason, which the caller logs)
        d->ctx = (vpx_codec_ctx_t){0};
    }
}

static void vpx_close(VideoDecoder *d) {
    if (d->ctx.iface) vpx_codec_destroy(&d->ctx);
    free(d);
}

const VideoDecoderClass vdec_vpx_class = {
    .name = "libvpx",
    .available = vpx_available,
    .open = vpx_open,
    .send = vpx_send,
    .receive = vpx_receive,
    .reset = vpx_reset,
    .close = vpx_close,
};
