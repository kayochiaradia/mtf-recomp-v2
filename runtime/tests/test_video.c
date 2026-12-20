// Self-tests of the video area without the game: the scripted and libvpx decoders (a 64x48 VP9 key frame, lossless,
// decoded to its exact pattern), the YCbCr conversion, image pools and their reads, native sync handles and sync point
// events, the decoder service (pictures into buffers in order, the event, the queue past 12 packets and its byte limit, end of stream, stop),
// and nn::codec's overrides on the SDK's own layout of the decoder type, as the game's movie library calls them.
// doc: docs/dev/reference/movies.md#self-tests
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kernel/kernel.h"
#include "selftest.h"
#include "video/decoder.h"
#include "video/guest_os.h"
#include "video/image_pool.h"
#include "video/native_sync.h"
#include "video/video.h"

#define P(x) ((uint64_t)(uintptr_t)(x))
enum { SVC_RESET = 0x17, SVC_WAIT = 0x18, SVC_CLOSE = 0x16 };
#define TIMEOUT 0xea01u   // svcWaitSynchronization: timed out

// 64x48, Y = (x + 2y) & 255, Cb = 4x + 16, Cr = 5y + 7 (chroma coordinates): ffmpeg's libvpx-vp9, -lossless 1, one frame.
static const uint8_t KEYFRAME[193] = {
    0x82, 0x49, 0x83, 0x42, 0x00, 0x03, 0xf0, 0x02, 0xf6, 0x00, 0x38, 0x24, 0x1c, 0x18, 0x00, 0x00,
    0x01, 0x90, 0x7d, 0x8f, 0xd7, 0xde, 0xf6, 0xfa, 0x2f, 0xaf, 0x8a, 0xe9, 0xa3, 0xaf, 0x16, 0x75,
    0xf3, 0xfc, 0x04, 0xeb, 0xb5, 0xdf, 0x5f, 0x75, 0xf7, 0x18, 0x00, 0x7f, 0x9a, 0x0e, 0xfd, 0x1b,
    0x9f, 0x4a, 0xdd, 0x24, 0xa3, 0x37, 0x18, 0x98, 0xb6, 0xfb, 0x9b, 0xf2, 0x28, 0x7f, 0x49, 0x2a,
    0x92, 0xcf, 0x1c, 0x75, 0xba, 0x93, 0x29, 0xe0, 0xbd, 0x21, 0x1a, 0x9f, 0x3f, 0x18, 0x7e, 0x35,
    0xf9, 0x99, 0xef, 0x3a, 0xb6, 0xe1, 0x6c, 0xa8, 0xec, 0x46, 0xed, 0x19, 0x1a, 0x5e, 0xe0, 0xd3,
    0x88, 0x94, 0x18, 0x2e, 0x23, 0x6f, 0x24, 0xec, 0x0a, 0x1a, 0x26, 0x23, 0x95, 0xb6, 0xad, 0x89,
    0x2b, 0xd6, 0x50, 0x07, 0xd8, 0x98, 0x92, 0x6a, 0x6d, 0xe5, 0x5f, 0x9d, 0x19, 0x72, 0x04, 0x8d,
    0x1e, 0x41, 0xb0, 0xea, 0xda, 0x1f, 0x8e, 0xd8, 0x6b, 0x91, 0x9d, 0x5b, 0x43, 0xf1, 0xdb, 0x0d,
    0x72, 0x33, 0xab, 0x68, 0x7e, 0x26, 0xc0, 0x02, 0x45, 0xb5, 0xaf, 0x1d, 0xd3, 0xbc, 0x3e, 0x8c,
    0xd9, 0x43, 0xbc, 0xe2, 0x36, 0xbc, 0xae, 0x4d, 0x23, 0x7e, 0x6b, 0xb0, 0x3c, 0x7d, 0x2d, 0x84,
    0x34, 0xf1, 0x28, 0xf0, 0x27, 0x26, 0xe9, 0x1c, 0x16, 0x96, 0x3c, 0x0b, 0xc4, 0x86, 0xc0, 0xde,
    0x80,
};

// ---- the decoders
static void t_decoders(Cpu *c) {
    (void)c;
    char why[256] = "";
    CHECK(!strcmp(vcodec_name(VCODEC_VP9), "VP9") && !strcmp(vcodec_name(VCODEC_AV1), "AV1"));
    CHECK_EQ(vdec_threads_for(16), 4);
    CHECK_EQ(vdec_threads_for(8), 4);
    CHECK_EQ(vdec_threads_for(4), 2);
    // libvpx: VP9 only; the key frame decodes to the exact pattern
    CHECK(vdec_vpx_class.available(VCODEC_VP9, why, sizeof why));
    CHECK(!vdec_vpx_class.available(VCODEC_AV1, why, sizeof why) && strstr(why, "decision 0009"));
    CHECK(!vdec_vpx_class.open(VCODEC_H264, 2, why, sizeof why));
    VideoDecoder *d = vdec_vpx_class.open(VCODEC_VP9, 2, why, sizeof why);
    CHECK(d != NULL);
    if (!d) return;
    VdecPicture pic;
    for (int round = 0; round < 2; round++) {   // again after a reset: a key frame starts the new stream
        CHECK(vdec_vpx_class.send(d, KEYFRAME, sizeof KEYFRAME, why, sizeof why));
        CHECK(vdec_vpx_class.receive(d, &pic));
        CHECK_EQ(pic.w, 64);
        CHECK_EQ(pic.h, 48);
        CHECK_EQ(pic.full_range, 0);
        int bad = 0;
        for (uint32_t y = 0; y < 48; y++)
            for (uint32_t x = 0; x < 64; x++) bad += pic.plane[0][y * pic.stride[0] + x] != (uint8_t)(x + 2 * y);
        for (uint32_t y = 0; y < 24; y++)
            for (uint32_t x = 0; x < 32; x++)
                bad += pic.plane[1][y * pic.stride[1] + x] != (uint8_t)(4 * x + 16) ||
                       pic.plane[2][y * pic.stride[2] + x] != (uint8_t)(5 * y + 7);
        CHECK_EQ(bad, 0);
        CHECK(!vdec_vpx_class.receive(d, &pic));   // one picture a packet
        vdec_vpx_class.reset(d);
    }
    CHECK(!vdec_vpx_class.send(d, KEYFRAME, 20, why, sizeof why));   // cut: an error with libvpx's reason
    CHECK(!strncmp(why, "libvpx: ", 8));
    vdec_vpx_class.close(d);
    // the scripted decoder: shown, hidden and corrupt packets
    VideoDecoder *s = vdec_script_class.open(VCODEC_AV1, 1, why, sizeof why);
    uint8_t pk[12];
    vdec_script_packet(pk, 6, 5, 3, 1);
    CHECK(vdec_script_class.send(s, pk, sizeof pk, why, sizeof why));
    CHECK(vdec_script_class.receive(s, &pic));
    CHECK(pic.w == 6 && pic.h == 5 && pic.stride[1] == 3);
    CHECK_EQ(pic.plane[0][4 * 6 + 5], vdec_script_luma(5, 4, 3));
    CHECK_EQ(pic.plane[2][2 * 3 + 1], vdec_script_chroma(2, 1, 2, 3));
    CHECK(!vdec_script_class.receive(s, &pic));
    vdec_script_packet(pk, 6, 5, 3, 0);
    CHECK(vdec_script_class.send(s, pk, sizeof pk, why, sizeof why) && !vdec_script_class.receive(s, &pic));
    vdec_script_packet(pk, 6, 5, 3, 3);
    CHECK(!vdec_script_class.send(s, pk, sizeof pk, why, sizeof why));
    vdec_script_class.close(s);
}

// ---- YCbCr to RGBA and the pools
static uint64_t g_write[4][2];
static int g_writes;
static void seen_write(uint64_t addr, uint64_t size) {
    if (g_writes < 4) g_write[g_writes][0] = addr, g_write[g_writes][1] = size;
    g_writes++;
}

static void t_pools(Cpu *c) {
    (void)c;
    CHECK_EQ(vpool_yuv_to_rgba(16, 128, 128, 709, 0), 0xff000000u);       // limited black
    CHECK_EQ(vpool_yuv_to_rgba(235, 128, 128, 709, 0), 0xffffffffu);      // limited white
    CHECK_EQ(vpool_yuv_to_rgba(255, 128, 128, 601, 1), 0xffffffffu);      // full white
    uint32_t red = vpool_yuv_to_rgba(63, 102, 240, 709, 0);               // BT.709 red, limited
    CHECK((red & 0xff) >= 253 && ((red >> 8) & 0xff) <= 2 && ((red >> 16) & 0xff) <= 2);
    uint32_t red601 = vpool_yuv_to_rgba(81, 90, 240, 601, 0);             // BT.601 red, limited
    CHECK((red601 & 0xff) >= 253 && ((red601 >> 8) & 0xff) <= 2 && ((red601 >> 16) & 0xff) <= 2);
    VdecPicture q = {.w = 1280, .h = 720, .colour = 0};
    CHECK_EQ(vpool_matrix(&q), 709);
    q.h = 540;
    CHECK_EQ(vpool_matrix(&q), 601);
    q.colour = 2;
    CHECK_EQ(vpool_matrix(&q), 709);
    q.colour = 5;
    CHECK_EQ(vpool_matrix(&q), 0);
    CHECK_EQ(vpool_image_size(64, 48, VFMT_NV12), 8192);    // 64 x 72 = 4608, to the next 4 KiB
    CHECK_EQ(vpool_image_size(2560, 1440, VFMT_NV12), 5529600);   // 2560 x 2160, a 4 KiB multiple already
    CHECK_EQ(vpool_image_size(65, 3, VFMT_NV12), 4096);
    CHECK_EQ(vpool_image_size(64, 48, VFMT_RGBA), 12288);
    CHECK_EQ(vpool_image_size(64, 48, 1), 0);
    // an NV12 pool of two images: a 7x5 scripted picture into image 1, read back whole and in part
    int before = vpool_count();
    VidPool p = {.mem = st_alloc(2 * 4096), .w = 8, .h = 6, .format = VFMT_NV12, .count = 2, .image_size = 4096};
    CHECK(vpool_add(&p));
    CHECK(p.image_handle != 0);
    VidPool f;
    uint32_t idx;
    CHECK(vpool_find(p.image_handle + 1, &f, &idx) && idx == 1 && f.mem == p.mem);
    CHECK(!vpool_find(p.image_handle + 2, &f, &idx));
    VideoDecoder *s = vdec_script_class.open(VCODEC_VP9, 1, NULL, 0);
    uint8_t pk[12];
    VdecPicture pic;
    char why[200];
    vdec_script_packet(pk, 7, 5, 9, 1);
    CHECK(vdec_script_class.send(s, pk, sizeof pk, why, sizeof why) && vdec_script_class.receive(s, &pic));
    vpool_set_write_hook(seen_write);
    g_writes = 0;
    vpool_write(&p, 1, &pic);
    CHECK(g_writes == 1 && g_write[0][0] == p.mem + 4096 && g_write[0][1] == 4096);   // the image, whole
    uint8_t luma[8 * 6], chroma[8 * 3];
    CHECK(vpool_read_nv12(&p, 1, 0, 0, 7, 5, luma, 8, sizeof luma, chroma, 8, sizeof chroma, why, sizeof why));
    // the read reports the spans it wrote in the caller's planes: 4 rows of pitch 8 + 7; 2 rows of pitch 8 + 8
    CHECK(g_writes == 3 && g_write[1][0] == (uint64_t)(uintptr_t)luma && g_write[1][1] == 8 * 4 + 7);
    CHECK(g_write[2][0] == (uint64_t)(uintptr_t)chroma && g_write[2][1] == 8 * 2 + 8);
    vpool_set_write_hook(NULL);
    int bad = 0;
    for (uint32_t y = 0; y < 5; y++)
        for (uint32_t x = 0; x < 7; x++) bad += luma[y * 8 + x] != vdec_script_luma(x, y, 9);
    for (uint32_t y = 0; y < 3; y++)
        for (uint32_t x = 0; x < 4; x++)
            bad += chroma[y * 8 + 2 * x] != vdec_script_chroma(1, x, y, 9) ||
                   chroma[y * 8 + 2 * x + 1] != vdec_script_chroma(2, x, y, 9);
    CHECK_EQ(bad, 0);
    uint8_t l2[4], c2[4];
    CHECK(vpool_read_nv12(&p, 1, 2, 2, 2, 2, l2, 2, 4, c2, 2, 2, why, sizeof why));   // a 2x2 region at 2,2
    CHECK(l2[0] == vdec_script_luma(2, 2, 9) && l2[3] == vdec_script_luma(3, 3, 9));
    CHECK(c2[0] == vdec_script_chroma(1, 1, 1, 9) && c2[1] == vdec_script_chroma(2, 1, 1, 9));
    CHECK(!vpool_read_nv12(&p, 1, 1, 0, 2, 2, l2, 2, 4, c2, 2, 2, why, sizeof why));    // odd position
    CHECK(!vpool_read_nv12(&p, 1, 0, 0, 9, 2, l2, 9, 99, c2, 10, 99, why, sizeof why));   // wider than the image
    CHECK(!vpool_read_nv12(&p, 1, 0, 0, 4, 4, l2, 4, 4, c2, 4, 4, why, sizeof why));     // planes too small
    CHECK(!vpool_read_nv12(&p, 2, 0, 0, 2, 2, l2, 2, 4, c2, 2, 2, why, sizeof why));     // no image 2
    CHECK(!vpool_read_rgba(&p, 1, 0, 0, 2, 2, l2, 8, 16, why, sizeof why));               // an NV12 pool
    // RGBA: the picture converted with the matrix it declares (the scripted decoder's pictures say BT.709)
    VidPool r = {.mem = st_alloc(4096), .w = 8, .h = 6, .format = VFMT_RGBA, .count = 1, .image_size = 4096};
    CHECK(vpool_add(&r));
    vpool_write(&r, 0, &pic);
    uint32_t px[2 * 2];
    CHECK(vpool_read_rgba(&r, 0, 4, 2, 2, 2, (uint8_t *)px, 8, sizeof px, why, sizeof why));
    CHECK_EQ(px[1], vpool_yuv_to_rgba(vdec_script_luma(5, 2, 9), vdec_script_chroma(1, 2, 1, 9),
                                      vdec_script_chroma(2, 2, 1, 9), 709, 0));
    CHECK(!vpool_read_nv12(&r, 0, 0, 0, 2, 2, l2, 2, 4, c2, 2, 2, why, sizeof why));
    vdec_script_class.close(s);
    vpool_remove(p.image_handle), vpool_remove(r.image_handle);
    CHECK_EQ(vpool_count(), before);
}

static int signalled(Cpu *c, uint32_t h) {
    uint64_t hs = st_alloc(8);
    *(uint32_t *)(uintptr_t)hs = h;
    return st_svc(c, SVC_WAIT, 4, (uint64_t)0, hs, (uint64_t)1, (uint64_t)0) == 0;
}

static uint32_t readable_handle(KObject *ev) {
    KObject *rd = kern_event_readable(ev);
    uint32_t h = 0;
    kern_handle_add(rd, &h);
    kern_obj_unref(rd);
    return h;
}

// ---- native sync handles and sync point events
static void t_nsync(Cpu *c) {
    uint8_t h[NSYNC_BYTES], empty[NSYNC_BYTES] = {0}, foreign[NSYNC_BYTES] = {1, 2, 3};
    int r = -1;
    CHECK(nsync_query(empty, &r) && r == 1);
    CHECK(!nsync_query(foreign, &r));
    nsync_make(h, 900, 3, 1);
    CHECK(nsync_query(h, &r) && r == 1);   // a decoder the table does not hold: nothing will fill it
    nsync_set(900, 3, 1, 0);
    CHECK(nsync_query(h, &r) && r == 0);
    KObject *ev = kern_event_new(0);
    uint32_t eh = readable_handle(ev);
    int slot = nsync_event_new(ev);
    CHECK(slot >= 0);
    CHECK(nsync_event_arm(slot, h));
    CHECK(!signalled(c, eh));
    nsync_set(900, 3, 1, 1);                // filled: reached, the armed event signalled
    CHECK(nsync_query(h, &r) && r == 1);
    CHECK(signalled(c, eh));
    nsync_event_cancel(slot);               // cleared
    CHECK(!signalled(c, eh));
    nsync_set(900, 3, 2, 0);                // given out again: generation 1 stays reached, 2 is not
    CHECK(nsync_query(h, &r) && r == 1);
    uint8_t h2[NSYNC_BYTES];
    nsync_make(h2, 900, 3, 2);
    CHECK(nsync_query(h2, &r) && r == 0);
    CHECK(nsync_event_arm(slot, h2));
    CHECK(!signalled(c, eh));
    nsync_forget(900);                      // its decoder gone
    CHECK(signalled(c, eh));
    nsync_event_cancel(slot);
    CHECK(nsync_event_arm(slot, empty));    // the empty handle: at once
    CHECK(signalled(c, eh));
    CHECK(!nsync_event_arm(slot, foreign));
    nsync_event_free(slot);
    st_svc(c, SVC_CLOSE, 1, eh);
}

// ---- the decoder service, with the scripted decoder
static void packet(VidDec *d, uint8_t seed, uint8_t flags, int64_t us, int eos, uint32_t want) {
    uint8_t pk[12];
    vdec_script_packet(pk, 16, 8, seed, flags);
    CHECK_EQ(vdec_submit(d, pk, sizeof pk, us, eos), want);
}

static void t_service(Cpu *c) {
    vdec_set_class(&vdec_script_class);
    VidPool p = {.mem = st_alloc(3 * 4096), .w = 16, .h = 8, .format = VFMT_NV12, .count = 3, .image_size = 4096};
    CHECK(vpool_add(&p));
    KObject *ev = kern_event_new(0);
    uint32_t eh = readable_handle(ev);
    char why[200];
    VidDec *d = vdec_open(VCODEC_VP9, 16, 8, ev, why, sizeof why);
    CHECK(d != NULL);
    if (!d) return;
    uint32_t id = vdec_id(d);
    CHECK(vdec_by_id(id) == d);
    CHECK(!signalled(c, eh));
    vdec_start(d);
    CHECK(signalled(c, eh));                // Start signals
    st_svc(c, SVC_RESET, 1, eh);
    for (uint32_t i = 0; i < 3; i++) CHECK_EQ(vdec_give(d, i, p.image_handle + i), 1);
    VidProps pr;
    CHECK(!vdec_props(d, 0, &pr));
    packet(d, 1, 1, 1000, 0, 0);
    packet(d, 2, 0, 2000, 0, 0);            // hidden: no output
    packet(d, 3, 1, 3000, 0, 0);
    CHECK(vdec_idle(d, 2000000000ull));
    CHECK(vdec_props(d, 0, &pr) && pr.w == 16 && pr.h == 8 && pr.time_ns == 1000000 && !pr.eos);
    CHECK(vdec_props(d, 1, &pr) && pr.time_ns == 3000000);   // in the order the buffers were given
    CHECK(!vdec_props(d, 2, &pr));
    CHECK(signalled(c, eh));                // room: fewer than 4 waiting
    uint8_t luma[16];
    uint8_t ch[16];
    CHECK(vpool_read_nv12(&p, 1, 0, 0, 16, 1, luma, 16, 16, ch, 16, 16, why, sizeof why));
    CHECK(luma[5] == vdec_script_luma(5, 0, 3));
    // end of stream on a packet that shows nothing: an output of its own with the last size
    packet(d, 4, 0, 4000, 1, 0);
    CHECK(vdec_idle(d, 2000000000ull));
    CHECK(vdec_props(d, 2, &pr) && pr.eos && pr.w == 16 && pr.time_ns == 4000000);
    // no buffer to fill: one picture is held and the packets queue, none refused (the game drops a refused packet:
    // 40 is past the 16 it sends at once after a jump); the event goes down at 4
    enum { BURST = 40 };
    st_svc(c, SVC_RESET, 1, eh);
    int taken = 0;
    for (int i = 0; i < BURST; i++) taken += vdec_submit(d, (uint8_t[12]){'M', 'T', 'F', 'V', 16, 0, 8, 0, 5, 1}, 12, 5000 + i, 0) == 0;
    CHECK_EQ(taken, BURST);
    CHECK(vdec_idle(d, 2000000000ull));   // the held picture needs a buffer
    CHECK_EQ(vdec_pending(d), BURST);
    CHECK(!signalled(c, eh));
    VidStats st;
    vdec_stats(d, &st);
    CHECK_EQ(st.refused, 0);
    CHECK_EQ(st.pending_max, BURST);
    // a buffer given back: the held picture goes in, one fewer waits
    CHECK_EQ(vdec_give(d, 0, p.image_handle), 2);
    CHECK(vdec_idle(d, 2000000000ull));   // the returned buffer must be published before the next wait
    CHECK_EQ(vdec_pending(d), BURST - 1);
    CHECK(vdec_props(d, 0, &pr) && pr.time_ns == 5000000);
    // the byte limit: input past VDEC_HOLD_BYTES is refused (3603); the end-of-stream packet, which has no bytes, never
    size_t big = VDEC_HOLD_BYTES / 2;
    uint8_t *junk = calloc(1, big);
    CHECK(junk != NULL);
    memcpy(junk, (uint8_t[12]){'M', 'T', 'F', 'V', 16, 0, 8, 0, 6, 1}, 12);
    CHECK_EQ(vdec_submit(d, junk, big, 9000, 0), 0);
    CHECK_EQ(vdec_submit(d, junk, big, 9001, 0), VDEC_RESULT_BUSY);
    CHECK_EQ(vdec_submit(d, NULL, 0, 9002, 1), 0);
    free(junk);
    vdec_stats(d, &st);
    CHECK_EQ(st.refused, 1);
    // stop: the waiting packets and the held picture are dropped
    vdec_stop(d);
    for (int i = 0; i < 200 && vdec_pending(d); i++) plat_sleep_ns(1000000);
    CHECK_EQ(vdec_pending(d), 0);
    vdec_close(d);
    CHECK(vdec_by_id(id) == NULL);
    kern_obj_unref(ev);
    st_svc(c, SVC_CLOSE, 1, eh);
    vpool_remove(p.image_handle);
    vdec_set_class(&vdec_vpx_class);
}

// ---- nn::codec's overrides on the SDK's decoder type, with fake nn::os functions
static struct { uint64_t attach, destroy, holder; int attached, destroyed, holders; uint32_t last_mode; } g_os;
static void fake_attach(Cpu *c) {   // (SystemEventType*, handle, managed, clear mode): keeps the handle in the type
    *(uint32_t *)(uintptr_t)c->x[0] = (uint32_t)c->x[1];
    g_os.last_mode = (uint32_t)c->x[3];
    g_os.attached++;
}
static void fake_destroy(Cpu *c) {
    st_svc(c, SVC_CLOSE, 1, (uint64_t)*(uint32_t *)(uintptr_t)c->x[0]);
    g_os.destroyed++;
}
static void fake_holder(Cpu *c) { *(uint64_t *)(uintptr_t)c->x[0] = c->x[1], g_os.holders++; }
static void os_setup(void) {
    g_os.attach = st_guest_fn("<selftest os attach>", fake_attach);
    g_os.destroy = st_guest_fn("<selftest os destroy>", fake_destroy);
    g_os.holder = st_guest_fn("<selftest os holder>", fake_holder);
}

static const OvrEntry *entry(const OvrEntry *t, int n, const char *part) {
    const OvrEntry *e = NULL;
    for (int i = 0; i < n; i++)
        if (strstr(t[i].symbol, part)) {
            CHECK(e == NULL);   // the part names one entry
            e = &t[i];
        }
    CHECK(e != NULL);
    return e;
}
static uint64_t ov(Cpu *c, const OvrEntry *e, const uint64_t *a, int n) {
    uint64_t sp = c->sp, stack = st_alloc(0x100);
    for (int i = 0; i < n; i++) {
        if (i < 8) c->x[i] = a[i];
        else *(uint64_t *)(uintptr_t)(stack + 8 * (uint64_t)(i - 8)) = a[i];
    }
    if (n > 8) c->sp = stack;
    if (e) e->fn(c);
    c->sp = sp;
    return c->x[0];
}
#define ARGS(...) (uint64_t[]){__VA_ARGS__}, (int)(sizeof((uint64_t[]){__VA_ARGS__}) / 8)
#define CODEC(part, ...) ov(c, entry(ov_codec_entries, ov_codec_count, part), ARGS(__VA_ARGS__))
#define POOL(part, ...) ov(c, entry(ov_pool_entries, ov_pool_count, part), ARGS(__VA_ARGS__))
#define SYNC(part, ...) ov(c, entry(ov_syncpt_entries, ov_syncpt_count, part), ARGS(__VA_ARGS__))
#define LD32G(a) (*(uint32_t *)(uintptr_t)(a))
#define LD64G(a) (*(uint64_t *)(uintptr_t)(a))

static void t_codec(Cpu *c) {
    vos_set(&(VosFns){g_os.attach, g_os.destroy, g_os.holder});
    vdec_set_class(&vdec_script_class);
    // the tables: unique names, each with why and test; VP9 served, the other three codecs trapped
    int traps = 0;
    for (int i = 0; i < ov_codec_count; i++) {
        CHECK(ov_codec_entries[i].why && ov_codec_entries[i].test && ov_codec_entries[i].fn);
        for (int j = 0; j < i; j++) CHECK(strcmp(ov_codec_entries[i].symbol, ov_codec_entries[j].symbol));
        traps += strstr(ov_codec_entries[i].why, "stops the run") != NULL;
    }
    CHECK_EQ(traps, 27);
    CODEC("video10InitializeEv");
    // the preference MakeDecodeImagePreference(16, 8, NV12 = 3, mode 1) fills: descriptor 1 << 32, size - 1
    uint64_t pref = st_alloc(64);
    LD64G(pref) = 1ull << 32, LD64G(pref + 8) = 15 | 7ull << 16;
    uint64_t out = st_alloc(16);
    CHECK_EQ(POOL("CalculateDecoderImagePoolBuffer", out, out + 8, pref, 1), 0);
    CHECK(LD64G(out) == 4096 && LD64G(out + 8) == 4096);
    uint64_t pools[3];
    for (int i = 0; i < 3; i++) {
        pools[i] = st_alloc(0x20);
        CHECK_EQ(POOL("InitializeDecoderImagePoolE", pools[i], st_alloc(4096), 4096, pref, 1, 1), 0);
        CHECK(LD32G(pools[i] + 8) == 1 && LD64G(pools[i] + 0x10) != 0);
    }
    // the decoder: the SDK's 0x260 bytes, cleared, the event bound auto-clear
    uint64_t dec = st_alloc(0x260);
    memset((void *)(uintptr_t)dec, 0xAA, 0x260);
    CHECK_EQ(CODEC("InitializeVp9DecoderEPNS0_14Vp9DecoderTypeEmttj", dec, 0, 16, 8, 60, 3, 3), 0);
    CHECK(LD64G(dec) != 0 && LD32G(dec + 0x9c) == 0 && LD32G(dec + 0x200) == 0);
    CHECK_EQ(g_os.last_mode, VOS_AUTO_CLEAR);
    uint32_t eh = LD32G(dec + 8);
    for (uint32_t i = 0; i < 3; i++) CHECK_EQ(CODEC("RegisterVp9", dec, i, pools[i], 0), 0);
    CHECK_EQ(CODEC("RegisterVp9", dec, 1, pools[1], 0), 0xfa26f);   // registered already
    CHECK(LD32G(dec + 0x9c) == 3 && LD32G(dec + 0x78) == 0 && LD32G(dec + 0x7c) == 1 && LD32G(dec + 0x80) == 2);
    CHECK(LD8(dec + 0x38) == 1 && LD32G(dec + 0x3c) == LD32G(pools[0] + 4));
    uint8_t want[NSYNC_BYTES];
    nsync_make(want, (uint32_t)LD64G(dec), 1, 1);
    CHECK(!memcmp((void *)(uintptr_t)(dec + 0xa0 + 16), want, NSYNC_BYTES));
    uint64_t props = st_alloc(32);
    CHECK_EQ(CODEC("GetVp9DecoderOutputBufferProperties", props, props + 2, props + 4, props + 6, props + 8, props + 16, dec, 0),
             VDEC_RESULT_NOT_READY);
    CHECK(!signalled(c, eh));
    CHECK_EQ(CODEC("StartVp9", dec), 0);
    CHECK(signalled(c, eh));
    // a sync point event on buffer 1's handle, as the movie library arms it
    uint64_t spe = st_alloc(0x80), holder = st_alloc(0x40);
    CHECK_EQ(SYNC("CreateSyncPointEvent", spe), 0);
    CHECK_EQ(g_os.last_mode, VOS_MANUAL_CLEAR);
    SYNC("InitializeMultiWaitHolder", holder, spe);
    CHECK(LD64G(holder) == spe && g_os.holders == 1);
    SYNC("CancelSyncPointEvent", spe);
    SYNC("RequestSyncPointEvent", spe, dec + 0xa0 + 16);
    uint32_t sh = LD32G(spe);
    CHECK(!signalled(c, sh));
    // two packets: a picture in buffer 0, then in buffer 1 (the time in microseconds, toward zero)
    uint8_t pk[12];
    vdec_script_packet(pk, 16, 8, 7, 1);
    uint64_t consumed = st_alloc(8);
    CHECK_EQ(CODEC("SubmitVp9", consumed, dec, P(pk), 12, 1000999, 0), 0);
    CHECK_EQ(LD64G(consumed), 12);
    vdec_script_packet(pk, 16, 8, 8, 1);
    CHECK_EQ(CODEC("SubmitVp9", consumed, dec, P(pk), 12, 2000000, 0), 0);
    CHECK(vdec_idle(vdec_by_id((uint32_t)LD64G(dec)), 2000000000ull));
    CHECK(signalled(c, sh));   // buffer 1 filled
    CHECK_EQ(SYNC("TryWaitNativeSync", dec + 0xa0), 1);
    CHECK_EQ(CODEC("GetVp9DecoderOutputBufferProperties", props, props + 2, props + 4, props + 6, props + 8, props + 16, dec, 0), 0);
    CHECK(LD16(props) == 16 && LD16(props + 2) == 8 && LD16(props + 4) == 16 && LD64G(props + 8) == 1000000 && !LD8(props + 16));
    CHECK_EQ(LD8(dec + 0x120), 1);   // cached
    // the picture as the movie library reads it: NV12, the luma at the buffer's start, the chroma after w x h
    uint64_t buf = st_alloc(16 * 8 * 3 / 2);
    CHECK_EQ(POOL("ReadDecoderOutputImageNv12", pools[1], 0, 0, 0, 16, 8, buf, 16, 128, buf + 128, 16, 64), 0);
    CHECK(*(uint8_t *)(uintptr_t)(buf + 3 * 16 + 9) == vdec_script_luma(9, 3, 8));
    CHECK(*(uint8_t *)(uintptr_t)(buf + 128 + 16 + 5) == vdec_script_chroma(2, 2, 1, 8));
    // release buffer 0 after an empty sync: back in the FIFO, a new handle, its properties dropped
    uint64_t lo = 0, hi = 0;
    CODEC("ReleaseVp9", dec, 0, lo, hi);
    CHECK(LD32G(dec + 0x9c) == 4 && LD32G(dec + 0x84) == 0 && LD8(dec + 0x120) == 0);
    nsync_make(want, (uint32_t)LD64G(dec), 0, 2);
    CHECK(!memcmp((void *)(uintptr_t)(dec + 0xa0), want, NSYNC_BYTES));
    CHECK_EQ(SYNC("TryWaitNativeSync", dec + 0xa0), 0);
    CHECK_EQ(CODEC("GetVp9DecoderOutputBufferProperties", props, props + 2, props + 4, props + 6, props + 8, props + 16, dec, 0),
             VDEC_RESULT_NOT_READY);
    CODEC("ReleaseVp9", dec, 7, lo, hi);   // not registered: nothing
    CHECK_EQ(LD32G(dec + 0x9c), 4);
    // end of stream with the last picture
    vdec_script_packet(pk, 16, 8, 9, 1);
    CHECK_EQ(CODEC("SubmitVp9", consumed, dec, P(pk), 12, 3000000, 1), 0);
    CHECK(vdec_idle(vdec_by_id((uint32_t)LD64G(dec)), 2000000000ull));
    CHECK_EQ(CODEC("GetVp9DecoderOutputBufferProperties", props, props + 2, props + 4, props + 6, props + 8, props + 16, dec, 2), 0);
    CHECK(LD8(props + 16) == 1 && LD64G(props + 8) == 3000000);
    CHECK_EQ(CODEC("StopVp9", dec), 0);
    // finalize: the event destroyed, the fields the SDK clears cleared; the decoder's handles all reached
    int destroyed = g_os.destroyed;
    CODEC("FinalizeVp9", dec);
    CHECK_EQ(g_os.destroyed, destroyed + 1);
    CHECK(LD64G(dec) == 0 && LD32G(dec + 0x9c) == 0 && LD8(dec + 0x38) == 0 && LD8(dec + 0x170) == 0);
    CHECK_EQ(SYNC("TryWaitNativeSync", spe + 0x40), 1);   // (zeros: the empty handle)
    SYNC("DestroySyncPointEvent", spe);
    CHECK_EQ(LD32G(spe + 0x30), 0);
    for (int i = 0; i < 3; i++) {
        POOL("FinalizeDecoderImagePool", pools[i]);
        CHECK(LD64G(pools[i]) == 0 && LD64G(pools[i] + 0x10) == 0);
    }
    // the work-buffer form of Initialize (nine arguments: the output format on the stack)
    CHECK_EQ(CODEC("InitializeVp9DecoderEPNS0_14Vp9DecoderTypeEPvmmttj", dec, st_alloc(4096), 4096, 0, 16, 8, 60, 3, 3), 0);
    CHECK(LD64G(dec) != 0);
    CODEC("FinalizeVp9", dec);
    CODEC("video8FinalizeEv");
    vdec_set_class(&vdec_vpx_class);
}

const SelfTest st_video[] = {
    {"video-decoders", NULL, t_decoders},
    {"video-pools", NULL, t_pools},
    {"video-sync", NULL, t_nsync},
    {"video-service", NULL, t_service},
    {"video-codec", os_setup, t_codec},
    {NULL, NULL, NULL},
};
