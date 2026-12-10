// hid: the application's controllers (nn::hid::IHidServer and the IAppletResource it hands out).
// doc: docs/dev/reference/input.md
// Written for mtf-recomp-v2 from switchbrew's "HID services" (command ids and their arguments) and from what this
// SDK's own client sends and reads (the lifted nn::hid code, input.md); no code copied. The controllers, the players
// and the shared memory are runtime/input's (npad.c, hid_shmem.c); this file is the service's command table.
#include <stdio.h>
#include <string.h>

#include "base/log.h"
#include "dispatch.h"
#include "input/hid_shmem.h"
#include "input/npad.h"
#include "services.h"

static int in_u64(const IpcRequest *rq, uint32_t off, uint64_t *v) { return ipc_in(rq, v, off, 8); }
static int in_u32(const IpcRequest *rq, uint32_t off, uint32_t *v) { return ipc_in(rq, v, off, 4); }

static void copy_object(IpcResponse *rs, KObject *o) {   // takes the reference
    uint32_t h;
    rs->result = kern_handle_add(o, &h);
    kern_obj_unref(o);
    if (!rs->result) rs->copy[rs->ncopy++] = h;
}

// The hold type and handheld activation: kept for their getters; the hold type is also published in the shared
// memory's npad condition, where this SDK reads it (hid_shmem.h). The hold type tells the game how a single Joy-Con
// is held; the console reports a Joy-Con in its own upright frame whatever it is, and the game turns it (nxnative's
// notes; input.md#joy-cons). Handheld activation concerns Joy-Cons on the console's rails, which a PC has none of.
static struct { uint64_t handheld_mode, hold; } g_set = {0, 1};   // defaults: Dual, Horizontal (switchbrew)

// ---- IAppletResource
static void ar_get_shared_memory_handle(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self, (void)rq;
    uint32_t h;
    rs->result = kern_handle_add(hid_shmem(), &h);
    if (!rs->result) rs->copy[rs->ncopy++] = h;
}

static const IpcCommand AR_CMDS[] = {{0, "GetSharedMemoryHandle", ar_get_shared_memory_handle}};
static const IpcInterface APPLET_RESOURCE = {"nn::hid::IAppletResource", AR_CMDS, COUNT(AR_CMDS), 0, 0, NULL};

// ---- IHidServer
static void create_applet_resource(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self, (void)rq;
    ipc_object_return(rs, ipc_object_new(&APPLET_RESOURCE, NULL));
}

// Activate*(AppletResourceUserId): the device's part of the shared memory is updated from now on. Only the npads
// carry anything here; the others (touch screen, mouse, keyboard, debug pad) keep the format's empty lifos, which is
// what a docked console with none of them shows (input.md#what-each-device-shows).
static void activate_quiet(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) { (void)self, (void)rq, (void)rs; }

static void activate_npad(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self, (void)rq, (void)rs;
    hid_npad_activate();
    hid_shmem_npad_hold_type((uint32_t)g_set.hold);
}

static void set_supported_npad_style_set(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {   // u32, u64 aruid
    (void)self;
    uint32_t styles;
    if (!in_u32(rq, 0, &styles)) {
        rs->result = R_INVALID_SIZE;
        return;
    }
    hid_npad_set_styles(styles);
    rt_log("hid: supported npad styles %#x", styles);
}

static void get_supported_npad_style_set(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self, (void)rq;
    uint32_t s = hid_npad_styles();
    IPC_OUT(rs, s);
}

static void set_supported_npad_id_type(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {   // aruid, X u32[]
    (void)self;
    IpcBuf b = ipc_in_buffer(rq, 0);
    uint32_t ids[16];
    int n = (int)(b.size / 4);
    if (n > 16) n = 16;
    if (n && !b.addr) {
        rs->result = R_INVALID_POINTER;
        return;
    }
    memcpy(ids, (const void *)(uintptr_t)b.addr, (size_t)n * 4);
    char list[16 * 6] = "";
    for (int k = 0, at = 0; k < n && at < (int)sizeof list - 6; k++)
        at += snprintf(list + at, sizeof list - (size_t)at, "%s%#x", k ? " " : "", ids[k]);
    rt_log("hid: supported npad ids %s", list);
    hid_npad_set_ids(ids, n);
}

static void acquire_npad_style_set_update_event(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    uint32_t id;
    if (!in_u32(rq, 0, &id)) {
        rs->result = R_INVALID_SIZE;
        return;
    }
    KObject *ev = hid_npad_style_event(id);
    if (!ev) rt_fatal("hid: AcquireNpadStyleSetUpdateEventHandle for npad id %#x, which is none", id);
    copy_object(rs, ev);
}

static void set_npad_joy_hold_type(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {   // aruid, i64
    (void)self;
    if (!in_u64(rq, 8, &g_set.hold)) rs->result = R_INVALID_SIZE;
    else hid_shmem_npad_hold_type((uint32_t)g_set.hold);
}

static void set_handheld_activation_mode(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {   // aruid, i64
    (void)self;
    if (!in_u64(rq, 8, &g_set.handheld_mode) || g_set.handheld_mode > 2) rs->result = R_INVALID_ARGUMENT;
}
static void get_handheld_activation_mode(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self, (void)rq;
    IPC_OUT(rs, g_set.handheld_mode);
}
static void get_npad_joy_hold_type(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self, (void)rq;
    IPC_OUT(rs, g_set.hold);
}

// Commands that take an npad id first: the id is checked as the SDK's own VerifyValidNpadId does (No1..No8, Other,
// Handheld), and what they change only concerns Joy-Cons (assignment) or several controllers (merge, swap).
static int npad_arg(const IpcRequest *rq, uint32_t off, IpcResponse *rs) {
    uint32_t id;
    if (!in_u32(rq, off, &id) || hid_npad_index(id) < 0) {
        rs->result = R_INVALID_ARGUMENT;
        return -1;
    }
    return hid_npad_index(id);
}
// Joy-Con assignment ({u32 id, u32 pad, u64 aruid, i64 device type: 0 left, 1 right}, as libnx sends them): npad.c
// splits a pair or shows a single Joy-Con sideways (Single), or shows it as half a pair (Dual).
static void joy_single_by_default(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    uint32_t id;
    if (npad_arg(rq, 0, rs) >= 0 && in_u32(rq, 0, &id)) hid_npad_joy_single(id, 0, NULL);
}
static int joy_type(const IpcRequest *rq, IpcResponse *rs, uint32_t *id, uint64_t *type) {
    if (npad_arg(rq, 0, rs) < 0 || !in_u32(rq, 0, id)) return 0;
    if (!in_u64(rq, 16, type) || *type > 1) {
        rs->result = R_INVALID_ARGUMENT;
        return 0;
    }
    return 1;
}
static void joy_single(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    uint32_t id;
    uint64_t type;
    if (joy_type(rq, rs, &id, &type)) hid_npad_joy_single(id, type == 1, NULL);
}
// 133 SetNpadJoyAssignmentModeSingleWithDestination (the SDK's SetNpadJoyAssignmentModeSingle(u32 *out, ...), vtable
// +0x248, next after 130..132): -> {bool reassigned, u32 the npad id the other Joy-Con went to}.
static void joy_single_with_destination(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    uint32_t id, out[2] = {0, 0};
    uint64_t type;
    if (!joy_type(rq, rs, &id, &type)) return;
    out[0] = (uint32_t)hid_npad_joy_single(id, type == 1, &out[1]);
    ipc_out(rs, out, sizeof out);
}
static void joy_dual(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    uint32_t id;
    if (npad_arg(rq, 0, rs) >= 0 && in_u32(rq, 0, &id)) hid_npad_joy_dual(id);
}
// DisconnectNpad(u32 id, aruid): the npad's controller turns off as on a console; it is back at its next button press.
static void disconnect_npad(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    uint32_t id;
    if (npad_arg(rq, 0, rs) >= 0 && in_u32(rq, 0, &id)) hid_npad_disconnect(id);
}
// MergeSingleJoyAsDualJoy, SwapNpadAssignment(u32 a, u32 b, aruid): npad.c moves the controllers and answers.
static int two_npads(const IpcRequest *rq, IpcResponse *rs, uint32_t *a, uint32_t *b) {
    if (npad_arg(rq, 0, rs) < 0 || npad_arg(rq, 4, rs) < 0) return 0;
    return in_u32(rq, 0, a) && in_u32(rq, 4, b);
}
static void merge_single_joy(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    uint32_t a, b;
    if (two_npads(rq, rs, &a, &b)) rs->result = hid_npad_merge(a, b);
}
static void swap_npad_assignment(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    uint32_t a, b;
    if (two_npads(rq, rs, &a, &b)) rs->result = hid_npad_swap(a, b);
}

// ---- six-axis sensors and vibration devices: handles are {u8 style index, u8 npad id, u8 device index, u8 0}
// (nxnative docs/reference/services.md: style index 3 full key, 4 handheld, 5 Joy-Con pair, 6 left, 7 right).
static int handle_arg(const IpcRequest *rq, IpcResponse *rs, uint32_t *h) {
    if (!in_u32(rq, 0, h) || ((*h >> 0) & 0xff) < 3 || ((*h >> 0) & 0xff) > 7 || hid_npad_index((*h >> 8) & 0xff) < 0 ||
        ((*h >> 16) & 0xff) > 2) {
        rs->result = R_INVALID_ARGUMENT;
        return 0;
    }
    return 1;
}
// StartSixAxisSensor, StopSixAxisSensor(handle, aruid): npad.c writes the sensor's lifo while it is started.
static void start_six_axis(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    uint32_t h;
    if (handle_arg(rq, rs, &h)) hid_npad_six_axis(h, 1);
}
static void stop_six_axis(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    uint32_t h;
    if (handle_arg(rq, rs, &h)) hid_npad_six_axis(h, 0);
}
// SetGyroscopeZeroDriftMode(handle, u32 mode, aruid): Loose 0, Standard 1, Tight 2: how readily the console's fusion
// takes a gyro reading near zero as zero. The controllers here report their own calibrated rate, so the mode is
// checked and kept nowhere (input.md#six-axis-sensors).
static void set_gyroscope_zero_drift_mode(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    uint32_t h, mode;
    if (!handle_arg(rq, rs, &h)) return;
    if (!in_u32(rq, 4, &mode) || mode > 2) rs->result = R_INVALID_ARGUMENT;
}

// GetVibrationDeviceInfo(handle) -> {u32 type, u32 position}: a Pro Controller, a Joy-Con pair and handheld have a
// linear resonant actuator (type 1) per side, device 0 left (position 1), 1 right (2); a single Joy-Con its own side.
// The answer is the console controller's, whatever actuator the PC's controller has (input.md#vibration).
static void get_vibration_device_info(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    uint32_t h;
    if (!handle_arg(rq, rs, &h)) return;
    uint32_t style = h & 0xff, dev = (h >> 16) & 0xff;
    uint32_t info[2] = {1, style == 6 ? 1u : style == 7 ? 2u : dev == 0 ? 1u : 2u};
    ipc_out(rs, info, sizeof info);
}
// IsVibrationDeviceMounted(handle, aruid) -> bool: the npad holds a controller of the handle's style (style index 3
// FullKey .. 7 JoyRight are style bits 0..4), which has the handle's actuator.
static void is_vibration_device_mounted(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    uint32_t h;
    if (!handle_arg(rq, rs, &h)) return;
    uint8_t on = hid_npad_style((h >> 8) & 0xff) == 1u << ((h & 0xff) - 3);
    IPC_OUT(rs, on);
}
// Vibration values (nn::hid::VibrationValue: amplitude and frequency, low band then high band) go to the controller
// on the handle's npad (npad.c; input.md#vibration). SendVibrationValue(handle, value, aruid).
static void send_vibration_value(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    uint32_t h;
    PadVibration v;
    if (!handle_arg(rq, rs, &h)) return;
    if (!ipc_in(rq, &v, 4, sizeof v)) rs->result = R_INVALID_SIZE;
    else hid_npad_vibrate(h, &v);
}
// SendVibrationValues: two X buffers, the handles (u32 each) and their values (16 bytes each), one value per handle.
// 206 (aruid) and 214, the form this SDK sends (nn::hid::detail::SendVibrationValues, sdk+0x64bd00, when the
// NX-compatible mode is off: the aruid, the two buffers and a mode the SDK sets to 2; switchbrew names no 214 yet).
static void send_vibration_values(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    IpcBuf hb = ipc_in_buffer(rq, 0), vb = ipc_in_buffer(rq, 1);
    uint64_t n = hb.size / 4;
    if (vb.size / sizeof(PadVibration) != n || (n && (!hb.addr || !vb.addr))) {
        rs->result = R_INVALID_ARGUMENT;
        return;
    }
    const uint8_t *hs = (const uint8_t *)(uintptr_t)hb.addr, *vs = (const uint8_t *)(uintptr_t)vb.addr;
    for (uint64_t k = 0; k < n; k++) {
        uint32_t h;
        PadVibration v;
        memcpy(&h, hs + k * 4, 4), memcpy(&v, vs + k * sizeof v, sizeof v);
        if ((h & 0xff) < 3 || (h & 0xff) > 7 || hid_npad_index((h >> 8) & 0xff) < 0 || ((h >> 16) & 0xff) > 2) {
            rs->result = R_INVALID_ARGUMENT;
            return;
        }
        hid_npad_vibrate(h, &v);
    }
}

static void activate_vibration_device(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    uint32_t h;
    handle_arg(rq, rs, &h);
}
static const IpcCommand AVDL_CMDS[] = {{0, "ActivateVibrationDevice", activate_vibration_device}};
static const IpcInterface ACTIVE_VIBRATION_DEVICE_LIST = {"nn::hid::IActiveVibrationDeviceList", AVDL_CMDS,
                                                          COUNT(AVDL_CMDS), 0, 0, NULL};
static void create_active_vibration_device_list(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self, (void)rq;
    ipc_object_return(rs, ipc_object_new(&ACTIVE_VIBRATION_DEVICE_LIST, NULL));
}

// SetTouchScreenResolution(u32 width, u32 height, aruid): the size the game's touch coordinates use. Docked, the
// console's screen is off and the touch lifo stays empty, so the size is only checked and kept.
static struct { uint32_t w, h; } g_touch;
static void set_touch_screen_resolution(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    if (!in_u32(rq, 0, &g_touch.w) || !in_u32(rq, 4, &g_touch.h)) rs->result = R_INVALID_SIZE;
    else rt_log("hid: touch screen resolution %ux%u (docked: no touches)", g_touch.w, g_touch.h);
}

static const IpcCommand HID_CMDS[] = {
    {0, "CreateAppletResource", create_applet_resource},
    {1, "ActivateDebugPad", activate_quiet},
    {11, "ActivateTouchScreen", activate_quiet},
    {21, "ActivateMouse", activate_quiet},
    {31, "ActivateKeyboard", activate_quiet},
    {100, "SetSupportedNpadStyleSet", set_supported_npad_style_set},
    {101, "GetSupportedNpadStyleSet", get_supported_npad_style_set},
    {102, "SetSupportedNpadIdType", set_supported_npad_id_type},
    {103, "ActivateNpad", activate_npad},
    {106, "AcquireNpadStyleSetUpdateEventHandle", acquire_npad_style_set_update_event},
    {109, "ActivateNpadWithRevision", activate_npad},
    {66, "StartSixAxisSensor", start_six_axis},
    {67, "StopSixAxisSensor", stop_six_axis},
    {79, "SetGyroscopeZeroDriftMode", set_gyroscope_zero_drift_mode},
    {107, "DisconnectNpad", disconnect_npad},
    {120, "SetNpadJoyHoldType", set_npad_joy_hold_type},
    {121, "GetNpadJoyHoldType", get_npad_joy_hold_type},
    {122, "SetNpadJoyAssignmentModeSingleByDefault", joy_single_by_default},
    {123, "SetNpadJoyAssignmentModeSingle", joy_single},
    {124, "SetNpadJoyAssignmentModeDual", joy_dual},
    {125, "MergeSingleJoyAsDualJoy", merge_single_joy},
    {128, "SetNpadHandheldActivationMode", set_handheld_activation_mode},
    {129, "GetNpadHandheldActivationMode", get_handheld_activation_mode},
    {130, "SwapNpadAssignment", swap_npad_assignment},
    {133, "SetNpadJoyAssignmentModeSingleWithDestination", joy_single_with_destination},
    {200, "GetVibrationDeviceInfo", get_vibration_device_info},
    {201, "SendVibrationValue", send_vibration_value},
    {203, "CreateActiveVibrationDeviceList", create_active_vibration_device_list},
    {206, "SendVibrationValues", send_vibration_values},
    {211, "IsVibrationDeviceMounted", is_vibration_device_mounted},
    {214, "SendVibrationValues (Switch 2 form)", send_vibration_values},
    {1004, "SetTouchScreenResolution", set_touch_screen_resolution},
};
// The pointer buffer: the SDK sends the npad id list of SetSupportedNpadIdType as an X buffer, which its client
// refuses (an abort in nn::hid::SetSupportedNpadIdType) when the session reports no pointer buffer. The console's
// size was not read; 0x1000 holds every hid request this SDK sends (input.md#known-problems).
#define HID_POINTER_BUFFER 0x1000
static const IpcInterface HID = {"hid (nn::hid::IHidServer)", HID_CMDS, COUNT(HID_CMDS), HID_POINTER_BUFFER, 0, NULL};

IpcObject *hid_new(void) { return ipc_object_new(&HID, NULL); }
