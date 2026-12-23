// The ADSP. doc: docs/dev/reference/audio.md#the-adsp
//
// What the console does: the renderer's server (aud_server.c) hands each renderer's command list to the ADSP with
// nn::audio::dsp::SendCommandBuffer, starts the frame with Signal and waits for it with Wait; the ADSP runs the
// commands in order within a time budget and its DeviceSink commands send their mix buffers to the audio output, one
// frame every 5 ms, which is what paces the server's rendering thread. The SDK's own nn::audio::dsp functions are
// empty: the SDK carries the server for its CPU renderer, which never reaches them.
// What we do: those functions are overridden by name (the hardware the lifted code cannot reach, decision 0003).
// Signal runs each pending command list with the SDK's own CommandListProcessor (its DispatchCommand, lifted, for
// every command), except DeviceSink, whose output this file takes: the SDK's CPU processor leaves DeviceSink empty.
// Wait paces the frames on the AudioSink's clock. The time budget is not modelled: every command runs, so
// GetRemainCommandCount is 0 (the console reports the commands a frame dropped). Facts on the semantics: Ryujinx's
// AudioProcessor (MIT, behaviour only); the layouts below are this SDK's (measured, docs/dev/game/audio.md).
#include "adsp.h"

#include <stdio.h>
#include <string.h>

#include "abi.h"
#include "hostfn.h"
#include "base/cfg.h"
#include "base/cpu_account.h"
#include "base/log.h"
#include "boot/boot.h"
#include "kernel/kernel.h"
#include "layout.h"
#include "loader/override.h"
#include "memory/mem.h"
#include "platform/platform.h"
#include "volume.h"

#define RATE 48000
#define PERIOD 240            // 5 ms at 48 kHz: one renderer frame
#define QUEUE_PERIODS 4       // frames kept ahead of the sink: 20 ms, or more when the sink asks for more
#define MAX_SESSIONS 8
#define MAX_CH 6
#define PROC_SIZE 0x100       // the guest CommandListProcessor (its fields reach + 0x60 in this SDK)
#define CMD_MAGIC 0xCAFEBABEu

enum { CMD_DOWNMIX_6_TO_2 = 0x12, CMD_DEVICE_SINK = 0x14 };
// The command list (CommandListProcessor::Setup): count at + 4, mix buffers' address + 8, their count + 0x10,
// samples per buffer + 0x14, sample rate + 0x18, the first command at + 0x20. A command: magic 0xCAFEBABE, + 4 flags
// (bit 0 enabled), + 5 type, + 6 size (u16), + 8 estimated time, + 0xc node id. DeviceSink (0x148 bytes,
// CommandGenerator::GenerateDeviceSinkCommand): the device's name + 0x20 (0x100), the session + 0x120, the buffers'
// address + 0x128, the input count + 0x130, the inputs (u16, buffer indices) from + 0x134.
enum { CL_COUNT = 0x04, CL_SAMPLES = 0x14, CL_RATE = 0x18, CL_FIRST = 0x20 };
enum { DS_NAME = 0x20, DS_BUFFER = 0x128, DS_COUNT = 0x130, DS_INPUTS = 0x134, DS_SIZE = 0x148 };
// The processor's fields Process sets around each command: the current command + 8, the commands done + 0x3c.
enum { PROC_CURRENT = 0x08, PROC_DONE = 0x3c };

typedef struct { uint64_t addr, size, start_tick; int pending; uint32_t remain; } Session;

static struct {
    PlatMutex lock;
    PlatMutex sink_lock;   // the sink pointer and its use: the exit report closes it while the render thread runs
    Session s[MAX_SESSIONS];
    AudioSink *sink;
    int layout, out_ch, mix_ch, mixed, started, warned_rate, downmix_seen;
    int32_t mix[PERIOD * MAX_CH];
    uint64_t written, underruns, dropped, signals, busy_ns, busy_max_ns, sinks;
    uint64_t keep;   // frames Wait leaves queued before the next frame: 3 frames or the sink's own need
    uint64_t proc, f_ctor, f_time, f_setup, f_dispatch;
    char other[64];   // a DeviceSink to another device than the main output, named once
} g = {.lock = PLAT_MUTEX_INIT, .sink_lock = PLAT_MUTEX_INIT};

static uint32_t rd32(uint64_t a) { return *(const uint32_t *)(uintptr_t)a; }
static uint64_t rd64(uint64_t a) { return *(const uint64_t *)(uintptr_t)a; }

// ---- the sink
static void set_keep(const AudioSink *sink) {
    g.keep = (QUEUE_PERIODS - 1) * PERIOD;
    uint64_t queue = (uint64_t)__atomic_load_n(&sink->queue, __ATOMIC_RELAXED);
    if (queue > g.keep) g.keep = queue;
}

static void sink_open(void) {
    if (g.sink) return;
    int dev_ch = strcmp(cfg_str("audio"), "device") ? 0 : plat_audio_device_channels();
    g.out_ch = layout_channels(g.layout, dev_ch);
    char why[256] = "";
    if (!strcmp(cfg_str("audio"), "device")) g.sink = sink_device_new(RATE, g.out_ch, why, sizeof why);
    if (why[0]) rt_say("audio: no sound: %s (the game runs on without it, and looks for a device every 2 s)", why);
    if (!g.sink) g.sink = sink_null_new(RATE, g.out_ch);
    long long secs = cfg_int("audio-capture");
    if (secs > 0) {
        char run[512], path[1200];
        const char *lp = log_path(), *slash = strrchr(lp, '/'), *bs = strrchr(lp, '\\');
        if (bs > slash) slash = bs;
        snprintf(run, sizeof run, "%s", slash ? slash + 1 : lp);
        char *dot = strrchr(run, '.');
        if (dot) *dot = 0;
        plat_mkdir_p(cfg_str("capture-dir"));
        snprintf(path, sizeof path, "%s/%s.wav", cfg_str("capture-dir"), run);
        AudioSink *c = sink_capture_wrap(g.sink, path, (uint64_t)secs * RATE);
        if (c) g.sink = c;
        else rt_say("audio: cannot write the capture %s", path);
    }
    set_keep(g.sink);
    rt_log("audio: %s sink, %d Hz, %d channels (speaker layout %s, the device has %d), %.1f ms queued ahead",
           g.sink->ops->name, RATE, g.out_ch, layout_name(g.layout), dev_ch, (double)(g.keep + PERIOD) * 1000 / RATE);
}

// One renderer frame to the sink: what the DeviceSink commands of this frame sent, in the player's layout.
static void output_frame(void) {
    int16_t out[PERIOD * MAX_CH];
    if (!g.mixed) {
        memset(g.mix, 0, sizeof g.mix);
        g.mix_ch = 2;
    }
    layout_convert(g.mix, g.mix_ch, out, g.out_ch, PERIOD);
    volume_frame(out, g.out_ch, PERIOD);
    if (g.written && g.sink->ops->played(g.sink->self) >= g.written && g.underruns++ < 8)
        rt_log("audio: underrun: the output played everything before frame %llu was ready",
               (unsigned long long)(g.written / PERIOD));
    int k = g.sink->ops->write(g.sink->self, out, PERIOD);
    g.written += (uint64_t)k;
    g.dropped += (uint64_t)(PERIOD - k);
    g.mixed = 0;
}

// ---- the command list
static void device_sink(uint64_t cmd, uint32_t samples, int downmixed) {
    const char *name = (const char *)(uintptr_t)(cmd + DS_NAME);
    if (strncmp(name, "MainAudioOut", 0x100)) {   // the console's other outputs: this PC has one
        if (!g.other[0]) {
            snprintf(g.other, sizeof g.other, "%.63s", name);
            rt_log("audio: a DeviceSink to \"%s\" (not the main output): not sent anywhere", g.other);
        }
        return;
    }
    uint32_t n = rd32(cmd + DS_COUNT);
    if (!g.sinks) {   // the first: what the game's renderer sends to the main output (docs/dev/game/audio.md)
        const uint16_t *ix = (const uint16_t *)(uintptr_t)(cmd + DS_INPUTS);
        rt_log("audio: the first DeviceSink: \"%s\", %u inputs (mix buffers %u %u %u %u %u %u), downmixed to stereo "
               "by the server: %s", name, n, ix[0], ix[1], ix[2], ix[3], ix[4], ix[5], downmixed ? "yes" : "no");
    }
    if (n == 0 || n > MAX_CH) rt_fatal("audio: a DeviceSink with %u inputs", n);
    int ch = downmixed && n == 6 ? 2 : (int)n;   // the server's DownMix6chTo2ch left the stereo pair in inputs 0, 1
    if (!g.mixed) {
        memset(g.mix, 0, sizeof g.mix);
        g.mix_ch = ch;
        g.mixed = 1;
    } else if (ch != g.mix_ch) {
        rt_fatal("audio: two renderers send %d and %d channels to the main output", g.mix_ch, ch);
    }
    const int32_t *buf = (const int32_t *)(uintptr_t)rd64(cmd + DS_BUFFER);
    const uint16_t *in = (const uint16_t *)(uintptr_t)(cmd + DS_INPUTS);
    for (uint32_t t = 0; t < samples && t < PERIOD; t++)
        for (int c = 0; c < ch; c++) g.mix[t * (uint32_t)ch + (uint32_t)c] += buf[(uint64_t)in[c] * samples + t];
    g.sinks++;
}

static void lifted_dispatch(Cpu *c, uint64_t proc, uint64_t cmd);

static void run_list(Cpu *c, Session *s, AdspDispatch dispatch) {
    uint64_t a = s->addr, end = s->addr + s->size;
    uint32_t count = rd32(a + CL_COUNT), samples = rd32(a + CL_SAMPLES), rate = rd32(a + CL_RATE);
    if (rate != RATE || samples != PERIOD)
        rt_fatal("audio: a renderer at %u Hz with %u samples a frame: only 48 kHz renderers are implemented "
                 "(docs/dev/reference/audio.md#known-problems)", rate, samples);
    if (dispatch == lifted_dispatch) {   // the SDK's processor, set up as its CPU renderer sets it up
        rt_call(c, g.f_ctor, 1, g.proc);
        rt_call(c, g.f_time, 2, g.proc, 0xffffffffull);
        rt_call(c, g.f_setup, 3, g.proc, a, s->size);
    }
    s->start_tick = rt_ticks();
    int downmixed = 0;
    uint64_t cmd = a + CL_FIRST;
    for (uint32_t i = 0; i < count; i++) {
        if (cmd + 8 > end || rd32(cmd) != CMD_MAGIC) rt_fatal("audio: command %u of a list is damaged", i);
        uint8_t flags = *(const uint8_t *)(uintptr_t)(cmd + 4), type = *(const uint8_t *)(uintptr_t)(cmd + 5);
        uint16_t size = *(const uint16_t *)(uintptr_t)(cmd + 6);
        if (!size || cmd + size > end) rt_fatal("audio: command %u (type %#x) has size %u", i, type, size);
        if (flags & 1) {
            if (type == CMD_DEVICE_SINK) {
                if (size < DS_SIZE) rt_fatal("audio: a DeviceSink of %u bytes", size);
                device_sink(cmd, samples, downmixed);
            } else {
                downmixed |= type == CMD_DOWNMIX_6_TO_2;
                if (type == CMD_DOWNMIX_6_TO_2 && !g.downmix_seen++) {   // the coefficients the game's sink set
                    const uint32_t *w = (const uint32_t *)(uintptr_t)cmd;
                    rt_log("audio: the first DownMix6chTo2ch command (%u bytes): %08x %08x %08x %08x %08x %08x %08x "
                           "%08x %08x %08x %08x %08x %08x %08x %08x %08x", size, w[4], w[5], w[6], w[7], w[8], w[9],
                           w[10], w[11], w[12], w[13], w[14], w[15], w[16], w[17], w[18], w[19]);
                }
                if (dispatch) {
                    *(uint64_t *)(uintptr_t)(g.proc + PROC_CURRENT) = cmd;
                    dispatch(c, g.proc, cmd);
                }
            }
        }
        if (dispatch) *(uint32_t *)(uintptr_t)(g.proc + PROC_DONE) = i + 1;
        cmd += size;
    }
    s->remain = 0;
    s->pending = 0;
}

static void lifted_dispatch(Cpu *c, uint64_t proc, uint64_t cmd) { rt_call(c, g.f_dispatch, 2, proc, cmd); }

static void resolve(void) {
    if (g.proc) return;
    g.f_ctor = boot_symbol("_ZN2nn5audio3dsp20CommandListProcessorC1Ev");
    g.f_time = boot_symbol("_ZN2nn5audio3dsp20CommandListProcessor17SetProcessTimeMaxEj");
    g.f_setup = boot_symbol("_ZN2nn5audio3dsp20CommandListProcessor5SetupEPKvm");
    g.f_dispatch = boot_symbol("_ZN2nn5audio3dsp20CommandListProcessor15DispatchCommandEPKNS0_13CommandHeaderE");
    if (!g.f_ctor || !g.f_time || !g.f_setup || !g.f_dispatch)
        rt_fatal("audio: the SDK has no nn::audio::dsp::CommandListProcessor to run command lists with");
    g.proc = mem_kernel_alloc(PROC_SIZE);
}

// ---- nn::audio::dsp, overridden
// nn::Result nn::audio::dsp::Start()
static void dsp_start(Cpu *c) {
    plat_mutex_lock(&g.lock);
    sink_open();
    g.started = 1;
    plat_mutex_unlock(&g.lock);
    ret_x(c, 0);
}

// void nn::audio::dsp::Stop(): the frames stop; the output stays open for a later Start
static void dsp_stop(Cpu *c) {
    (void)c;
    g.started = 0;
}

// void nn::audio::dsp::SendCommandBuffer(int session, ulong address, ulong size, int time_limit, bool reset, ulong)
static void dsp_send(Cpu *c) {
    int s = (int)arg_x(c, 0);
    if (s < 0 || s >= MAX_SESSIONS) rt_fatal("audio: SendCommandBuffer for session %d", s);
    g.s[s].addr = arg_x(c, 1);
    g.s[s].size = arg_x(c, 2);
    g.s[s].pending = 1;
}

// void nn::audio::dsp::Signal(): the frame's command lists run now, and their output goes to the sink
static void dsp_signal(Cpu *c) {
    uint64_t t0 = plat_now_ns();
    resolve();
    for (int i = 0; i < MAX_SESSIONS; i++)
        if (g.s[i].pending) run_list(c, &g.s[i], lifted_dispatch);
    plat_mutex_lock(&g.sink_lock);
    if (g.sink) output_frame();
    plat_mutex_unlock(&g.sink_lock);
    g.signals++;
    uint64_t dt = plat_now_ns() - t0;
    g.busy_ns += dt;
    if (dt > g.busy_max_ns) g.busy_max_ns = dt;
}

// void nn::audio::dsp::Wait(): returns when the sink can take the next frame
static void dsp_wait(Cpu *c) {
    (void)c;
    kern_core_leave();
    for (;;) {
        plat_mutex_lock(&g.sink_lock);
        uint64_t played = g.sink ? g.sink->ops->played(g.sink->self) : g.written;   // closed: nothing to wait for
        if (g.sink) set_keep(g.sink);   // another device may need more
        const uint64_t keep = g.keep;
        plat_mutex_unlock(&g.sink_lock);
        if (g.written <= played + keep) break;
        uint64_t ahead = g.written - played - keep;
        uint64_t ns = ahead * 1000000000ull / RATE;
        plat_sleep_ns(ns < 2000000 ? ns : 2000000);
        static CaSite site;
        if (!site) site = ca_site("audio: the ADSP's wait for the sink (sleeps of up to 2 ms)");
        ca_wake(site, ns <= 2000000);   // a sleep cut at 2 ms looks again with nothing to do
    }
    kern_core_enter();
}

// uint nn::audio::dsp::GetRemainCommandCount(int session): the commands the last frame did not run
static void dsp_remain(Cpu *c) {
    int s = (int)arg_x(c, 0);
    ret_x(c, s >= 0 && s < MAX_SESSIONS ? g.s[s].remain : 0);
}

// void nn::audio::dsp::ClearRemainCommandCount(int session)
static void dsp_clear_remain(Cpu *c) {
    int s = (int)arg_x(c, 0);
    if (s >= 0 && s < MAX_SESSIONS) g.s[s].remain = 0;
}

// ulong nn::audio::dsp::GetRenderingStartTick(int session): when the ADSP started the session's last list
static void dsp_start_tick(Cpu *c) {
    int s = (int)arg_x(c, 0);
    ret_x(c, s >= 0 && s < MAX_SESSIONS ? g.s[s].start_tick : 0);
}

#define WHY "the ADSP is hardware: the SDK's nn::audio::dsp is empty (audio.md#the-adsp)"
static const OvrEntry ADSP_ENTRIES[] = {
    {"_ZN2nn5audio3dsp5StartEv", dsp_start, WHY, "test_audio"},
    {"_ZN2nn5audio3dsp4StopEv", dsp_stop, WHY, "test_audio"},
    {"_ZN2nn5audio3dsp17SendCommandBufferEimmibm", dsp_send, WHY, "test_audio"},
    {"_ZN2nn5audio3dsp6SignalEv", dsp_signal, WHY, "test_audio"},
    {"_ZN2nn5audio3dsp4WaitEv", dsp_wait, WHY, "test_audio"},
    {"_ZN2nn5audio3dsp21GetRemainCommandCountEi", dsp_remain, WHY, "test_audio"},
    {"_ZN2nn5audio3dsp23ClearRemainCommandCountEi", dsp_clear_remain, WHY, "test_audio"},
    {"_ZN2nn5audio3dsp21GetRenderingStartTickEi", dsp_start_tick, WHY, "test_audio"},
};

void adsp_register(void) {
    g.layout = layout_parse(cfg_str("audio-output"));
    if (g.layout < 0) {
        rt_say("--audio-output %s: not auto, stereo, 5.1 or mono; auto is used", cfg_str("audio-output"));
        g.layout = LAYOUT_AUTO;
    }
    ovr_add(ADSP_ENTRIES, (int)(sizeof ADSP_ENTRIES / sizeof *ADSP_ENTRIES));
}

void adsp_report(void) {
    if (!g.signals) return;
    rt_log("audio: %llu frames rendered (%.1f s), %llu DeviceSink outputs, %llu underruns, %llu frames dropped, "
           "ADSP time %.3f ms a frame (max %.3f)", (unsigned long long)g.signals, (double)g.signals * PERIOD / RATE,
           (unsigned long long)g.sinks, (unsigned long long)g.underruns, (unsigned long long)g.dropped,
           (double)g.busy_ns / 1e6 / (double)g.signals, (double)g.busy_max_ns / 1e6);
    plat_mutex_lock(&g.sink_lock);   // the render thread may be in Signal or Wait
    if (g.sink) {
        sink_close(g.sink);   // a capture's header gets its final length
        g.sink = NULL;
    }
    plat_mutex_unlock(&g.sink_lock);
}

// ---- self-tests
uint64_t adsp_test_sink(AudioSink *sink, int layout) {
    g.sink = sink;
    g.layout = layout;
    g.out_ch = sink->channels;
    set_keep(sink);
    g.written = g.underruns = g.dropped = g.sinks = 0;
    g.mixed = 0;
    return g.keep;
}

int adsp_test_process(Cpu *c, uint64_t list, uint64_t size, AdspDispatch dispatch) {
    Session s = {list, size, 0, 1, 0};
    if (dispatch && !g.proc) g.proc = mem_kernel_alloc(PROC_SIZE);
    uint64_t before = g.written;
    run_list(c, &s, dispatch);
    output_frame();
    return (int)(g.written - before);
}
