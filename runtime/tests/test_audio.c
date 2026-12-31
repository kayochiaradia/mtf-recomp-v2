// Self-tests of the audio path without the game: the speaker layout, the WAV capture, the null sink's clock, the
// ADSP's command list walk and DeviceSink output, transfer memory between the application and the system process,
// auddmg:u, and aud:u's forwarding of each argument kind to a server object (a fake one, made of host functions).
// doc: docs/dev/reference/audio.md#self-tests
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "audio/adsp.h"
#include "audio/layout.h"
#include "audio/sink.h"
#include "audio/sound_group.h"
#include "audio/volume.h"
#include "base/cfg.h"
#include "base/result.h"
#include "kernel/kernel.h"
#include "platform/platform.h"
#include "selftest.h"
#include "services/aud_server.h"
#include "services/services.h"

// ---- the speaker layout
static void t_layout(Cpu *c) {
    (void)c;
    CHECK_EQ(layout_parse("auto"), LAYOUT_AUTO);
    CHECK_EQ(layout_parse("5.1"), LAYOUT_SURROUND);
    CHECK_EQ(layout_parse("mono"), LAYOUT_MONO);
    CHECK_EQ(layout_parse("stereo"), LAYOUT_STEREO);
    CHECK_EQ((uint64_t)(int64_t)layout_parse("7.1"), (uint64_t)-1);
    CHECK_EQ(layout_channels(LAYOUT_AUTO, 0), 2);
    CHECK_EQ(layout_channels(LAYOUT_AUTO, 8), 6);
    CHECK_EQ(layout_channels(LAYOUT_AUTO, 2), 2);
    CHECK_EQ(layout_channels(LAYOUT_SURROUND, 2), 6);
    CHECK_EQ(layout_channels(LAYOUT_MONO, 6), 1);
    // 6 to 2: front + (center + surround) / sqrt 2, LFE dropped; 46341 / 65536 = 0.70711
    const int32_t six[12] = {1000, -1000, 2000, 30000, 4000, -4000, 30000, 30000, 30000, 0, 30000, 30000};
    int16_t two[4];
    layout_convert(six, 6, two, 2, 2);
    CHECK_EQ((uint16_t)two[0], (uint16_t)(int16_t)(1000 + ((6000ll * 46341) >> 16)));
    CHECK_EQ((uint16_t)two[1], (uint16_t)(int16_t)(-1000 + ((-2000ll * 46341) >> 16)));
    CHECK_EQ(two[2], 32767);   // clamped
    CHECK_EQ(two[3], 32767);
    int16_t same[6];
    layout_convert(six, 6, same, 6, 1);   // 6 to 6: as it is
    CHECK(same[0] == 1000 && same[1] == -1000 && same[2] == 2000 && same[3] == 30000 && same[5] == -4000);
    const int32_t st[4] = {100, 301, -40000, 7};
    int16_t mono[2], wide[12];
    layout_convert(st, 2, mono, 1, 2);    // 2 to 1: the average
    CHECK_EQ(mono[0], 200);
    CHECK_EQ((uint16_t)mono[1], (uint16_t)(int16_t)((-40000 + 7) / 2));
    layout_convert(st, 2, wide, 6, 2);    // 2 to 6: the front pair, the rest silent
    CHECK(wide[0] == 100 && wide[1] == 301 && wide[2] == 0 && wide[5] == 0 && wide[6] == -32768 && wide[7] == 7);
}

// ---- the player's volume
static void t_volume(Cpu *c) {
    (void)c;
    CHECK(volume_wanted(100, 0, 1, 0) == 1 && volume_wanted(100, 1, 1, 1) == 1);
    CHECK(volume_wanted(100, 1, 1, 0) == 0);    // another window is active
    CHECK(volume_wanted(100, 1, 0, 0) == 1);    // a run with no window is not in the background
    CHECK(volume_wanted(0, 0, 1, 1) == 0 && volume_wanted(50, 0, 1, 1) == 0.25f && volume_wanted(900, 0, 1, 1) == 1);
    int16_t pcm[480], full[480];
    for (int i = 0; i < 480; i++) full[i] = pcm[i] = (int16_t)(i % 2 ? 32767 : -32768);
    float gain = 1;
    volume_apply(pcm, 2, 240, &gain, 1);
    CHECK(!memcmp(pcm, full, sizeof pcm) && gain == 1);
    volume_apply(pcm, 2, 240, &gain, 0);        // down over the frame, no step larger than one 240th, silent at its end
    CHECK(pcm[1] > 32500 && pcm[479] == 0 && gain == 0);
    for (int i = 3; i < 480; i += 2) CHECK(pcm[i] <= pcm[i - 2] && pcm[i - 2] - pcm[i] < 140);
    memcpy(pcm, full, sizeof pcm);
    volume_apply(pcm, 2, 240, &gain, 0);
    for (int i = 0; i < 480; i++) CHECK_EQ(pcm[i], 0);
}

// ---- the sounds' groups
static float group_gain(float volume, uint32_t id) {
    uint32_t bits;
    memcpy(&bits, &volume, 4);
    bits = sound_group_gain_bits(bits, id, 0, 0);
    memcpy(&volume, &bits, 4);
    return volume;
}

static void t_groups(Cpu *c) {
    (void)c;
    int seen[SOUND_GROUPS] = {0};
    uint32_t first[SOUND_GROUPS] = {0};
    for (uint32_t i = 0; i < 0x2000; i++) {
        SoundGroup s = sound_group_of(0x01000000 | i);
        if (!seen[s]++) first[s] = 0x01000000 | i;
    }
    for (int s = 0; s < SOUND_GROUPS; s++) CHECK(seen[s] > 0);
    CHECK_EQ(sound_group_of(0x01000000), SOUND_MUSIC);       // the title's theme is the archive's first sound
    CHECK_EQ(sound_group_of(0xffffffff), SOUND_EFFECTS);     // a sound that ended
    CHECK_EQ(sound_group_of(0x02000000), SOUND_EFFECTS);     // a number of another kind of item
    CHECK(group_gain(0.75f, first[SOUND_MUSIC]) == 0.75f);
    cfg_set("volume-music", "50", "test");
    CHECK(group_gain(0.5f, first[SOUND_MUSIC]) == 0.125f && group_gain(0.5f, first[SOUND_BALL]) == 0.5f);
    cfg_set("only-ball-sounds", "1", "test");
    for (int s = 0; s < SOUND_GROUPS; s++) CHECK(group_gain(1, first[s]) == (s == SOUND_BALL ? 1.0f : 0.0f));
    cfg_set("only-ball-sounds", "0", "test");
    CHECK(group_gain(1, first[SOUND_MUSIC]) == 0.25f);       // the player's own levels come back
    cfg_set("volume-music", "100", "test");
    CHECK(group_gain(1, first[SOUND_MUSIC]) == 1);
}

// ---- WAV header and the capture sink
static void t_wav(Cpu *c) {
    (void)c;
    uint8_t h[44];
    sink_wav_header(h, 48000, 2, 480000);
    static const uint8_t WANT[44] = {'R', 'I', 'F', 'F', 0x24, 0x4c, 0x1d, 0x00, 'W', 'A', 'V', 'E', 'f', 'm', 't', ' ',
                                     16, 0, 0, 0, 1, 0, 2, 0, 0x80, 0xbb, 0, 0, 0x00, 0xee, 0x02, 0x00, 4, 0, 16, 0,
                                     'd', 'a', 't', 'a', 0x00, 0x4c, 0x1d, 0x00};
    CHECK(!memcmp(h, WANT, 44));   // 480000 frames x 4 bytes = 0x1d4c00 of data; RIFF's size 36 more
    char dir[1100], path[1200];
    CHECK(st_folder("audio", dir, sizeof dir));
    CHECK(plat_mkdir_p(dir));
    snprintf(path, sizeof path, "%s/c.wav", dir);
    AudioSink *inner = sink_null_new(48000, 2), *s = sink_capture_wrap(inner, path, 3);
    CHECK(s != NULL);
    if (!s) {
        sink_close(inner);
        return;
    }
    const int16_t f[10] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10};
    CHECK_EQ(s->ops->write(s->self, f, 2), 2);
    CHECK_EQ(s->ops->write(s->self, f + 4, 3), 3);   // only one more frame fits the capture: 3 in all
    sink_close(s);
    uint64_t n = 0;
    uint8_t *w = plat_file_read(path, &n);
    CHECK(w && n == 44 + 12);
    if (w && n == 56) {
        sink_wav_header(h, 48000, 2, 3);
        CHECK(!memcmp(w, h, 44));
        const int16_t want[6] = {1, 2, 3, 4, 5, 6};
        CHECK(!memcmp(w + 44, want, 12));
    }
    free(w);
}

// ---- the null sink keeps the clock and never runs ahead of what was written
static void t_null_sink(Cpu *c) {
    (void)c;
    AudioSink *s = sink_null_new(48000, 2);
    int16_t z[480] = {0};
    CHECK_EQ(s->ops->played(s->self), 0);
    s->ops->write(s->self, z, 240);
    plat_sleep_ns(20000000);   // 20 ms: 960 frames of clock, 240 written
    CHECK_EQ(s->ops->played(s->self), 240);   // the clock waited for the writer
    uint64_t t0 = plat_now_ns();
    s->ops->write(s->self, z, 240);
    s->ops->write(s->self, z, 240);
    while (s->ops->played(s->self) < 720 && plat_now_ns() - t0 < 1000000000ull) plat_sleep_ns(1000000);
    uint64_t dt = plat_now_ns() - t0;
    CHECK(s->ops->played(s->self) == 720);
    CHECK(dt >= 9000000);   // 480 frames take 10 ms of clock (1 ms of rounding allowed)
    sink_close(s);
}

// ---- the sink that follows the device: a device made here that can be unplugged, frozen and plugged in again
static struct { int plugged, frozen, lost, opens, closes; uint64_t taken; } f_dev;   // atomics
typedef struct { uint64_t written; int dead; } FakeDev;
static int fake_get(int *p) { return __atomic_load_n(p, __ATOMIC_ACQUIRE); }
static void fake_set(int *p, int v) { __atomic_store_n(p, v, __ATOMIC_RELEASE); }
static int fake_write(void *self, const int16_t *f, int n) {
    (void)f;
    FakeDev *d = self;
    if (!fake_get(&f_dev.plugged)) d->dead = 1;
    if (d->dead) return 0;   // what WASAPI does: the device is invalid from then on
    d->written += (uint64_t)n;
    __atomic_add_fetch(&f_dev.taken, (uint64_t)n, __ATOMIC_RELAXED);
    return n;
}
static uint64_t fake_played(void *self) { return fake_get(&f_dev.frozen) ? 0 : ((FakeDev *)self)->written; }
static void fake_close(void *self) {
    __atomic_add_fetch(&f_dev.closes, 1, __ATOMIC_RELAXED);
    free(self);
}
static int fake_lost(void *self) { return (void)self, __atomic_exchange_n(&f_dev.lost, 0, __ATOMIC_ACQ_REL); }
static const AudioSinkOps FAKE_OPS = {"fake", fake_write, fake_played, fake_close, fake_lost};
static AudioSink *fake_open(int rate, int channels, char *why, uint64_t cap) {
    if (!fake_get(&f_dev.plugged)) return snprintf(why, cap, "unplugged"), NULL;
    __atomic_add_fetch(&f_dev.opens, 1, __ATOMIC_RELAXED);
    AudioSink *s = calloc(1, sizeof *s);
    *s = (AudioSink){&FAKE_OPS, calloc(1, sizeof(FakeDev)), rate, channels, 960};
    return s;
}
// Writes a frame every 5 ms or so, never past 720 frames ahead (as the ADSP), for at most ns or until n opens.
static int follow_run(AudioSink *s, uint64_t *written, uint64_t ns, int opens) {
    static const int16_t z[480];
    uint64_t t0 = plat_now_ns(), last = 0;
    while (plat_now_ns() - t0 < ns && fake_get(&f_dev.opens) < opens) {
        uint64_t p = s->ops->played(s->self);
        CHECK(p >= last && p <= *written);   // the ADSP paces itself on it: it never goes back or past what was written
        last = p;
        if (*written - p <= 720) *written += (uint64_t)s->ops->write(s->self, z, 240);
        plat_sleep_ns(1000000);
    }
    return fake_get(&f_dev.opens) >= opens;
}

static void t_follow_sink(Cpu *c) {
    (void)c;
    const uint64_t RETRY = 20000000, LONG = 3000000000ull;
    char why[64] = "";
    memset(&f_dev, 0, sizeof f_dev);
    AudioSink *s = sink_follow_new(fake_open, 48000, 2, RETRY, why, sizeof why);   // no device at the start
    CHECK(!strcmp(why, "unplugged"));
    uint64_t written = 0;
    follow_run(s, &written, 100000000, 1);
    CHECK(written >= 2400 && written <= 24000);   // the null clock's pace: about 4,800 frames in 100 ms
    fake_set(&f_dev.plugged, 1);
    CHECK(follow_run(s, &written, LONG, 1));   // plugged in while the game runs: found
    follow_run(s, &written, 50000000, 9);
    CHECK(f_dev.taken > 0);

    fake_set(&f_dev.plugged, 0);   // unplugged: the clock goes on, at its own pace
    uint64_t before = written;
    follow_run(s, &written, 100000000, 9);
    CHECK(written - before >= 2400 && written - before <= 24000);
    fake_set(&f_dev.plugged, 1);
    CHECK(follow_run(s, &written, LONG, 2));

    fake_set(&f_dev.lost, 1);   // another device became the default one
    CHECK(follow_run(s, &written, LONG, 3));

    follow_run(s, &written, 50000000, 9);
    fake_set(&f_dev.frozen, 1);   // it takes frames and plays none: given up after a second
    CHECK(follow_run(s, &written, LONG, 4));
    fake_set(&f_dev.frozen, 0);
    sink_close(s);
    CHECK_EQ(f_dev.closes, f_dev.opens);
}

// ---- the ADSP: a command list made here, its DeviceSink output read back from a sink that keeps it
typedef struct { int16_t frames[240 * 6]; int n, ch; } KeepSink;
static int keep_write(void *self, const int16_t *f, int n) {
    KeepSink *k = self;
    memcpy(k->frames, f, (size_t)n * (size_t)k->ch * 2);
    k->n = n;
    return n;
}
static uint64_t keep_played(void *self) { return 0; }
static void keep_close(void *self) { (void)self; }
static const AudioSinkOps KEEP_OPS = {"keep", keep_write, keep_played, keep_close, NULL};

static uint64_t put_cmd(uint64_t at, uint8_t type, uint16_t size, int enabled) {
    memset((void *)(uintptr_t)at, 0, size);
    *(uint32_t *)(uintptr_t)at = 0xCAFEBABEu;
    *(uint8_t *)(uintptr_t)(at + 4) = (uint8_t)enabled;
    *(uint8_t *)(uintptr_t)(at + 5) = type;
    *(uint16_t *)(uintptr_t)(at + 6) = size;
    return at + size;
}
static uint64_t put_sink(uint64_t at, const char *name, uint64_t mix, int n, const uint16_t *in) {
    uint64_t next = put_cmd(at, 0x14, 0x148, 1);
    strcpy((char *)(uintptr_t)(at + 0x20), name);
    *(uint64_t *)(uintptr_t)(at + 0x128) = mix;
    *(uint32_t *)(uintptr_t)(at + 0x130) = (uint32_t)n;
    memcpy((void *)(uintptr_t)(at + 0x134), in, (size_t)n * 2);
    return next;
}

static void t_adsp(Cpu *c) {
    const uint32_t S = 240;
    uint64_t mix = st_alloc(8 * S * 4), list = st_alloc(0x1000);
    int32_t *m = (int32_t *)(uintptr_t)mix;
    for (uint32_t b = 0; b < 8; b++)
        for (uint32_t t = 0; t < S; t++) m[b * S + t] = (int32_t)(b * 1000 + t);
    m[7 * S + 5] = 70000;   // past 16 bits: clamped on the way out
    uint32_t *hdr = (uint32_t *)(uintptr_t)list;
    hdr[1] = 4;            // commands
    hdr[5] = S;            // samples a buffer
    hdr[6] = 48000;
    uint64_t at = list + 0x20;
    at = put_cmd(at, 0x01, 0x40, 1);                            // another command (not run without a processor)
    const uint16_t in2[2] = {7, 2};
    at = put_sink(at, "MainAudioOut", mix, 2, in2);             // the main output: buffers 7 and 2
    at = put_sink(at, "MainAudioOut", mix, 2, (const uint16_t[]){1, 1});   // disabled below: not sent
    *(uint8_t *)(uintptr_t)(at - 0x148 + 4) = 0;
    at = put_sink(at, "OtherAudioOut", mix, 2, in2);            // another device: not this PC's output
    KeepSink k = {.ch = 2};
    AudioSink s = {&KEEP_OPS, &k, 48000, 2, 0};
    CHECK_EQ(adsp_test_sink(&s, LAYOUT_STEREO), 720);   // 3 frames left queued: 20 ms after the next one
    CHECK_EQ(adsp_test_process(c, list, at - list, NULL), 240);
    CHECK_EQ(k.n, 240);
    CHECK_EQ(k.frames[0], 7000);
    CHECK_EQ(k.frames[1], 2000);
    CHECK_EQ(k.frames[2 * 100], 7100);
    CHECK_EQ(k.frames[2 * 100 + 1], 2100);
    CHECK_EQ(k.frames[2 * 5], 32767);
    // six inputs to a stereo PC: folded as layout.c does; to a 5.1 PC: as they are
    const uint16_t in6[6] = {0, 1, 2, 3, 4, 5};
    at = put_sink(list + 0x20, "MainAudioOut", mix, 6, in6);
    hdr[1] = 1;
    CHECK_EQ(adsp_test_process(c, list, at - list, NULL), 240);
    CHECK_EQ(k.frames[0], (int16_t)(0 + (((2000ll + 4000) * 46341) >> 16)));
    CHECK_EQ(k.frames[1], (int16_t)(1000 + (((2000ll + 5000) * 46341) >> 16)));
    KeepSink k6 = {.ch = 6};
    AudioSink s6 = {&KEEP_OPS, &k6, 48000, 6, 960};   // a device that takes 10 ms at a time: two of its passes
    CHECK_EQ(adsp_test_sink(&s6, LAYOUT_SURROUND), 960);
    CHECK_EQ(adsp_test_process(c, list, at - list, NULL), 240);
    CHECK(k6.frames[0] == 0 && k6.frames[1] == 1000 && k6.frames[3] == 3000 && k6.frames[6 * 9 + 5] == 5009);
    // a frame with no DeviceSink sends silence, so the output keeps its pace
    hdr[1] = 0;
    CHECK_EQ(adsp_test_process(c, list, 0x20, NULL), 240);
    CHECK(k6.frames[0] == 0 && k6.frames[6 * 239 + 5] == 0);
}

// ---- transfer memory: the application lends, a thread of the system process maps
enum { SVC_SLEEP = 0x0b, SVC_CLOSE = 0x16, SVC_CREATE_TM = 0x15, SVC_GET_INFO = 0x29, SVC_MAP_TM = 0x51,
       SVC_UNMAP_TM = 0x52 };
#define TM_SIZE 0x4000ull
static struct { uint32_t h; uint64_t src, dst; volatile int done; uint32_t r[6]; } g_tm;

static void tm_system_side(Cpu *c) {   // on a thread of the system process
    g_tm.r[0] = kern_self_is_system();
    g_tm.r[1] = (uint32_t)st_svc(c, SVC_MAP_TM, 4, g_tm.h, g_tm.dst, TM_SIZE, 1);   // not the owner's permission
    g_tm.r[2] = (uint32_t)st_svc(c, SVC_MAP_TM, 4, g_tm.h, g_tm.dst, TM_SIZE, 0);
    if (!g_tm.r[2]) {
        g_tm.r[3] = *(volatile uint32_t *)(uintptr_t)(g_tm.dst + 0x100) == 0x1234;   // the lender's contents
        *(volatile uint32_t *)(uintptr_t)(g_tm.dst + 0x200) = 0x5678;
    }
    g_tm.r[4] = (uint32_t)st_svc(c, SVC_MAP_TM, 4, g_tm.h, g_tm.dst, TM_SIZE, 0);   // already mapped
    g_tm.r[5] = (uint32_t)st_svc(c, SVC_UNMAP_TM, 3, g_tm.h, g_tm.dst, TM_SIZE);
    g_tm.done = 1;
    for (;;) st_svc(c, SVC_SLEEP, 1, 1000000000ull);
}

static uint64_t g_tm_entry;
static void tm_setup(void) { g_tm_entry = st_guest_fn("<selftest tm system side>", tm_system_side); }

static void t_transfer_memory(Cpu *c) {
    g_tm.src = st_alloc(TM_SIZE);
    *(uint32_t *)(uintptr_t)(g_tm.src + 0x100) = 0x1234;
    CHECK_EQ(st_svc(c, SVC_CREATE_TM, 4, 0, g_tm.src, TM_SIZE, 2), R_INVALID_NEW_PERMISSION);   // W alone
    CHECK_EQ(st_svc(c, SVC_CREATE_TM, 4, 0, g_tm.src, TM_SIZE, 0), 0);
    g_tm.h = (uint32_t)c->x[1];
    CHECK_EQ(st_svc(c, SVC_GET_INFO, 4, 0, 14, 0xffff8001u, 0), 0);   // the stack region: where a mapping may go
    uint64_t base = c->x[1];
    CHECK_EQ(st_svc(c, SVC_GET_INFO, 4, 0, 15, 0xffff8001u, 0), 0);
    g_tm.dst = base + (c->x[1] / 2 & ~0xfffull);   // the middle of it: free in the self-tests' process
    uint64_t mi = st_alloc(0x1000);
    CHECK_EQ(st_svc(c, 0x06, 3, mi, 0, g_tm.dst), 0);   // QueryMemory: free
    CHECK_EQ(*(uint32_t *)(uintptr_t)(mi + 16), 0);
    CHECK_EQ(st_svc(c, SVC_MAP_TM, 4, g_tm.h, g_tm.dst, TM_SIZE, 0), R_INVALID_HANDLE);   // its own: refused
    CHECK_EQ(st_svc(c, SVC_MAP_TM, 4, g_tm.h, g_tm.dst, TM_SIZE, 2), R_INVALID_STATE);   // W alone: InvalidState
    uint64_t stack = st_alloc(0x10000);
    CHECK_EQ(kern_sys_thread_start(g_tm_entry, 0, stack + 0x10000, 21, NULL), 0);
    for (int i = 0; i < 2000 && !g_tm.done; i++) st_svc(c, SVC_SLEEP, 1, 1000000ull);
    CHECK(g_tm.done);
    CHECK_EQ(g_tm.r[0], 1);
    CHECK_EQ(g_tm.r[1], R_INVALID_STATE);
    CHECK_EQ(g_tm.r[2], 0);
    CHECK_EQ(g_tm.r[3], 1);
    CHECK_EQ(g_tm.r[4], R_INVALID_STATE);
    CHECK_EQ(g_tm.r[5], 0);
    CHECK_EQ(st_svc(c, SVC_CLOSE, 1, g_tm.h), 0);   // the lender has its memory back, with the borrower's writes
    CHECK_EQ(*(volatile uint32_t *)(uintptr_t)(g_tm.src + 0x200), 0x5678);
    CHECK_EQ(*(volatile uint32_t *)(uintptr_t)(g_tm.src + 0x100), 0x1234);
}

// ---- auddmg:u
static void t_auddmg(Cpu *c) {
    (void)c;
    IpcObject *m = auddmg_u_new();
    uint8_t raw[0x18] = {2};
    IpcRequest rq = {.in = raw, .in_size = sizeof raw, .send_pid = 1};
    IpcResponse rs;
    CHECK_EQ(st_call(m, 0, &rq, &rs), 0);
    CHECK_EQ(rs.nobjects, 1);
    if (rs.nobjects != 1) return;
    IpcObject *session = rs.objects[0];
    uint64_t name = st_alloc(0x1000);
    strcpy((char *)(uintptr_t)name, "MainAudioOut");
    uint32_t func = 1;
    IpcRequest q = {.a = {{name, 0x108}}, .na = 1, .in = (const uint8_t *)&func, .in_size = 4};
    CHECK_EQ(st_call(session, 200, &q, &rs), 0);
    ipc_object_unref(session);
    ipc_object_unref(m);
}

// ---- aud:u's forwarding, to a fake server object whose methods record what they get
static struct { uint64_t x[8]; float s0; int calls; uint32_t event; uint64_t child; } g_fake;
static void fake_record(Cpu *c) {
    memcpy(g_fake.x, c->x, sizeof g_fake.x);
    memcpy(&g_fake.s0, &c->v[0], 4);
    g_fake.calls++;
}
static void fake_out32(Cpu *c) {   // Out<int>: x1
    fake_record(c);
    *(uint32_t *)(uintptr_t)c->x[1] = 48000;
    c->x[0] = 0;
}
static void fake_out_handle(Cpu *c) {   // Out<NativeHandle>: {handle, managed = 0}, the server keeps it
    fake_record(c);
    *(uint32_t *)(uintptr_t)c->x[1] = g_fake.event;
    *(uint8_t *)(uintptr_t)(c->x[1] + 4) = 0;
    c->x[0] = 0;
}
static void fake_ok(Cpu *c) {
    fake_record(c);
    c->x[0] = 0;
}
static void fake_fail(Cpu *c) {
    fake_record(c);
    c->x[0] = 0x2a99;
}
static void fake_work_size(Cpu *c) {   // GetWorkBufferSize(long *out, param const&)
    fake_record(c);
    *(uint64_t *)(uintptr_t)c->x[1] = 0x6f000 + *(const uint32_t *)(uintptr_t)c->x[2];
    c->x[0] = 0;
}
static void fake_device(Cpu *c) {   // GetAudioDeviceService(Out<SharedPointer<IAudioDevice>> cell, aruid)
    fake_record(c);
    **(uint64_t **)(uintptr_t)c->x[1] = g_fake.child;
    c->x[0] = 0;
}
static uint64_t g_fns[7];
static void aud_setup(void) {
    g_fns[0] = st_guest_fn("<selftest aud out32>", fake_out32);
    g_fns[1] = st_guest_fn("<selftest aud out handle>", fake_out_handle);
    g_fns[2] = st_guest_fn("<selftest aud ok>", fake_ok);
    g_fns[3] = st_guest_fn("<selftest aud fail>", fake_fail);
    g_fns[4] = st_guest_fn("<selftest aud work size>", fake_work_size);
    g_fns[5] = st_guest_fn("<selftest aud device>", fake_device);
    audsrv_test_setup();
}

static uint64_t fake_object(const uint64_t *slots, int n) {
    uint64_t vt = st_alloc(0x200), obj = st_alloc(0x400);
    for (int i = 0; i < 32; i++) ((uint64_t *)(uintptr_t)vt)[i] = g_fns[2];   // every other method: success
    for (int i = 0; i < n; i += 2) ((uint64_t *)(uintptr_t)vt)[slots[i]] = slots[i + 1];
    *(uint64_t *)(uintptr_t)obj = vt;
    return obj;
}

static void t_aud(Cpu *c) {
    CHECK_EQ(st_svc(c, 0x45, 0), 0);   // CreateEvent: x1 writable, x2 readable
    uint32_t writable = (uint32_t)c->x[1];
    g_fake.event = (uint32_t)c->x[2];
    // the renderer: slots 4 GetSampleRate, 8 RequestUpdate, 11 QuerySystemEvent, 16 SetVoiceDropParameter, 9 Start
    const uint64_t rslots[] = {4, g_fns[0], 11, g_fns[1], 9, g_fns[3]};
    uint64_t robj = fake_object(rslots, 6);
    IpcObject *r = aud_object_new(1, robj);
    IpcRequest rq = {0};
    IpcResponse rs;
    CHECK_EQ(st_call(r, 0, &rq, &rs), 0);   // GetSampleRate: Out<int> back in the reply
    CHECK_EQ(rs.out_size, 4);
    CHECK_EQ(*(uint32_t *)rs.out, 48000);
    CHECK_EQ(g_fake.x[0], robj);
    uint64_t out = st_alloc(0x1000), perf = st_alloc(0x1000), in = st_alloc(0x1000);
    IpcRequest upd = {.b = {{out, 0x300}, {perf, 0x40}}, .nb = 2, .a = {{in, 0x200}}, .na = 1};
    CHECK_EQ(st_call(r, 4, &upd, &rs), 0);   // RequestUpdate: three buffers as {address, size}
    const uint64_t *b0 = (const uint64_t *)(uintptr_t)g_fake.x[1], *b1 = (const uint64_t *)(uintptr_t)g_fake.x[2],
                   *b2 = (const uint64_t *)(uintptr_t)g_fake.x[3];
    CHECK(b0[0] == out && b0[1] == 0x300 && b1[0] == perf && b1[1] == 0x40 && b2[0] == in && b2[1] == 0x200);
    CHECK_EQ(st_call(r, 7, &rq, &rs), 0);   // QuerySystemEvent: the client gets a copy of the server's handle
    CHECK_EQ(rs.ncopy, 1);
    CHECK(rs.copy[0] != g_fake.event && rs.copy[0] != 0);
    if (rs.ncopy == 1) st_svc(c, SVC_CLOSE, 1, rs.copy[0]);
    float half = 0.5f;
    IpcRequest fq = {.in = (const uint8_t *)&half, .in_size = 4};
    CHECK_EQ(st_call(r, 12, &fq, &rs), 0);   // SetVoiceDropParameter: the float in s0
    CHECK(g_fake.s0 == 0.5f);
    CHECK_EQ(st_call(r, 5, &rq, &rs), 0x2a99);   // Start: the server's Result comes back as it is
    int before = g_fake.calls;
    ipc_object_unref(r);                          // the last reference: the server object is released (slot 1)
    CHECK_EQ(g_fake.calls, before + 1);
    CHECK_EQ(g_fake.x[0], robj);
    // the manager: GetWorkBufferSize (raw parameter by pointer, Out<long>), GetAudioDeviceService (a new interface)
    g_fake.child = fake_object(NULL, 0);
    const uint64_t mslots[] = {5, g_fns[4], 6, g_fns[5]};
    IpcObject *m = aud_object_new(0, fake_object(mslots, 4));
    uint8_t param[0x34] = {0x10};
    IpcRequest pq = {.in = param, .in_size = sizeof param};
    CHECK_EQ(st_call(m, 1, &pq, &rs), 0);
    CHECK_EQ(rs.out_size, 8);
    CHECK_EQ(*(uint64_t *)rs.out, 0x6f010);
    uint64_t aruid = 0x81;
    IpcRequest dq = {.in = (const uint8_t *)&aruid, .in_size = 8, .send_pid = 1};
    CHECK_EQ(st_call(m, 2, &dq, &rs), 0);
    CHECK_EQ(g_fake.x[2], 0x81);
    CHECK_EQ(rs.nobjects, 1);
    if (rs.nobjects == 1) {
        CHECK(!strcmp(rs.objects[0]->iface->name, "nn::audio::detail::IAudioDevice"));
        ipc_object_unref(rs.objects[0]);
    }
    ipc_object_unref(m);
    st_svc(c, SVC_CLOSE, 1, writable);
    st_svc(c, SVC_CLOSE, 1, g_fake.event);
}

// The buffer asked of PulseAudio against what the ADSP keeps queued: playback starts, and a write has room.
static void t_pulse_queue(Cpu *c) {
    (void)c;
    PlatAudioQueue q = plat_audio_queue(48000);
    CHECK_EQ(q.period, 480);   // 10 ms
    KeepSink k = {.ch = 2};
    AudioSink s = {&KEEP_OPS, &k, 48000, 2, 2 * (int)q.period};   // sink_device.c: two periods
    uint32_t keep = (uint32_t)adsp_test_sink(&s, LAYOUT_STEREO);
    CHECK(q.prebuf > 0 && q.prebuf <= keep);
    CHECK(keep >= q.period + 240);        // one period and a block
    CHECK(q.target >= keep + 240);        // the frame written on top of them does not wait
    CHECK(q.minreq < q.target);
}

const SelfTest st_audio[] = {
    {"audio-layout", NULL, t_layout},
    {"audio-volume", NULL, t_volume},
    {"audio-groups", NULL, t_groups},
    {"audio-wav", NULL, t_wav},
    {"audio-null-sink", NULL, t_null_sink},
    {"audio-follow-sink", NULL, t_follow_sink},
    {"audio-adsp", NULL, t_adsp},
    {"audio-pulse-queue", NULL, t_pulse_queue},
    {"audio-transfer-memory", tm_setup, t_transfer_memory},
    {"audio-auddmg", NULL, t_auddmg},
    {"audio-aud", aud_setup, t_aud},
    {NULL, NULL, NULL},
};
