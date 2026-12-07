// nn::codec's video decoders, overridden by name (decision 0009): the SDK's client of the decoder service, kept to the
// SDK's own layout of Vp9DecoderType so that its lifted Acquire…OutputBuffer and Get…SubmissionReadyEvent run as they
// are. doc: docs/dev/reference/movies.md#the-client
//
// What the console does (measured in the game's sdk, 20.5.17, docs/dev/game/movies.md#the-sdk-protocol): every call
// below is a request to the decoder service (VideoDecService, reached through nn::codec::video's shim and the graphics
// service's session, which this runtime does not have: decision 0007), except Acquire and GetSubmissionReadyEvent,
// which only read the decoder type. The decoder type, 0x260 bytes:
//   +0x00 the service session;  +0x08 the submission-ready SystemEventType (0x30 bytes);
//   +0x38 + 8i {u8 registered, u32 native image handle at +4}, i < 8;
//   +0x78 a FIFO of 8 u32 buffer indices, its head at +0x98, its count at +0x9c (Acquire pops it; 3604 when empty);
//   +0xa0 + 16i buffer i's NativeSyncHandle;  +0x120 + 40i buffer i's cached properties.
// What we do: the same layout, the service being decoder.c (+0x00 holds our decoder's id); the event is a kernel event
// the decoder's thread signals, bound with the SDK's own AttachReadableHandleToSystemEvent as the SDK binds the
// service's handle. VP9 is decoded; VP8, H.264 and AV1 are imported by the game but none of its 164 movies uses them
// (docs/dev/game/movies.md), so each of their entry points stops the run naming itself.
#include "video.h"

#include <stdio.h>
#include <string.h>

#include "abi.h"
#include "base/log.h"
#include "decoder.h"
#include "dispatch.h"
#include "guest_os.h"
#include "native_sync.h"

#define DEC_SIZE 0x260
#define DEC_EVENT 0x08
#define DEC_REG 0x38
#define DEC_FIFO 0x78
#define DEC_HEAD 0x98
#define DEC_COUNT 0x9c
#define DEC_SYNC 0xa0
#define DEC_PROPS 0x120
#define PROPS_STRIDE 40
#define RESULT_ALREADY_REGISTERED 0xfa26fu   // Register on a registered index: the SDK's own answer, no request

static int g_library;   // nn::codec::video::Initialize calls not yet finalized

static void video_initialize(Cpu *c) {
    (void)c;
    if (!g_library++) rt_log("video: nn::codec::video initialized (host decoders: %s)", vdec_class()->name);
}
static void video_finalize(Cpu *c) {
    (void)c;
    if (g_library) g_library--;
}

static VidDec *dec_of(uint64_t dec, const char *proc) {
    VidDec *d = vdec_by_id((uint32_t)LD64(dec));
    if (!d) rt_fatal("nn::codec::%s: %#llx is not an initialized decoder", proc, (unsigned long long)dec);
    return d;
}

static uint32_t dec_init(Cpu *c, VideoCodec k, uint64_t dec, uint32_t w, uint32_t h, uint32_t arg, uint32_t in_fmt,
                         uint32_t out_fmt, const char *form) {
    if (!g_library) rt_fatal("nn::codec::Initialize%sDecoder before nn::codec::video::Initialize", vcodec_name(k));
    memset((void *)(uintptr_t)dec, 0, DEC_SIZE);
    KObject *ev = kern_event_new(0);
    char why[200];
    VidDec *d = vdec_open(k, w, h, ev, why, sizeof why);
    if (!d) rt_fatal("nn::codec::Initialize%sDecoder: %s", vcodec_name(k), why);
    vos_attach(c, dec + DEC_EVENT, ev, VOS_AUTO_CLEAR);
    kern_obj_unref(ev);   // the decoder keeps its own reference
    ST64(dec, vdec_id(d));
    rt_log("video: nn::codec decoder %#llx (%s, %s): %ux%u, argument %u, input format %u, output format %u -> host "
           "decoder %u",
           (unsigned long long)dec, vcodec_name(k), form, w, h, arg, in_fmt, out_fmt, vdec_id(d));
    return 0;
}

// nn::Result InitializeVp9Decoder(Vp9DecoderType*, void *work, size_t work_size, size_t, u16 w, u16 h, u32,
//                                 VideoDecoderInputFormat, VideoDecoderOutputFormat)   (work memory: transfer memory)
static void vp9_init_work(Cpu *c) {
    ret_x(c, dec_init(c, VCODEC_VP9, arg_x(c, 0), (uint16_t)arg_x(c, 4), (uint16_t)arg_x(c, 5), (uint32_t)arg_x(c, 6),
                      (uint32_t)arg_x(c, 7), (uint32_t)arg_x(c, 8), "work buffer"));
}
// nn::Result InitializeVp9Decoder(Vp9DecoderType*, size_t, u16 w, u16 h, u32, input format, output format)
static void vp9_init_remote(Cpu *c) {
    ret_x(c, dec_init(c, VCODEC_VP9, arg_x(c, 0), (uint16_t)arg_x(c, 2), (uint16_t)arg_x(c, 3), (uint32_t)arg_x(c, 4),
                      (uint32_t)arg_x(c, 5), (uint32_t)arg_x(c, 6), "remote memory"));
}

// void FinalizeVp9Decoder(Vp9DecoderType*): destroys the event, ends the service's decoder, clears what the SDK clears.
static void vp9_finalize(Cpu *c) {
    uint64_t dec = arg_x(c, 0);
    VidDec *d = dec_of(dec, "FinalizeVp9Decoder");
    vos_destroy(c, dec + DEC_EVENT);
    vdec_close(d);
    memset((void *)(uintptr_t)(dec + DEC_FIFO), 0, 0x28);   // FIFO, head, count
    for (int i = 0; i < VDEC_BUFFERS; i++) ST8(dec + DEC_REG + 8 * i, 0), ST8(dec + DEC_PROPS + PROPS_STRIDE * i, 0);
    ST64(dec, 0);
}

static void vp9_start(Cpu *c) {
    vdec_start(dec_of(arg_x(c, 0), "StartVp9Decoder"));
    ret_x(c, 0);
}
static void vp9_stop(Cpu *c) {
    vdec_stop(dec_of(arg_x(c, 0), "StopVp9Decoder"));
    ret_x(c, 0);
}

// nn::Result SubmitVp9DecoderInputBuffer(u64 *out, Vp9DecoderType*, const void *data, size_t size, TimeSpan, bool eos)
// The SDK sends the time in microseconds (the TimeSpan's nanoseconds / 1000, toward zero) and stores a 64-bit answer
// at *out; what that answer means was not measured: we answer the bytes taken, and the game's movie library does not
// read it (main+0x89258).
static void vp9_submit(Cpu *c) {
    VidDec *d = dec_of(arg_x(c, 1), "SubmitVp9DecoderInputBuffer");
    if (!vdec_started(d)) rt_fatal("nn::codec::SubmitVp9DecoderInputBuffer before StartVp9Decoder (not established)");
    uint64_t size = arg_x(c, 3);
    int64_t time_us = (int64_t)arg_x(c, 4) / 1000;
    uint32_t r = vdec_submit(d, arg_p(c, 2), (size_t)size, time_us, (int)(arg_x(c, 5) & 1));
    if (!r) ST64(arg_x(c, 0), size);
    ret_x(c, r);
}

static void fifo_push(uint64_t dec, uint32_t index) {
    uint32_t n = LD32(dec + DEC_COUNT);
    if (n == VDEC_BUFFERS) rt_fatal("nn::codec: the decoder's buffer FIFO is full (the SDK aborts here)");
    ST32(dec + DEC_FIFO + 4 * ((LD32(dec + DEC_HEAD) + n) & 7), index);
    ST32(dec + DEC_COUNT, n + 1);
}

static void put_sync(uint64_t dec, VidDec *d, uint32_t index, uint32_t gen) {
    uint8_t h[NSYNC_BYTES];
    nsync_make(h, vdec_id(d), index, gen);
    memcpy((void *)(uintptr_t)(dec + DEC_SYNC + 16 * index), h, NSYNC_BYTES);
}

// nn::Result RegisterVp9DecoderBuffer(Vp9DecoderType*, u32 index, VideoDecoderImagePoolType *pool, u32 image)
static void vp9_register(Cpu *c) {
    uint64_t dec = arg_x(c, 0), pool = arg_x(c, 2);
    uint32_t index = (uint32_t)arg_x(c, 1), image = LD32(pool + 4) + (uint32_t)arg_x(c, 3);
    if (index >= VDEC_BUFFERS) rt_fatal("nn::codec::RegisterVp9DecoderBuffer: index %u", index);
    VidDec *d = dec_of(dec, "RegisterVp9DecoderBuffer");
    if (LD8(dec + DEC_REG + 8 * index)) {
        ret_x(c, RESULT_ALREADY_REGISTERED);
        return;
    }
    ST8(dec + DEC_REG + 8 * index, 1);
    ST32(dec + DEC_REG + 8 * index + 4, image);
    put_sync(dec, d, index, vdec_give(d, index, image));
    fifo_push(dec, index);
    ret_x(c, 0);
}

// void ReleaseVp9DecoderOutputBuffer(Vp9DecoderType*, u32 index, NativeSyncHandle after): the buffer goes back to
// the decoder to fill once `after` is reached (the GPU is done reading it), and back into the FIFO at once with a new
// sync handle; its cached properties are dropped.
static void vp9_release(Cpu *c) {
    uint64_t dec = arg_x(c, 0);
    uint32_t index = (uint32_t)arg_x(c, 1);
    if (index >= VDEC_BUFFERS || !LD8(dec + DEC_REG + 8 * index)) return;
    VidDec *d = dec_of(dec, "ReleaseVp9DecoderOutputBuffer");
    uint8_t after[NSYNC_BYTES];
    uint64_t lo = arg_x(c, 2), hi = arg_x(c, 3);
    memcpy(after, &lo, 8), memcpy(after + 8, &hi, 8);
    int reached;
    if (!nsync_query(after, &reached) || !reached)
        rt_fatal("nn::codec::ReleaseVp9DecoderOutputBuffer: waits for sync %016llx%016llx, which %s (what the "
                 "service does then was not established)",
                 (unsigned long long)hi, (unsigned long long)lo, reached ? "this runtime did not make" : "is not reached");
    put_sync(dec, d, index, vdec_give(d, index, LD32(dec + DEC_REG + 8 * index + 4)));
    fifo_push(dec, index);
    ST8(dec + DEC_PROPS + PROPS_STRIDE * index, 0);
}

// nn::Result GetVp9DecoderOutputBufferProperties(u16 *w, u16 *h, u16 *w2, u16 *h2, TimeSpan*, bool *eos,
//                                                 Vp9DecoderType*, u32 index): 3604 until the buffer is filled.
static void vp9_props(Cpu *c) {
    uint64_t dec = arg_x(c, 6);
    uint32_t index = (uint32_t)arg_x(c, 7);
    if (index >= VDEC_BUFFERS) rt_fatal("nn::codec::GetVp9DecoderOutputBufferProperties: index %u", index);
    uint64_t cache = dec + DEC_PROPS + PROPS_STRIDE * index;
    if (!LD8(cache)) {
        VidProps p;
        if (!vdec_props(dec_of(dec, "GetVp9DecoderOutputBufferProperties"), index, &p)) {
            ret_x(c, VDEC_RESULT_NOT_READY);
            return;
        }
        ST32(cache + 8, p.w), ST32(cache + 12, p.h), ST32(cache + 16, p.w2), ST32(cache + 20, p.h2);
        ST64(cache + 0x18, (uint64_t)p.time_ns);
        ST8(cache + 0x20, p.eos);
        ST8(cache, 1);
    }
    ST16(arg_x(c, 0), LD32(cache + 8)), ST16(arg_x(c, 1), LD32(cache + 12));
    ST16(arg_x(c, 2), LD32(cache + 16)), ST16(arg_x(c, 3), LD32(cache + 20));
    ST64(arg_x(c, 4), LD64(cache + 0x18));
    ST8(arg_x(c, 5), LD8(cache + 0x20));
    ret_x(c, 0);
}

// ---- the codecs the game imports but does not use: each entry point stops the run with its name
static _Noreturn void unused_codec(const char *proc) {
    rt_fatal("nn::codec::%s: this codec is imported but none of the game's movies uses it, so the runtime does not "
             "decode it (decision 0009, docs/dev/game/movies.md)",
             proc);
}
#define TRAP(fn, proc) static void fn(Cpu *c) { (void)c; unused_codec(proc); }
#define CODEC_TRAPS(K)                                                                                                 \
    TRAP(K##_init_work, "Initialize" #K "Decoder (work buffer)")                                                       \
    TRAP(K##_init_remote, "Initialize" #K "Decoder")                                                                   \
    TRAP(K##_finalize, "Finalize" #K "Decoder")                                                                        \
    TRAP(K##_start, "Start" #K "Decoder")                                                                              \
    TRAP(K##_stop, "Stop" #K "Decoder")                                                                                \
    TRAP(K##_submit, "Submit" #K "DecoderInputBuffer")                                                                 \
    TRAP(K##_register, "Register" #K "DecoderBuffer")                                                                  \
    TRAP(K##_release, "Release" #K "DecoderOutputBuffer")                                                              \
    TRAP(K##_props, "Get" #K "DecoderOutputBufferProperties")
CODEC_TRAPS(Vp8)
CODEC_TRAPS(H264)
CODEC_TRAPS(Av1)

#define WHY "nn::codec's video API requests the decoder service through the graphics service's session, which this runtime does not have (decision 0007); the service is the host's (decision 0009)"
#define WHY_LIB "nn::codec::video's shim opens the decoder service through the graphics service (null here: decision 0007)"
#define WHY_TRAP "a codec none of the game's movies uses (decision 0009): stops the run naming the call"
#define TEST "test_video"
const OvrEntry ov_codec_entries[] = {
    {"_ZN2nn5codec5video10InitializeEv", video_initialize, WHY_LIB, TEST},
    {"_ZN2nn5codec5video8FinalizeEv", video_finalize, WHY_LIB, TEST},
    {"_ZN2nn5codec20InitializeVp9DecoderEPNS0_14Vp9DecoderTypeEPvmmttjNS0_23VideoDecoderInputFormatENS0_24VideoDecoderOutputFormatE", vp9_init_work, WHY, TEST},
    {"_ZN2nn5codec20InitializeVp9DecoderEPNS0_14Vp9DecoderTypeEmttjNS0_23VideoDecoderInputFormatENS0_24VideoDecoderOutputFormatE", vp9_init_remote, WHY, TEST},
    {"_ZN2nn5codec18FinalizeVp9DecoderEPNS0_14Vp9DecoderTypeE", vp9_finalize, WHY, TEST},
    {"_ZN2nn5codec15StartVp9DecoderEPNS0_14Vp9DecoderTypeE", vp9_start, WHY, TEST},
    {"_ZN2nn5codec14StopVp9DecoderEPNS0_14Vp9DecoderTypeE", vp9_stop, WHY, TEST},
    {"_ZN2nn5codec27SubmitVp9DecoderInputBufferEPmPNS0_14Vp9DecoderTypeEPKvmNS_8TimeSpanEb", vp9_submit, WHY, TEST},
    {"_ZN2nn5codec24RegisterVp9DecoderBufferEPNS0_14Vp9DecoderTypeEjPNS0_25VideoDecoderImagePoolTypeEj", vp9_register, WHY, TEST},
    {"_ZN2nn5codec29ReleaseVp9DecoderOutputBufferEPNS0_14Vp9DecoderTypeEjNS_2gs16NativeSyncHandleE", vp9_release, WHY, TEST},
    {"_ZN2nn5codec35GetVp9DecoderOutputBufferPropertiesEPtS1_S1_S1_PNS_8TimeSpanEPbPNS0_14Vp9DecoderTypeEj", vp9_props, WHY, TEST},

    {"_ZN2nn5codec20InitializeVp8DecoderEPNS0_14Vp8DecoderTypeEPvmmttjNS0_23VideoDecoderInputFormatENS0_24VideoDecoderOutputFormatE", Vp8_init_work, WHY_TRAP, TEST},
    {"_ZN2nn5codec20InitializeVp8DecoderEPNS0_14Vp8DecoderTypeEmttjNS0_23VideoDecoderInputFormatENS0_24VideoDecoderOutputFormatE", Vp8_init_remote, WHY_TRAP, TEST},
    {"_ZN2nn5codec18FinalizeVp8DecoderEPNS0_14Vp8DecoderTypeE", Vp8_finalize, WHY_TRAP, TEST},
    {"_ZN2nn5codec15StartVp8DecoderEPNS0_14Vp8DecoderTypeE", Vp8_start, WHY_TRAP, TEST},
    {"_ZN2nn5codec14StopVp8DecoderEPNS0_14Vp8DecoderTypeE", Vp8_stop, WHY_TRAP, TEST},
    {"_ZN2nn5codec27SubmitVp8DecoderInputBufferEPmPNS0_14Vp8DecoderTypeEPKvmNS_8TimeSpanEb", Vp8_submit, WHY_TRAP, TEST},
    {"_ZN2nn5codec24RegisterVp8DecoderBufferEPNS0_14Vp8DecoderTypeEjPNS0_25VideoDecoderImagePoolTypeEj", Vp8_register, WHY_TRAP, TEST},
    {"_ZN2nn5codec29ReleaseVp8DecoderOutputBufferEPNS0_14Vp8DecoderTypeEjNS_2gs16NativeSyncHandleE", Vp8_release, WHY_TRAP, TEST},
    {"_ZN2nn5codec35GetVp8DecoderOutputBufferPropertiesEPtS1_S1_S1_PNS_8TimeSpanEPbPNS0_14Vp8DecoderTypeEj", Vp8_props, WHY_TRAP, TEST},

    {"_ZN2nn5codec21InitializeH264DecoderEPNS0_15H264DecoderTypeEPvmmttjNS0_23VideoDecoderInputFormatENS0_24VideoDecoderOutputFormatEPKvm", H264_init_work, WHY_TRAP, TEST},
    {"_ZN2nn5codec21InitializeH264DecoderEPNS0_15H264DecoderTypeEmttjNS0_23VideoDecoderInputFormatENS0_24VideoDecoderOutputFormatEPKvm", H264_init_remote, WHY_TRAP, TEST},
    {"_ZN2nn5codec19FinalizeH264DecoderEPNS0_15H264DecoderTypeE", H264_finalize, WHY_TRAP, TEST},
    {"_ZN2nn5codec16StartH264DecoderEPNS0_15H264DecoderTypeE", H264_start, WHY_TRAP, TEST},
    {"_ZN2nn5codec15StopH264DecoderEPNS0_15H264DecoderTypeE", H264_stop, WHY_TRAP, TEST},
    {"_ZN2nn5codec28SubmitH264DecoderInputBufferEPmPNS0_15H264DecoderTypeEPKvmNS_8TimeSpanEb", H264_submit, WHY_TRAP, TEST},
    {"_ZN2nn5codec25RegisterH264DecoderBufferEPNS0_15H264DecoderTypeEjPNS0_25VideoDecoderImagePoolTypeEj", H264_register, WHY_TRAP, TEST},
    {"_ZN2nn5codec30ReleaseH264DecoderOutputBufferEPNS0_15H264DecoderTypeEjNS_2gs16NativeSyncHandleE", H264_release, WHY_TRAP, TEST},
    {"_ZN2nn5codec36GetH264DecoderOutputBufferPropertiesEPtS1_S1_S1_PNS_8TimeSpanEPbPNS0_15H264DecoderTypeEj", H264_props, WHY_TRAP, TEST},

    {"_ZN2nn5codec20InitializeAv1DecoderEPNS0_14Av1DecoderTypeEPvmmttjNS0_23VideoDecoderInputFormatENS0_24VideoDecoderOutputFormatE", Av1_init_work, WHY_TRAP, TEST},
    {"_ZN2nn5codec20InitializeAv1DecoderEPNS0_14Av1DecoderTypeEmttjNS0_23VideoDecoderInputFormatENS0_24VideoDecoderOutputFormatE", Av1_init_remote, WHY_TRAP, TEST},
    {"_ZN2nn5codec18FinalizeAv1DecoderEPNS0_14Av1DecoderTypeE", Av1_finalize, WHY_TRAP, TEST},
    {"_ZN2nn5codec15StartAv1DecoderEPNS0_14Av1DecoderTypeE", Av1_start, WHY_TRAP, TEST},
    {"_ZN2nn5codec14StopAv1DecoderEPNS0_14Av1DecoderTypeE", Av1_stop, WHY_TRAP, TEST},
    {"_ZN2nn5codec27SubmitAv1DecoderInputBufferEPmPNS0_14Av1DecoderTypeEPKvmNS_8TimeSpanEb", Av1_submit, WHY_TRAP, TEST},
    {"_ZN2nn5codec24RegisterAv1DecoderBufferEPNS0_14Av1DecoderTypeEjPNS0_25VideoDecoderImagePoolTypeEj", Av1_register, WHY_TRAP, TEST},
    {"_ZN2nn5codec29ReleaseAv1DecoderOutputBufferEPNS0_14Av1DecoderTypeEjNS_2gs16NativeSyncHandleE", Av1_release, WHY_TRAP, TEST},
    {"_ZN2nn5codec35GetAv1DecoderOutputBufferPropertiesEPtS1_S1_S1_PNS_8TimeSpanEPbPNS0_14Av1DecoderTypeEj", Av1_props, WHY_TRAP, TEST},
};
const int ov_codec_count = (int)(sizeof ov_codec_entries / sizeof *ov_codec_entries);
