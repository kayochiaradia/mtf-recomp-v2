// nfp:user: amiibo (nn::nfp::detail::IUserManager and the IUser it hands out). The console answered for has NFC on
// and a reader in each controller that carries one; no amiibo is ever held to a reader, so detection starts and finds
// nothing, and every command that needs a tag answers that the device is in the wrong state.
// doc: docs/dev/reference/services.md#nfpuser
//
// Written for mtf-recomp-v2 from switchbrew's "NFC services" (command ids and arguments, the State and DeviceState
// values, the 8-byte DeviceHandle) and the SDK's own client code (which command each nn::nfp call sends and what it
// does with the answer, measured on its lifted code: services.md names the addresses); no code copied.
#include <stdlib.h>
#include <string.h>

#include "base/log.h"
#include "base/result.h"
#include "dispatch.h"
#include "input/npad.h"
#include "platform/platform.h"
#include "services.h"

// Module 115 (nfp). 64: the SDK's own answer when it finds no device (nn::nfp::StartDetection and
// nn::nfp::detail::CheckError return 0x8073 themselves, sdk+0x4fe4c8, sdk+0x502504). 73: the device is not in the
// state the command needs (no tag found or mounted). doc: docs/dev/reference/services.md#nfpuser
#define R_NFP(d) R_MODULE(115, d)
#define R_NFP_DEVICE_NOT_FOUND R_NFP(64)
#define R_NFP_WRONG_DEVICE_STATE R_NFP(73)

// DeviceState (switchbrew). Only Initialized and SearchingForTag happen here: no tag is ever found.
enum { DEV_INITIALIZED = 0, DEV_SEARCHING = 1, DEV_TAG_FOUND = 2, DEV_TAG_REMOVED = 3, DEV_MOUNTED = 4,
       DEV_UNAVAILABLE = 5 };

#define NFP_SLOTS 9                 // npads No1..No8 and Handheld
#define NFP_LIST_MAX 10             // ListDevices writes at most 10 handles (switchbrew)
#define NFP_APPLICATION_AREA 0xd8   // GetApplicationAreaSize's fixed answer (switchbrew)
#define NFP_HANDLE_TAG 0x4e460000u  // a DeviceHandle's first word: this tag | the npad id (an opaque value to the SDK)

// The NpadStyleTag bits of controllers with an NFC reader: a Pro Controller (FullKey), the Joy-Cons on the console
// (Handheld), a pair (JoyDual) and a right Joy-Con alone (JoyRight). A left Joy-Con alone has none.
#define NFC_STYLES (1u << 0 | 1u << 1 | 1u << 2 | 1u << 4)

static uint32_t (*g_npad_style)(uint32_t npad_id) = hid_npad_style;

void nfp_set_npad_source(uint32_t (*style)(uint32_t npad_id)) { g_npad_style = style ? style : hid_npad_style; }

static uint32_t slot_npad(int slot) { return slot < 8 ? (uint32_t)slot : 0x20u; }

typedef struct {
    PlatMutex lock;
    int initialized;                    // InitializeNfp sent and no FinalizeNfp since: GetState's answer
    uint8_t state[NFP_SLOTS];           // each device's DeviceState
    KObject *activate[NFP_SLOTS], *deactivate[NFP_SLOTS], *availability;   // made at first use, never signalled
} NfpUser;

static int has_reader(int slot) { return (g_npad_style(slot_npad(slot)) & NFC_STYLES) != 0; }

// The device a request's DeviceHandle (its first 8 bytes) names, or -1 when it names none connected now. A device
// whose controller went away forgets its state, as the console's does when the controller leaves.
static int device_of(NfpUser *u, const IpcRequest *rq) {
    uint32_t h[2];
    if (!ipc_in(rq, h, 0, 8) || (h[0] & 0xffff0000u) != NFP_HANDLE_TAG || h[1]) return -1;
    uint32_t npad = h[0] & 0xffff;
    int slot = npad < 8 ? (int)npad : npad == 0x20 ? 8 : -1;
    if (slot < 0) return -1;
    if (!has_reader(slot)) {
        u->state[slot] = DEV_INITIALIZED;
        return -1;
    }
    return slot;
}

// A command the SDK only sends after InitializeNfp (its nn::nfp calls check their own library state first). What
// the console answers before it is not documented: a named stop, not a guess.
static void need_init(NfpUser *u, const IpcRequest *rq) {
    if (u->initialized) return;
    rt_say("nfp:user: IUser command %u came before InitializeNfp; the console's answer is not known here", rq->cmd);
    kern_exit_process(79, "an undocumented nfp:user request was reached");
}

static void copy_event(IpcResponse *rs, KObject **slot) {
    if (!*slot) *slot = kern_event_new(0);
    KObject *r = kern_event_readable(*slot);
    uint32_t h;
    rs->result = kern_handle_add(r, &h);
    kern_obj_unref(r);
    if (!rs->result) rs->copy[rs->ncopy++] = h;
}

// 0 InitializeNfp(pid, u64 aruid, u64 reserved, A buffer RequiredMcuVersionData[]), 300 [S2]
// InitializeWithExtendedApplicationArea (the same and one u32 more, sdk+0x4ff208). The SDK aborts when it fails.
static void user_initialize(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    NfpUser *u = self->state;
    if (!rq->send_pid) {
        rs->result = R_INVALID_HANDLE;
        return;
    }
    plat_mutex_lock(&u->lock);
    u->initialized = 1;
    memset(u->state, DEV_INITIALIZED, sizeof u->state);
    plat_mutex_unlock(&u->lock);
    rt_log("nfp:user: InitializeNfp (cmd %u): NFC on, a reader in each controller that has one, no amiibo", rq->cmd);
}

// 1 FinalizeNfp: detection stops on every device
static void user_finalize(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    NfpUser *u = self->state;
    (void)rq, (void)rs;
    plat_mutex_lock(&u->lock);
    u->initialized = 0;
    memset(u->state, DEV_INITIALIZED, sizeof u->state);
    plat_mutex_unlock(&u->lock);
}

// 2 ListDevices(C buffer DeviceHandle[]) -> s32: the connected controllers with a reader, No1..No8 then Handheld; none
// is 2115-0064 (the SDK's nn::nfp::ListDevices passes the result on, sdk+0x4fe3e0).
static void user_list_devices(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    NfpUser *u = self->state;
    plat_mutex_lock(&u->lock);
    need_init(u, rq);
    uint32_t list[NFP_LIST_MAX * 2] = {0};
    int n = 0;
    for (int s = 0; s < NFP_SLOTS && n < NFP_LIST_MAX; s++) {
        if (!has_reader(s)) {
            u->state[s] = DEV_INITIALIZED;
            continue;
        }
        list[2 * n] = NFP_HANDLE_TAG | slot_npad(s);
        n++;
    }
    plat_mutex_unlock(&u->lock);
    IpcBuf out = ipc_out_buffer(rq, 0);
    int fit = (int)(out.size / 8);
    if (n > fit) n = fit;
    if (!n) {
        rs->result = R_NFP_DEVICE_NOT_FOUND;
        return;
    }
    ipc_write_out(rq, rs, 0, list, (uint64_t)n * 8);
    int32_t count = n;
    IPC_OUT(rs, count);
}

// 3 StartDetection(DeviceHandle): the reader searches; nothing is ever found, so the device stays searching and the
// activate event is never signalled.
static void user_start_detection(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    NfpUser *u = self->state;
    plat_mutex_lock(&u->lock);
    need_init(u, rq);
    int d = device_of(u, rq);
    if (d < 0)
        rs->result = R_NFP_DEVICE_NOT_FOUND;
    else if (u->state[d] != DEV_INITIALIZED && u->state[d] != DEV_TAG_REMOVED)
        rs->result = R_NFP_WRONG_DEVICE_STATE;
    else
        u->state[d] = DEV_SEARCHING;
    plat_mutex_unlock(&u->lock);
    if (!rs->result) rt_log("nfp:user: StartDetection on npad %#x: searching (no amiibo is ever found)", slot_npad(d));
}

// 4 StopDetection(DeviceHandle): back to Initialized; already there is success too
static void user_stop_detection(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    NfpUser *u = self->state;
    plat_mutex_lock(&u->lock);
    need_init(u, rq);
    int d = device_of(u, rq);
    if (d < 0)
        rs->result = R_NFP_DEVICE_NOT_FOUND;
    else
        u->state[d] = DEV_INITIALIZED;
    plat_mutex_unlock(&u->lock);
}

// Every command that needs a tag found or mounted (Mount, Unmount, the application area, Flush, Restore, the tag's
// infos, the extended application area): no tag is ever found, so the device is never in the state they need.
static void user_needs_tag(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    NfpUser *u = self->state;
    plat_mutex_lock(&u->lock);
    need_init(u, rq);
    rs->result = device_of(u, rq) < 0 ? R_NFP_DEVICE_NOT_FOUND : R_NFP_WRONG_DEVICE_STATE;
    plat_mutex_unlock(&u->lock);
}

// 17 GetActivateEventHandle(DeviceHandle), 18 GetDeactivateEventHandle(DeviceHandle) -> event
static void user_device_event(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    NfpUser *u = self->state;
    plat_mutex_lock(&u->lock);
    need_init(u, rq);
    int d = device_of(u, rq);
    if (d < 0)
        rs->result = R_NFP_DEVICE_NOT_FOUND;
    else
        copy_event(rs, rq->cmd == 17 ? &u->activate[d] : &u->deactivate[d]);
    plat_mutex_unlock(&u->lock);
}

// 19 GetState() -> u32: 0 NonInitialized, 1 Initialized. The SDK aborts when it fails (sdk+0x4fd7a8).
static void user_get_state(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    NfpUser *u = self->state;
    (void)rq;
    plat_mutex_lock(&u->lock);
    uint32_t state = (uint32_t)u->initialized;
    plat_mutex_unlock(&u->lock);
    IPC_OUT(rs, state);
}

// 20 GetDeviceState(DeviceHandle) -> u32. The SDK aborts when it fails (sdk+0x4fd83c), so a handle that names no
// connected controller answers 5 Unavailable with success (an assumption: services.md#nfpuser).
static void user_get_device_state(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    NfpUser *u = self->state;
    plat_mutex_lock(&u->lock);
    need_init(u, rq);
    int d = device_of(u, rq);
    uint32_t state = d < 0 ? DEV_UNAVAILABLE : u->state[d];
    plat_mutex_unlock(&u->lock);
    IPC_OUT(rs, state);
}

// 21 GetNpadId(DeviceHandle) -> u32: the controller the reader is in
static void user_get_npad_id(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    NfpUser *u = self->state;
    plat_mutex_lock(&u->lock);
    need_init(u, rq);
    int d = device_of(u, rq);
    plat_mutex_unlock(&u->lock);
    if (d < 0) {
        rs->result = R_NFP_DEVICE_NOT_FOUND;
        return;
    }
    uint32_t npad = slot_npad(d);
    IPC_OUT(rs, npad);
}

// 22 GetApplicationAreaSize(DeviceHandle) -> u32: a fixed 0xd8 (switchbrew)
static void user_get_application_area_size(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    NfpUser *u = self->state;
    plat_mutex_lock(&u->lock);
    need_init(u, rq);
    int d = device_of(u, rq);
    plat_mutex_unlock(&u->lock);
    if (d < 0) {
        rs->result = R_NFP_DEVICE_NOT_FOUND;
        return;
    }
    uint32_t size = NFP_APPLICATION_AREA;
    IPC_OUT(rs, size);
}

// 23 GetAvailabilityChangeEventHandle() -> event: signalled when NFC is switched on or off, which never happens here
static void user_availability_event(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    NfpUser *u = self->state;
    plat_mutex_lock(&u->lock);
    need_init(u, rq);
    copy_event(rs, &u->availability);
    plat_mutex_unlock(&u->lock);
}

static void user_destroy(IpcObject *self) {
    NfpUser *u = self->state;
    for (int s = 0; s < NFP_SLOTS; s++) {
        if (u->activate[s]) kern_obj_unref(u->activate[s]);
        if (u->deactivate[s]) kern_obj_unref(u->deactivate[s]);
    }
    if (u->availability) kern_obj_unref(u->availability);
    free(u);
}

static const IpcCommand USER_CMDS[] = {
    {0, "InitializeNfp", user_initialize},
    {1, "FinalizeNfp", user_finalize},
    {2, "ListDevices", user_list_devices},
    {3, "StartDetection", user_start_detection},
    {4, "StopDetection", user_stop_detection},
    {5, "Mount", user_needs_tag},
    {6, "Unmount", user_needs_tag},
    {7, "OpenApplicationArea", user_needs_tag},
    {8, "GetApplicationArea", user_needs_tag},
    {9, "SetApplicationArea", user_needs_tag},
    {10, "Flush", user_needs_tag},
    {11, "Restore", user_needs_tag},
    {12, "CreateApplicationArea", user_needs_tag},
    {13, "GetTagInfo", user_needs_tag},
    {14, "GetRegisterInfo", user_needs_tag},
    {15, "GetCommonInfo", user_needs_tag},
    {16, "GetModelInfo", user_needs_tag},
    {17, "AttachActivateEvent", user_device_event},
    {18, "AttachDeactivateEvent", user_device_event},
    {19, "GetState", user_get_state},
    {20, "GetDeviceState", user_get_device_state},
    {21, "GetNpadId", user_get_npad_id},
    {22, "GetApplicationAreaSize", user_get_application_area_size},
    {23, "AttachAvailabilityChangeEvent", user_availability_event},
    {24, "RecreateApplicationArea", user_needs_tag},
    {300, "InitializeWithExtendedApplicationArea", user_initialize},
    {301, "GetExtendedApplicationAreaInfo", user_needs_tag},
    {302, "GetExtendedApplicationArea", user_needs_tag},
    {303, "SetExtendedApplicationArea", user_needs_tag},
};
static const IpcInterface USER = {"nn::nfp::detail::IUser", USER_CMDS, COUNT(USER_CMDS), 0, 0, user_destroy};

// ---- IUserManager
static void create_user_interface(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self, (void)rq;
    NfpUser *u = calloc(1, sizeof *u);
    if (!u) rt_fatal("nfp:user: out of host memory");
    ipc_object_return(rs, ipc_object_new(&USER, u));
}

static const IpcCommand MANAGER_CMDS[] = {
    {0, "CreateUserInterface", create_user_interface},
};
static const IpcInterface MANAGER = {"nfp:user (nn::nfp::detail::IUserManager)", MANAGER_CMDS, COUNT(MANAGER_CMDS), 0,
                                     0, NULL};

IpcObject *nfp_user_new(void) { return ipc_object_new(&MANAGER, NULL); }
