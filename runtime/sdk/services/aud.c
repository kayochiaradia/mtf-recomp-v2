// aud:u: the audio services of a Switch 2 application (nn::audio::IUserClientSession and the interfaces it hands out).
// doc: docs/dev/reference/audio.md#audu
//
// What the console does: aud:u answers IUserClientSession, whose commands hand out the audio-in, audio-out, renderer
// and spatial-downmix managers (the command ids are those this SDK's client proxies send: measured from
// CreateUserClientSessionByHipc's proxy, docs/dev/reference/audio.md#audu). The audio system module serves them with
// its server code.
// What we do: each command of the renderer manager, the renderers and the audio device is forwarded to the SDK's own
// server code (aud_server.c), which answers it as the module would; this file only moves the arguments between the
// CMIF message and the server's method (the DFC calling convention). The argument lists are the server methods'
// (their mangled names in the SDK) and the client proxies' message layouts (measured, audio.md#the-commands).
#include <stdlib.h>
#include <string.h>

#include "aud_server.h"
#include "base/log.h"
#include "dispatch.h"
#include "kernel/kernel.h"
#include "services.h"

// How one argument of a server method is made from the request, or read back into the reply.
enum {
    A_RAW_PTR,     // a struct passed by const&: the request's raw bytes [at, at+size), copied to guest memory
    A_RAW_U64,     // a value in a register from the raw bytes at `at`
    A_RAW_U32,
    A_RAW_U8,
    A_RAW_F32,     // a float (s0), from the raw bytes at `at`
    A_INBUF,       // InBuffer const&: {address, size} of input buffer `at`
    A_OUTBUF,      // OutBuffer const&: {address, size} of output buffer `at`
    A_COPY_HANDLE, // NativeHandle: copied handle `at`, a handle of the server's own that it may close
    A_OUT_RAW,     // Out<T>: `size` bytes appended to the reply's raw data
    A_OUT_OBJ,     // Out<SharedPointer<I>>: a new interface for the client
    A_OUT_HANDLE,  // Out<NativeHandle>: a handle copied to the client
};
typedef struct { uint8_t kind; uint16_t at, size; } AudArg;

typedef struct {
    uint32_t id;
    const char *name;
    int slot;                          // the method's vtable slot in the server object
    const IpcInterface *out_iface;     // for A_OUT_OBJ
    AudArg args[7];
    int nargs;
    void (*after)(Cpu *c, uint64_t out_obj);   // on the server thread after a successful call (NULL: none)
} AudCmd;

typedef struct { uint64_t obj; const AudCmd *cmds; int ncmds; } AudObj;

typedef struct {
    AudObj *self;
    const AudCmd *cmd;
    const IpcRequest *rq;
    IpcResponse *rs;
    uint64_t out_obj;                  // the new interface's server object
} AudJob;

static const AudCmd *find(const AudObj *o, uint32_t id) {
    for (int i = 0; i < o->ncmds; i++)
        if (o->cmds[i].id == id) return &o->cmds[i];
    return NULL;
}

static uint64_t raw(const IpcRequest *rq, uint32_t at, uint32_t n) {
    uint64_t v = 0;
    if (!ipc_in(rq, &v, at, n)) rt_fatal("aud: a request's raw data ends before %u (%u bytes)", at + n, rq->in_size);
    return v;
}

// The renderer's parameter as the game opens it (AudioRendererParameterInternal, 13 words; their names are in
// docs/dev/game/audio.md#the-renderer-the-game-opens).
static void log_parameter(uint64_t m) {
    const uint32_t *w = (const uint32_t *)(uintptr_t)m;
    rt_log("aud: OpenAudioRenderer parameter: rate %u, samples %u, mix buffers %u, sub mixes %u, voices %u, sinks %u, "
           "effects %u, performance frames %u, voice drop %u, splitters %u, splitter destinations %u, words 11-12 "
           "%#x %#x", w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7], w[8] & 0xff, w[9], w[10], w[11], w[12]);
}

// On the server thread: build the arguments, call the method, read the outputs back.
static void job(Cpu *c, void *p) {
    AudJob *j = p;
    const AudCmd *cmd = j->cmd;
    uint64_t args[7] = {0}, outs[7] = {0};
    float s0 = 0;
    int n = 0;
    for (int i = 0; i < cmd->nargs; i++) {
        const AudArg *a = &cmd->args[i];
        uint64_t m;
        switch (a->kind) {
        case A_RAW_PTR:
            m = audsrv_scratch(a->size);
            if (!ipc_in(j->rq, (void *)(uintptr_t)m, a->at, a->size))
                rt_fatal("aud: %s: the raw data ends before %u", cmd->name, a->at + a->size);
            if (a->size == 0x34 && !cmd->id) log_parameter(m);
            args[n++] = m;
            break;
        case A_RAW_U64: args[n++] = raw(j->rq, a->at, 8); break;
        case A_RAW_U32: args[n++] = raw(j->rq, a->at, 4); break;
        case A_RAW_U8: args[n++] = raw(j->rq, a->at, 1); break;
        case A_RAW_F32: {
            uint32_t bits = (uint32_t)raw(j->rq, a->at, 4);
            memcpy(&s0, &bits, 4);
            break;
        }
        case A_INBUF:
        case A_OUTBUF: {
            IpcBuf b = a->kind == A_INBUF ? ipc_in_buffer(j->rq, a->at) : ipc_out_buffer(j->rq, a->at);
            m = audsrv_scratch(16);
            ((uint64_t *)(uintptr_t)m)[0] = b.addr;
            ((uint64_t *)(uintptr_t)m)[1] = b.size;
            args[n++] = m;
            break;
        }
        case A_COPY_HANDLE: {
            if (a->at >= j->rq->ncopy) rt_fatal("aud: %s: no copied handle %u", cmd->name, a->at);
            uint32_t h = 0;
            if (kern_handle_dup(j->rq->copy[a->at], 0, &h)) rt_fatal("aud: %s: cannot copy handle %#x", cmd->name,
                                                                     j->rq->copy[a->at]);
            m = audsrv_scratch(8);   // nn::sf::NativeHandle: the handle, then "managed" (the holder closes it)
            *(uint32_t *)(uintptr_t)m = h;
            *(uint8_t *)(uintptr_t)(m + 4) = 1;
            args[n++] = m;
            break;
        }
        case A_OUT_RAW:
        case A_OUT_HANDLE:
            outs[i] = audsrv_scratch(8);
            args[n++] = outs[i];
            break;
        case A_OUT_OBJ: {
            uint64_t sp = audsrv_scratch(8), cell = audsrv_scratch(8);
            *(uint64_t *)(uintptr_t)cell = sp;   // Out<SharedPointer<I>>: a pointer to the SharedPointer's storage
            outs[i] = sp;
            args[n++] = cell;
            break;
        }
        }
    }
    IpcResponse *rs = j->rs;
    rs->result = audsrv_method(c, j->self->obj, cmd->slot, s0, n, args);
    if (rs->result) return;
    for (int i = 0; i < cmd->nargs; i++) {
        const AudArg *a = &cmd->args[i];
        if (a->kind == A_OUT_RAW) {
            ipc_out(rs, (const void *)(uintptr_t)outs[i], a->size);
        } else if (a->kind == A_OUT_OBJ) {
            j->out_obj = *(const uint64_t *)(uintptr_t)outs[i];
        } else if (a->kind == A_OUT_HANDLE) {
            uint32_t h = *(const uint32_t *)(uintptr_t)outs[i], mine = h;
            int managed = *(const uint8_t *)(uintptr_t)(outs[i] + 4);
            // the server keeps a handle it does not manage: the client gets a copy of its own
            if (!managed && kern_handle_dup(h, 0, &mine)) rt_fatal("aud: %s: cannot copy handle %#x", cmd->name, h);
            rs->copy[rs->ncopy++] = mine;
        }
    }
    if (cmd->after) cmd->after(c, j->out_obj);
}

static void release_job(Cpu *c, void *p) { audsrv_method(c, *(uint64_t *)p, 1, 0, 0, NULL); }

static void obj_destroy(IpcObject *self) {
    AudObj *o = self->state;
    if (o->obj) audsrv_run(release_job, &o->obj);
    free(o);
}

static IpcObject *obj_new(const IpcInterface *iface, uint64_t obj, const AudCmd *cmds, int ncmds) {
    AudObj *o = calloc(1, sizeof *o);
    if (!o) rt_fatal("aud: no host memory");
    *o = (AudObj){obj, cmds, ncmds};
    return ipc_object_new(iface, o);
}

static void forward(IpcObject *self, const IpcRequest *rq, IpcResponse *rs);

// ---- the interfaces. Each line: command id, name, server vtable slot, the interface a new object gets, a step
// after the call, the arguments.
#define CMD(id, name, slot, iface, ...) {id, name, slot, iface, {__VA_ARGS__}, \
    (int)(sizeof((AudArg[]){__VA_ARGS__}) / sizeof(AudArg))}
#define CMD0(id, name, slot) {id, name, slot, NULL, {{0, 0, 0}}, 0}
#define OUT32 {A_OUT_RAW, 0, 4}

extern const IpcInterface AUD_RENDERER, AUD_DEVICE;

// X-lists: one line a command gives both the server's call (AudCmd) and the IPC table's entry.
#define RENDERER_LIST(X) \
    X(0, "GetSampleRate", 4, NULL, NULL, OUT32) \
    X(1, "GetSampleCount", 5, NULL, NULL, OUT32) \
    X(2, "GetMixBufferCount", 6, NULL, NULL, OUT32) \
    X(3, "GetState", 7, NULL, NULL, OUT32) \
    X(4, "RequestUpdate", 8, NULL, NULL, {A_OUTBUF, 0, 0}, {A_OUTBUF, 1, 0}, {A_INBUF, 0, 0}) \
    X(5, "Start", 9, NULL, NULL) \
    X(6, "Stop", 10, NULL, NULL) \
    X(7, "QuerySystemEvent", 11, NULL, NULL, {A_OUT_HANDLE, 0, 0}) \
    X(8, "SetRenderingTimeLimit", 12, NULL, NULL, {A_RAW_U32, 0, 0}) \
    X(9, "GetRenderingTimeLimit", 13, NULL, NULL, OUT32) \
    X(10, "RequestUpdateAuto", 14, NULL, NULL, {A_OUTBUF, 0, 0}, {A_OUTBUF, 1, 0}, {A_INBUF, 0, 0}) \
    X(11, "ExecuteAudioRendererRendering", 15, NULL, NULL) \
    X(12, "SetVoiceDropParameter", 16, NULL, NULL, {A_RAW_F32, 0, 0}) \
    X(13, "GetVoiceDropParameter", 17, NULL, NULL, OUT32)

#define DEVICE_LIST(X) \
    X(0, "ListAudioDeviceName", 4, NULL, NULL, {A_OUTBUF, 0, 0}, OUT32) \
    X(1, "SetAudioDeviceOutputVolume", 5, NULL, NULL, {A_INBUF, 0, 0}, {A_RAW_F32, 0, 0}) \
    X(2, "GetAudioDeviceOutputVolume", 6, NULL, NULL, {A_INBUF, 0, 0}, OUT32) \
    X(3, "GetActiveAudioDeviceName", 7, NULL, NULL, {A_OUTBUF, 0, 0}) \
    X(4, "QueryAudioDeviceSystemEvent", 8, NULL, NULL, {A_OUT_HANDLE, 0, 0}) \
    X(5, "GetActiveChannelCount", 9, NULL, NULL, OUT32) \
    X(6, "ListAudioDeviceNameAuto", 10, NULL, NULL, {A_OUTBUF, 0, 0}, OUT32) \
    X(7, "SetAudioDeviceOutputVolumeAuto", 11, NULL, NULL, {A_INBUF, 0, 0}, {A_RAW_F32, 0, 0}) \
    X(8, "GetAudioDeviceOutputVolumeAuto", 12, NULL, NULL, {A_INBUF, 0, 0}, OUT32) \
    X(10, "GetActiveAudioDeviceNameAuto", 13, NULL, NULL, {A_OUTBUF, 0, 0}) \
    X(11, "QueryAudioDeviceInputEvent", 14, NULL, NULL, {A_OUT_HANDLE, 0, 0}) \
    X(12, "QueryAudioDeviceOutputEvent", 15, NULL, NULL, {A_OUT_HANDLE, 0, 0}) \
    X(13, "GetActiveAudioOutputDeviceName", 16, NULL, NULL, {A_OUTBUF, 0, 0}) \
    X(14, "ListAudioOutputDeviceName", 17, NULL, NULL, {A_OUTBUF, 0, 0}, OUT32) \
    X(15, "AcquireAudioInputDeviceNotification", 18, NULL, NULL, {A_OUT_HANDLE, 0, 0}, {A_RAW_U64, 0, 0}) \
    X(16, "ReleaseAudioInputDeviceNotification", 19, NULL, NULL, {A_RAW_U64, 0, 0}) \
    X(17, "AcquireAudioOutputDeviceNotification", 20, NULL, NULL, {A_OUT_HANDLE, 0, 0}, {A_RAW_U64, 0, 0}) \
    X(18, "ReleaseAudioOutputDeviceNotification", 21, NULL, NULL, {A_RAW_U64, 0, 0}) \
    X(19, "SetAudioDeviceOutputVolumeAutoTuneEnabled", 22, NULL, NULL, {A_RAW_U8, 0, 0}) \
    X(20, "IsAudioDeviceOutputVolumeAutoTuneEnabled", 23, NULL, NULL, {A_OUT_RAW, 0, 1})

// The renderer manager. OpenAudioRenderer's raw data: the parameter (0x34 bytes) at 0, the work buffer's size at
// 0x38, the applet resource user id at 0x40 (the client proxy's layout); copied handles: the work buffer's transfer
// memory, the client's process.
#define MANAGER_LIST(X) \
    X(0, "OpenAudioRenderer", 4, &AUD_RENDERER, audsrv_renderer_opened, {A_OUT_OBJ, 0, 0}, {A_RAW_PTR, 0, 0x34}, \
      {A_COPY_HANDLE, 0, 0}, {A_COPY_HANDLE, 1, 0}, {A_RAW_U64, 0x38, 0}, {A_RAW_U64, 0x40, 0}) \
    X(1, "GetWorkBufferSize", 5, NULL, NULL, {A_OUT_RAW, 0, 8}, {A_RAW_PTR, 0, 0x34}) \
    X(2, "GetAudioDeviceService", 6, &AUD_DEVICE, NULL, {A_OUT_OBJ, 0, 0}, {A_RAW_U64, 0, 0}) \
    X(4, "GetAudioDeviceServiceWithRevisionInfo", 8, &AUD_DEVICE, NULL, {A_OUT_OBJ, 0, 0}, {A_RAW_U64, 0, 0}, \
      {A_RAW_U32, 8, 0})

#define AS_CMD(id, name, slot, iface, after, ...) {id, name, slot, iface, {__VA_ARGS__}, \
    (int)(sizeof((AudArg[]){{0, 0, 0}, ##__VA_ARGS__}) / sizeof(AudArg)) - 1, after},
#define AS_IPC(id, name, ...) {id, name, forward},

static const AudCmd RENDERER_CMDS[] = {RENDERER_LIST(AS_CMD)};
static const AudCmd DEVICE_CMDS[] = {DEVICE_LIST(AS_CMD)};
static const AudCmd MANAGER_CMDS[] = {MANAGER_LIST(AS_CMD)};
static const IpcCommand RENDERER_IPC[] = {RENDERER_LIST(AS_IPC)};
static const IpcCommand DEVICE_IPC[] = {DEVICE_LIST(AS_IPC)};
static const IpcCommand MANAGER_IPC[] = {MANAGER_LIST(AS_IPC)};

const IpcInterface AUD_RENDERER = {"nn::audio::detail::IAudioRenderer", RENDERER_IPC, COUNT(RENDERER_IPC), 0, 0,
                                   obj_destroy};
const IpcInterface AUD_DEVICE = {"nn::audio::detail::IAudioDevice", DEVICE_IPC, COUNT(DEVICE_IPC), 0, 0, obj_destroy};
static const IpcInterface AUD_MANAGER = {"nn::audio::detail::IAudioRendererManager", MANAGER_IPC, COUNT(MANAGER_IPC),
                                         0, 0, obj_destroy};

static void forward(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    AudObj *o = self->state;
    const AudCmd *cmd = find(o, rq->cmd);   // the IPC layer only calls this for a command of the table
    AudJob j = {o, cmd, rq, rs, 0};
    audsrv_run(job, &j);
    if (!rs->result && cmd->out_iface) {
        const AudCmd *cmds = cmd->out_iface == &AUD_RENDERER ? RENDERER_CMDS : DEVICE_CMDS;
        int n = cmd->out_iface == &AUD_RENDERER ? COUNT(RENDERER_CMDS) : COUNT(DEVICE_CMDS);
        ipc_object_return(rs, obj_new(cmd->out_iface, j.out_obj, cmds, n));
    }
    if (rs->result)   // the server's failures; successes are the IPC layer's first-call line and report
        rt_log("aud: %s %s -> %#x", self->iface->name, cmd->name, rs->result);
}

// ---- IUserClientSession (aud:u)
static void manager_job(Cpu *c, void *p) { *(uint64_t *)p = audsrv_manager(c); }

static void ucs_get_renderer_manager(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    (void)rq;
    uint64_t m = 0;
    audsrv_run(manager_job, &m);
    if (!m) rt_fatal("aud: this SDK carries no audio renderer server (nn::audio::CreateAudioRendererManagerByDfc)");
    ipc_object_return(rs, obj_new(&AUD_MANAGER, m, MANAGER_CMDS, COUNT(MANAGER_CMDS)));
}

static const IpcCommand UCS_CMDS[] = {
    {2, "GetAudioRendererManager", ucs_get_renderer_manager},
};
static const IpcInterface UCS = {"aud:u (nn::audio::IUserClientSession)", UCS_CMDS, COUNT(UCS_CMDS), 0, 0, NULL};

IpcObject *aud_u_new(void) { return ipc_object_new(&UCS, NULL); }

// For the self-tests: an interface over a server object, with the tables above.
IpcObject *aud_object_new(int which, uint64_t obj) {
    if (which == 0) return obj_new(&AUD_MANAGER, obj, MANAGER_CMDS, COUNT(MANAGER_CMDS));
    if (which == 1) return obj_new(&AUD_RENDERER, obj, RENDERER_CMDS, COUNT(RENDERER_CMDS));
    return obj_new(&AUD_DEVICE, obj, DEVICE_CMDS, COUNT(DEVICE_CMDS));
}
