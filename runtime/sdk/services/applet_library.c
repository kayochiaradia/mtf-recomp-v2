// am's library applets (see applet_library.h). doc: docs/dev/reference/services.md#library-applets
//
// Written for mtf-recomp-v2 from switchbrew's "Applet Manager services" (ILibraryAppletCreator and
// ILibraryAppletAccessor command ids, LibraryAppletExitReason, the storages' channels) and from what this SDK's own
// client sends and reads, instruction by instruction (docs/research/controls-plano-14.md#the-controller-applet):
// nn::applet::CreateLibraryApplet (sdk+0x1c7990) waits on ISelfController 9's event, then sends creator command 3
// with {u32 AppletId, u32 LibraryAppletMode, u64 the calling thread's id} and asks the accessor for its state-changed
// event (command 0); nn::la's channels write each argument into a storage of the creator's (command 10) and push it
// (accessor 100); nn::applet::StartLibraryApplet (sdk+0x1c7ee0) sends accessor 90 with 0x20 bytes of the handle, then
// Start (10); nn::applet::JoinLibraryApplet (sdk+0x1c8560) waits on the state-changed event and reads GetResult (30);
// nn::la then pops the answer (101). No code copied.
//
// An applet this host has runs on a thread of its own from Start; the application waits on the state-changed event,
// which is signalled when the applet ends, then reads GetResult and pops its storages. While it runs the application
// is out of focus (applet.c). An AppletId this host has no applet for ends the run with what to do (exit 79, as an IPC
// command it does not answer): never a silent stub.
#include "applet_library.h"

#include <stdlib.h>
#include <string.h>

#include "base/log.h"
#include "dispatch.h"
#include "platform/platform.h"

#define R_AM_NO_STORAGE R_AM(2)        // switchbrew Error codes: 128-2, no storage in the channel
#define MAX_STORAGES 8
#define MAX_STORAGE_SIZE 0x100000ull   // CreateStorage's largest (an assumption; this game's largest is 0x430)
#define PARAMS_SIZE 0x20               // accessor 90's input

static const LibAppletKind *const KINDS[] = {&APPLET_CONTROLLER, &APPLET_ERROR, &APPLET_ERROR_SYSTEM};

struct LibApplet {
    const LibAppletKind *kind;
    uint32_t mode;
    PlatMutex lock;                    // everything below but the thread and the event
    IpcObject *in[MAX_STORAGES];       // PushInData's storages, popped by the applet in order
    int nin, next_in;
    IpcObject *out[MAX_STORAGES];      // the applet's, popped by PopOutData in order
    int nout, next_out;
    int started, completed, exit_requested;
    uint32_t result;
    uint8_t params[PARAMS_SIZE];       // accessor 90's bytes
    KObject *state_event;              // the state changed: the applet ended
    PlatThread *thread;
};

// A request the SDK never sends: the console's answer is not known, so the run ends naming it (services.md).
static void never_sent(const char *what) {
    rt_say("applet: %s, which this SDK never sends and this host does not answer: the run ends here "
           "(docs/dev/reference/services.md#library-applets)", what);
    kern_exit_process(79, "an unimplemented library applet request was reached");
}

// ---- the applet's side
int lib_applet_pop_in(LibApplet *a, void *out, uint64_t cap, uint64_t *size) {
    plat_mutex_lock(&a->lock);
    IpcObject *o = a->next_in < a->nin ? a->in[a->next_in++] : NULL;
    plat_mutex_unlock(&a->lock);
    return o && am_storage_read(o, out, cap, size);
}

void lib_applet_push_out(LibApplet *a, const void *data, uint64_t size) {
    IpcObject *s = am_storage_new(data, size);
    plat_mutex_lock(&a->lock);
    if (a->nout < MAX_STORAGES) a->out[a->nout++] = s, s = NULL;
    plat_mutex_unlock(&a->lock);
    if (s) ipc_object_unref(s), rt_say("applet: %s pushed more than %d storages: one dropped", a->kind->name,
                                       MAX_STORAGES);
}

int lib_applet_exit_requested(LibApplet *a) { return __atomic_load_n(&a->exit_requested, __ATOMIC_ACQUIRE); }

static void applet_main(void *arg) {
    LibApplet *a = arg;
    applet_focus_library_applet(1);
    uint32_t r = a->kind->run(a);
    plat_mutex_lock(&a->lock);
    a->result = r, a->completed = 1;
    plat_mutex_unlock(&a->lock);
    applet_focus_library_applet(0);   // the application has the focus back before it wakes
    rt_log("applet: %s ended (result %#x)", a->kind->name, r);
    kern_event_signal(a->state_event);
}

// ---- ILibraryAppletAccessor
static LibApplet *applet_of(IpcObject *self) { return self->state; }

// 0 GetAppletStateChangedEvent -> the event the application waits on (signalled when the applet ends)
static void la_get_state_changed_event(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)rq;
    KObject *r = kern_event_readable(applet_of(self)->state_event);
    uint32_t h;
    rs->result = kern_handle_add(r, &h);
    kern_obj_unref(r);
    if (!rs->result) rs->copy[rs->ncopy++] = h;
}

// 10 Start: the applet's thread
static void la_start(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)rq, (void)rs;
    LibApplet *a = applet_of(self);
    plat_mutex_lock(&a->lock);
    int again = a->started;
    a->started = 1;
    int nin = a->nin;
    plat_mutex_unlock(&a->lock);
    if (again) never_sent("a second Start of the same library applet");
    rt_log("applet: %s starts (mode %u, %d storages pushed)", a->kind->name, a->mode, nin);
    a->thread = plat_thread_start(applet_main, a, 1 << 20, a->kind->name);
    if (!a->thread) rt_fatal("applet: the %s's thread did not start", a->kind->name);
}

// 30 GetResult: what the applet ended with. The SDK asks only once the state-changed event is signalled.
static void la_get_result(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)rq;
    LibApplet *a = applet_of(self);
    plat_mutex_lock(&a->lock);
    int done = a->completed;
    uint32_t r = a->result;
    plat_mutex_unlock(&a->lock);
    if (!done) never_sent("GetResult before the library applet ended");
    rs->result = r;
}

// 90 (20.0.0+, unnamed on switchbrew; our name SetStreamPlayShareParameters): 0x20 bytes of the SDK's applet handle,
// sent just before Start. Its first two bytes are the two flags nn::applet::SetStreamPlayShareEnabled(handle, bool,
// bool) sets (sdk+0x1c8f90), zero unless the application called it (this game does not import it); the rest is zero.
// What the console does with them (GameChat's screen sharing of the applet, by the name) is not known; this host
// shares no screen: kept and logged when set.
static void la_set_stream_play_share(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    LibApplet *a = applet_of(self);
    uint8_t p[PARAMS_SIZE];
    if (!ipc_in(rq, p, 0, sizeof p)) {
        rs->result = R_INVALID_SIZE;
        return;
    }
    plat_mutex_lock(&a->lock);
    memcpy(a->params, p, sizeof p);
    plat_mutex_unlock(&a->lock);
    static const uint8_t ZERO[PARAMS_SIZE];
    if (memcmp(p, ZERO, sizeof p)) rt_log("applet: %s: stream/play share flags %u %u", a->kind->name, p[0], p[1]);
}

// 100 PushInData(IStorage): the application's next argument
static void la_push_in_data(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    LibApplet *a = applet_of(self);
    IpcObject *o = ipc_in_object(rq, 0);
    uint64_t size = 0;
    uint8_t probe;
    if (!o || !am_storage_read(o, &probe, 0, &size)) {
        if (o) ipc_object_unref(o);
        rs->result = R_INVALID_HANDLE;
        return;
    }
    plat_mutex_lock(&a->lock);
    int ok = a->nin < MAX_STORAGES;
    if (ok) a->in[a->nin++] = o;   // the channel keeps the reference ipc_in_object gave
    plat_mutex_unlock(&a->lock);
    if (!ok) ipc_object_unref(o), rs->result = R_OUT_OF_RESOURCE;
}

// 101 PopOutData -> IStorage: the applet's next answer; 128-2 when there is none
static void la_pop_out_data(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)rq;
    LibApplet *a = applet_of(self);
    plat_mutex_lock(&a->lock);
    IpcObject *o = a->next_out < a->nout ? a->out[a->next_out] : NULL;
    if (o) a->out[a->next_out++] = NULL;
    plat_mutex_unlock(&a->lock);
    if (!o) {
        rs->result = R_AM_NO_STORAGE;
        return;
    }
    ipc_object_return(rs, o);   // the reference the channel held goes to the client
}

static void la_destroy(IpcObject *self) {
    LibApplet *a = self->state;
    if (a->thread) {   // ended already on the SDK's path (it joins first); else asked to end now, then waited for
        __atomic_store_n(&a->exit_requested, 1, __ATOMIC_RELEASE);
        plat_thread_join(a->thread);
    }
    for (int k = 0; k < a->nin; k++) ipc_object_unref(a->in[k]);
    for (int k = a->next_out; k < a->nout; k++)
        if (a->out[k]) ipc_object_unref(a->out[k]);
    kern_obj_unref(a->state_event);
    free(a);
}

static const IpcCommand ACCESSOR_CMDS[] = {
    {0, "GetAppletStateChangedEvent", la_get_state_changed_event},
    {10, "Start", la_start},
    {30, "GetResult", la_get_result},
    {90, "SetStreamPlayShareParameters (our name)", la_set_stream_play_share},
    {100, "PushInData", la_push_in_data},
    {101, "PopOutData", la_pop_out_data},
};
static const IpcInterface ACCESSOR = {"nn::am::service::ILibraryAppletAccessor", ACCESSOR_CMDS, COUNT(ACCESSOR_CMDS),
                                      0, 0, la_destroy};

// ---- ILibraryAppletCreator
static const LibAppletKind *kind_of(uint32_t id) {
    for (int k = 0; k < COUNT(KINDS); k++)
        if (KINDS[k]->id == id) return KINDS[k];
    return NULL;
}

// 3 CreateLibraryApplet (20.0.0+; switchbrew: u32 AppletId, u32 LibraryAppletMode, u64 the calling thread's id) ->
// ILibraryAppletAccessor
static void lc_create_library_applet(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    struct {
        uint32_t id, mode;
        uint64_t thread;
    } in;
    if (!ipc_in(rq, &in, 0, sizeof in)) {
        rs->result = R_INVALID_SIZE;
        return;
    }
    const LibAppletKind *k = kind_of(in.id);
    if (!k) {
        rt_say("applet: the game asks for library applet %#x (mode %u), which this host does not have: the run ends "
               "here (docs/dev/reference/services.md#library-applets)", in.id, in.mode);
        kern_exit_process(79, "an unknown library applet");
    }
    LibApplet *a = calloc(1, sizeof *a);
    if (!a) rt_fatal("applet: out of host memory");
    a->kind = k, a->mode = in.mode;   // calloc: the lock is ready zeroed (platform.h)
    a->state_event = kern_event_new(0);
    rt_log("applet: %s created (AppletId %#x, mode %u, for thread %llu)", k->name, in.id, in.mode,
           (unsigned long long)in.thread);
    ipc_object_return(rs, ipc_object_new(&ACCESSOR, a));
}

// 10 CreateStorage(s64 size) -> IStorage: a zeroed storage the application writes (IStorageAccessor 10)
static void lc_create_storage(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    int64_t size;
    if (!ipc_in(rq, &size, 0, 8)) {
        rs->result = R_INVALID_SIZE;
        return;
    }
    if (size < 0 || (uint64_t)size > MAX_STORAGE_SIZE) {
        rs->result = R_INVALID_SIZE;
        return;
    }
    void *zero = calloc(1, size ? (size_t)size : 1);
    if (!zero) rt_fatal("applet: out of host memory for a storage of %lld bytes", (long long)size);
    ipc_object_return(rs, am_storage_new(zero, (uint64_t)size));
    free(zero);
}

static const IpcCommand CREATOR_CMDS[] = {
    {3, "CreateLibraryApplet", lc_create_library_applet},
    {10, "CreateStorage", lc_create_storage},
};
static const IpcInterface CREATOR = {"nn::am::service::ILibraryAppletCreator", CREATOR_CMDS, COUNT(CREATOR_CMDS), 0, 0,
                                     NULL};

IpcObject *library_applet_creator_new(void) { return ipc_object_new(&CREATOR, NULL); }
