// Internet requests on a console with no configured network. The LAN sockets have their own lifetime.
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "memory/mem.h"
#include "services.h"

#define NO_INTERNET R_MODULE(110, 300)

typedef struct {
    KObject *changed, *finished;
    uint8_t profile[16], confirmation;
    uint16_t sustainable;
    int32_t preset;
    uint32_t result;
    PlatMutex lock;
} Request;

static void release_request(IpcObject *o) {
    Request *r = o->state;
    kern_obj_unref(r->changed);
    if (r->finished) kern_obj_unref(r->finished);
    free(r);
}

static void events(IpcObject *o, const IpcRequest *q, IpcResponse *s) {
    Request *r = o->state;
    KObject *a = kern_event_readable(r->changed);
    if (r->finished) {
        KObject *b = kern_event_readable(r->finished);
        s->result = kern_handle_pair(a, b, &s->copy[0], &s->copy[1]);
        kern_obj_unref(b);
        if (!s->result) s->ncopy = 2;
    } else {
        s->result = kern_handle_add(a, s->copy);
        if (!s->result) s->ncopy = 1;
    }
    kern_obj_unref(a);
}

// doc: docs/dev/reference/network.md#internet-requests
static void change_request(IpcObject *o, const IpcRequest *q, IpcResponse *s) {
    Request *r = o->state;
    plat_mutex_lock(&r->lock);
    if (q->cmd == 1) s->result = r->result;
    else {
        r->result = q->cmd == 4 ? NO_INTERNET : 0;
        kern_event_signal(r->changed);
        kern_event_signal(r->finished);
    }
    plat_mutex_unlock(&r->lock);
}

static void free_state(IpcObject *o, const IpcRequest *q, IpcResponse *s) {
    uint32_t state = 1; // Free after rejection, with the reason in GetResult
    IPC_OUT(s, state);
}

static void configure(IpcObject *o, const IpcRequest *q, IpcResponse *s) {
    Request *r = o->state;
    plat_mutex_lock(&r->lock);
    int ok;
    if (q->cmd == 9) ok = ipc_in(q, r->profile, 0, sizeof r->profile);
    else if (q->cmd == 11) ok = ipc_in(q, &r->confirmation, 0, sizeof r->confirmation);
    else ok = ipc_in(q, &r->sustainable, 0, sizeof r->sustainable);
    plat_mutex_unlock(&r->lock);
    if (!ok) s->result = R_INVALID_SIZE;
}

static void applet_info(IpcObject *o, const IpcRequest *q, IpcResponse *s) {
    uint32_t theme;
    if (!ipc_in(q, &theme, 0, 4)) { s->result = R_INVALID_SIZE; return; }
    Request *r = o->state;
    plat_mutex_lock(&r->lock);
    uint32_t result = r->result;
    plat_mutex_unlock(&r->lock);
    if (!result) { s->result = R_INVALID_STATE; return; }
    // CommonArguments, ErrorViewerStartupParamForSystemData, end of input storages.
    uint32_t storages[] = {32, 1, 32, 0, theme, 0, 0, 0, 0, 20, 0, 0, 0, 0, result, UINT32_MAX};
    if (ipc_out_buffer(q, 0).size < sizeof storages ||
        ipc_write_out(q, s, 0, storages, sizeof storages) != sizeof storages) {
        s->result = R_INVALID_SIZE;
        return;
    }
    uint32_t info[] = {0xe, 0, sizeof storages};
    IPC_OUT(s, info);
}

static void zero_word(IpcObject *o, const IpcRequest *q, IpcResponse *s) {
    uint32_t zero = 0;
    IPC_OUT(s, zero);
}

static void false_value(IpcObject *o, const IpcRequest *q, IpcResponse *s) {
    uint8_t no = 0;
    IPC_OUT(s, no);
}

static const IpcCommand REQUEST_CMDS[] = {
    {0, "GetRequestState", free_state}, {1, "GetResult", change_request},
    {2, "GetSystemEventReadableHandles", events}, {3, "Cancel", change_request},
    {4, "Submit", change_request}, {9, "SetNetworkProfileId", configure},
    {11, "SetConnectionConfirmationOption", configure}, {14, "SetSustainable", configure},
    {20, "GetRevision", zero_word}, {21, "GetAppletInfo", applet_info},
};
static const IpcInterface REQUEST = {"nn::nifm::detail::IRequest", REQUEST_CMDS, COUNT(REQUEST_CMDS), 0, 0,
                                     release_request};

static void scan(IpcObject *o, const IpcRequest *q, IpcResponse *s) {
    Request *r = o->state;
    if (q->cmd == 0) kern_event_signal(r->changed); // no access points on any channel
    if (q->cmd == 4) {
        IpcBuf channels = ipc_in_buffer(q, 0);
        if (channels.size && !mem_guest_ok(channels.addr, channels.size, 0)) s->result = R_INVALID_ADDRESS;
    }
}
static const IpcCommand SCAN_CMDS[] = {
    {0, "Submit", scan}, {1, "IsProcessing", false_value}, {2, "GetResult", scan},
    {3, "GetSystemEventReadableHandle", events}, {4, "SetChannels", scan},
};
static const IpcInterface SCAN = {"nn::nifm::detail::IScanRequest", SCAN_CMDS, COUNT(SCAN_CMDS), 0, 0, release_request};

static void create_request(IpcObject *o, const IpcRequest *q, IpcResponse *s) {
    int32_t preset = 0;
    if (q->cmd == 4 && !ipc_in(q, &preset, 0, 4)) { s->result = R_INVALID_SIZE; return; }
    Request *r = calloc(1, sizeof *r);
    if (!r) { s->result = R_OUT_OF_MEMORY; return; }
    r->changed = kern_event_new(0);
    r->preset = preset;
    if (q->cmd == 4) r->finished = kern_event_new(0);
    ipc_object_return(s, ipc_object_new(r->finished ? &REQUEST : &SCAN, r));
}

static void client_id(IpcObject *o, const IpcRequest *q, IpcResponse *s) {
    uint32_t id = (uint32_t)(uintptr_t)o->state;
    if (ipc_out_buffer(q, 0).size < sizeof id || ipc_write_out(q, s, 0, &id, sizeof id) != sizeof id)
        s->result = R_INVALID_SIZE;
}

static void no_connection(IpcObject *o, const IpcRequest *q, IpcResponse *s) { s->result = NO_INTERNET; }

static const IpcCommand GENERAL_CMDS[] = {
    {1, "GetClientId", client_id}, {2, "CreateScanRequest", create_request}, {4, "CreateRequest", create_request},
    {5, "GetCurrentNetworkProfile", no_connection}, {6, "EnumerateNetworkInterfaces", zero_word},
    {10, "RemoveNetworkProfile", no_connection}, {12, "GetCurrentIpAddress", no_connection}, {15, "GetCurrentIpConfigInfo", no_connection},
    {21, "IsAnyInternetRequestAccepted", false_value}, {22, "IsAnyForegroundRequestAccepted", false_value},
    {101, "GetCurrentNetworkProfileForPlatform", no_connection},
};
static const IpcInterface GENERAL = {"nn::nifm::detail::IGeneralService", GENERAL_CMDS, COUNT(GENERAL_CMDS), 0, 0, NULL};

static void create_general(IpcObject *o, const IpcRequest *q, IpcResponse *s) {
    static atomic_uint next_id = 1;
    if (q->cmd == 5 && (!q->send_pid || q->in_size < 8)) {
        s->result = q->send_pid ? R_INVALID_SIZE : R_INVALID_HANDLE;
        return;
    }
    ipc_object_return(s, ipc_object_new(&GENERAL, (void *)(uintptr_t)atomic_fetch_add(&next_id, 1)));
}
static const IpcCommand STATIC_CMDS[] = {
    {4, "CreateGeneralServiceOld", create_general}, {5, "CreateGeneralService", create_general},
};
static const IpcInterface STATIC = {"nifm:u (nn::nifm::detail::IStaticService)", STATIC_CMDS, COUNT(STATIC_CMDS),
                                    0x1000, 0, NULL};
IpcObject *nifm_u_new(void) { return ipc_object_new(&STATIC, NULL); }
