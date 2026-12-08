// nfp:user: amiibo (nn::nfp::detail::IUserManager and the IUser it hands out). The console answered for has NFC on
// and a reader in each controller that carries one. What is held to the readers comes from the tag source
// (runtime/nfc): by default nothing, so detection starts and finds nothing and every command that needs a tag answers
// that the device is in the wrong state; with a virtual amiibo presented the same state machine goes through tag
// found, mounted and removed. One code path serves both.
// doc: docs/dev/reference/services.md#nfpuser
//
// Written for mtf-recomp-v2 from switchbrew's "NFC services" (command ids and arguments, the State and DeviceState
// values, the structures' layouts), the SDK's own client code (which command each nn::nfp call sends and what it
// does with the answer, measured on its lifted code: services.md names the addresses) and nxnative's notes on what
// the console does (facts only); no code copied.
#include <stdlib.h>
#include <string.h>

#include "base/log.h"
#include "base/result.h"
#include "dispatch.h"
#include "input/npad.h"
#include "nfc/amiibo_record.h"
#include "nfc/nfc.h"
#include "platform/platform.h"
#include "services.h"

// Module 115 (nfp). 64: the SDK's own answer when it finds no device (nn::nfp::StartDetection and
// nn::nfp::detail::CheckError return 0x8073 themselves, sdk+0x4fe4c8, sdk+0x502504). 73: the device is not in the
// state the command needs (no tag found or mounted, or not mounted for what the command reads). The others are
// switchbrew's descriptions for module 127's twin list (the same descriptions on 115): 65 invalid argument, 68
// application area too large, 128 no application area, 144 damaged data, 152 access id mismatch, 168 area exists;
// 120 (the owner is not registered) and 113 (a write failed) are assumptions. doc: services.md#nfpuser
#define R_NFP(d) R_MODULE(115, d)
#define R_NFP_DEVICE_NOT_FOUND R_NFP(64)
#define R_NFP_INVALID_ARGUMENT R_NFP(65)
#define R_NFP_AREA_TOO_LARGE R_NFP(68)
#define R_NFP_WRONG_DEVICE_STATE R_NFP(73)
#define R_NFP_WRITE_FAILED R_NFP(113)
#define R_NFP_NOT_REGISTERED R_NFP(120)
#define R_NFP_NO_AREA R_NFP(128)
#define R_NFP_DAMAGED R_NFP(144)
#define R_NFP_AREA_ID_MISMATCH R_NFP(152)
#define R_NFP_AREA_EXISTS R_NFP(168)

// DeviceState (switchbrew)
enum { DEV_INITIALIZED = 0, DEV_SEARCHING = 1, DEV_TAG_FOUND = 2, DEV_TAG_REMOVED = 3, DEV_MOUNTED = 4,
       DEV_UNAVAILABLE = 5 };
// MountTarget bits (switchbrew: Rom 1, Ram 2, All 3)
enum { MOUNT_ROM = 1, MOUNT_RAM = 2 };

#define NFP_SLOTS 9                 // npads No1..No8 and Handheld
#define NFP_LIST_MAX 10             // ListDevices writes at most 10 handles (switchbrew)
#define NFP_HANDLE_TAG 0x4e460000u  // a DeviceHandle's first word: this tag | the npad id (an opaque value to the SDK)

// The NpadStyleTag bits of controllers with an NFC reader: a Pro Controller (FullKey), the Joy-Cons on the console
// (Handheld), a pair (JoyDual) and a right Joy-Con alone (JoyRight). A left Joy-Con alone has none.
#define NFC_STYLES (1u << 0 | 1u << 1 | 1u << 2 | 1u << 4)

static uint32_t (*g_npad_style)(uint32_t npad_id) = hid_npad_style;

void nfp_set_npad_source(uint32_t (*style)(uint32_t npad_id)) { g_npad_style = style ? style : hid_npad_style; }

static uint32_t slot_npad(int slot) { return slot < 8 ? (uint32_t)slot : 0x20u; }

typedef struct {
    uint8_t state;
    uint8_t mount;       // the MountTarget bits while the device is mounted
    uint8_t area_open;   // OpenApplicationArea or CreateApplicationArea succeeded since the mount
    AmiiboTag tag;       // the tag found (valid from TagFound to the removal)
    AmiiboRecord rec;    // its record, loaded at the mount; changes stay here until Flush
} NfpDevice;

// Lock order: `lock`, then hid's npad lock (hid never calls into nfp) and the tag source's lock (nfc.c); a listener
// call runs without nfc's locks held and takes `lock`, so nothing here calls into nfc's watch or listen with `lock` held.
typedef struct {
    PlatMutex lock;
    int initialized;                    // InitializeNfp sent and no FinalizeNfp since: GetState's answer
    int listener, watching;             // the tag source's listener id; 1 while this IUser searches and has told nfc
    NfpDevice dev[NFP_SLOTS];
    KObject *activate[NFP_SLOTS], *deactivate[NFP_SLOTS], *availability;   // made at first use
} NfpUser;

static int has_reader(int slot) { return (g_npad_style(slot_npad(slot)) & NFC_STYLES) != 0; }

// The slot of the reader a held tag is at: the first device that has one (No1, else the next, Handheld last)
static int held_slot(void) {
    for (int s = 0; s < NFP_SLOTS; s++)
        if (has_reader(s)) return s;
    return -1;
}

static void forget(NfpDevice *d) { memset(d, 0, sizeof *d); }

// Brings every device in line with what the source holds: a searching device at the held tag's reader finds it
// (activate event); a device whose tag is gone, or sits at another reader, has it removed (deactivate event) and
// leaves the mount. Whatever was written and not flushed is lost with the mount, as on the console.
static void refresh(NfpUser *u) {
    AmiiboTag t;
    int on = nfc_held(&t), hs = on ? held_slot() : -1;
    for (int s = 0; s < NFP_SLOTS; s++) {
        NfpDevice *d = &u->dev[s];
        if (s == hs && d->state == DEV_SEARCHING) {
            d->tag = t;
            d->state = DEV_TAG_FOUND;
            rt_log("nfp:user: a tag was found at npad %#x", slot_npad(s));
            if (u->activate[s]) kern_event_signal(u->activate[s]);
        } else if (s != hs && (d->state == DEV_TAG_FOUND || d->state == DEV_MOUNTED)) {
            d->state = DEV_TAG_REMOVED;
            d->mount = d->area_open = 0;
            rt_log("nfp:user: the tag left npad %#x", slot_npad(s));
            if (u->deactivate[s]) kern_event_signal(u->deactivate[s]);
        }
    }
}

// Tells the tag source whether this IUser is searching, after `lock` is released (the source may call back).
static void sync_watch(NfpUser *u) {
    plat_mutex_lock(&u->lock);
    int want = 0;
    for (int s = 0; s < NFP_SLOTS; s++) want |= u->dev[s].state == DEV_SEARCHING;
    int change = want != u->watching;
    u->watching = want;
    plat_mutex_unlock(&u->lock);
    if (change) nfc_watch(want);
}

static void on_source_change(void *ctx) {
    NfpUser *u = ctx;
    plat_mutex_lock(&u->lock);
    if (u->initialized) refresh(u);
    plat_mutex_unlock(&u->lock);
}

// The device a request's DeviceHandle (its first 8 bytes) names, or -1 when it names none connected now. A device
// whose controller went away forgets its state, as the console's does when the controller leaves.
static int device_of(NfpUser *u, const IpcRequest *rq) {
    uint32_t h[2];
    if (!ipc_in(rq, h, 0, 8) || (h[0] & 0xffff0000u) != NFP_HANDLE_TAG || h[1]) return -1;
    uint32_t npad = h[0] & 0xffff;
    int slot = npad < 8 ? (int)npad : npad == 0x20 ? 8 : -1;
    if (slot < 0) return -1;
    if (!has_reader(slot)) {
        forget(&u->dev[slot]);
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

// The start of a command that names a device: locks, checks the library is initialised, resolves the device,
// brings the states up to date. Returns the device with the lock held, or NULL with rs->result set and the lock
// released.
static NfpDevice *begin(IpcObject *self, const IpcRequest *rq, IpcResponse *rs, int *slot) {
    NfpUser *u = self->state;
    plat_mutex_lock(&u->lock);
    need_init(u, rq);
    int d = device_of(u, rq);
    if (d < 0) {
        rs->result = R_NFP_DEVICE_NOT_FOUND;
        plat_mutex_unlock(&u->lock);
        return NULL;
    }
    refresh(u);
    if (slot) *slot = d;
    return &u->dev[d];
}

static void end(IpcObject *self) {
    NfpUser *u = self->state;
    plat_mutex_unlock(&u->lock);
    sync_watch(u);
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
    for (int s = 0; s < NFP_SLOTS; s++) forget(&u->dev[s]);
    plat_mutex_unlock(&u->lock);
    rt_log("nfp:user: InitializeNfp (cmd %u): NFC on, a reader in each controller that has one; tag source: %s",
           rq->cmd, nfc_source()->name);
}

// 1 FinalizeNfp: detection stops on every device, a mount ends
static void user_finalize(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    NfpUser *u = self->state;
    (void)rq, (void)rs;
    plat_mutex_lock(&u->lock);
    u->initialized = 0;
    for (int s = 0; s < NFP_SLOTS; s++) forget(&u->dev[s]);
    plat_mutex_unlock(&u->lock);
    sync_watch(u);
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
            forget(&u->dev[s]);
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

// 3 StartDetection(DeviceHandle): the reader searches. A tag already held to it is found at once; otherwise the
// device stays searching and the activate event is signalled when one arrives.
static void user_start_detection(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    int slot;
    NfpDevice *d = begin(self, rq, rs, &slot);
    if (!d) return;
    if (d->state != DEV_INITIALIZED && d->state != DEV_TAG_REMOVED)
        rs->result = R_NFP_WRONG_DEVICE_STATE;
    else {
        forget(d);
        d->state = DEV_SEARCHING;
        refresh(self->state);
        rt_log("nfp:user: StartDetection on npad %#x: %s", slot_npad(slot),
               d->state == DEV_SEARCHING ? "searching" : "a tag is held to it");
    }
    end(self);
}

// 4 StopDetection(DeviceHandle): back to Initialized, whatever it was doing (a mount ends); already there is success too
static void user_stop_detection(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    NfpDevice *d = begin(self, rq, rs, NULL);
    if (!d) return;
    forget(d);
    end(self);
}

// 5 Mount(DeviceHandle, u32 ModelType, u32 MountTarget): the tag found is mounted. The record of the figure is read
// (a new figure has a blank one); ModelType is 0 (amiibo) and MountTarget 1 Rom, 2 Ram or 3 both.
static void user_mount(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    uint32_t model, target;
    NfpDevice *d = begin(self, rq, rs, NULL);
    if (!d) return;
    if (!ipc_in(rq, &model, 8, 4) || !ipc_in(rq, &target, 12, 4))
        rs->result = R_INVALID_SIZE;
    else if (d->state != DEV_TAG_FOUND)
        rs->result = R_NFP_WRONG_DEVICE_STATE;
    else if (model != 0 || target < MOUNT_ROM || target > (MOUNT_ROM | MOUNT_RAM))
        rs->result = R_NFP_INVALID_ARGUMENT;
    else if (amiibo_record_load(d->tag.uid, &d->rec) < 0)
        rs->result = R_NFP_DAMAGED;
    else {
        d->state = DEV_MOUNTED;
        d->mount = (uint8_t)target;
        d->area_open = 0;
    }
    end(self);
}

// 6 Unmount(DeviceHandle): the mount ends, what was not flushed is dropped; the tag is found again. After the tag
// left, the device stays removed (an assumption: the console's answer is not known).
static void user_unmount(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    NfpDevice *d = begin(self, rq, rs, NULL);
    if (!d) return;
    if (d->state == DEV_MOUNTED) {
        d->state = DEV_TAG_FOUND;
        d->mount = d->area_open = 0;
    } else if (d->state != DEV_TAG_REMOVED)
        rs->result = R_NFP_WRONG_DEVICE_STATE;
    end(self);
}

// The mounted device for a command that needs the Rom or the Ram mount (0: any), or NULL with the result set
static NfpDevice *mounted(IpcObject *self, const IpcRequest *rq, IpcResponse *rs, unsigned need) {
    NfpDevice *d = begin(self, rq, rs, NULL);
    if (!d) return NULL;
    if (d->state != DEV_MOUNTED || (need && !(d->mount & need))) {
        rs->result = R_NFP_WRONG_DEVICE_STATE;
        end(self);
        return NULL;
    }
    return d;
}

static void commit(NfpDevice *d, IpcResponse *rs) {
    d->rec.write_counter++;
    d->rec.last_write = amiibo_today();
    if (!amiibo_record_save(&d->rec)) {
        d->rec.write_counter--;
        rs->result = R_NFP_WRITE_FAILED;
    }
}

// 7 OpenApplicationArea(DeviceHandle, u32 access id)
static void user_open_area(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    uint32_t id;
    NfpDevice *d = mounted(self, rq, rs, MOUNT_RAM);
    if (!d) return;
    if (!ipc_in(rq, &id, 8, 4))
        rs->result = R_INVALID_SIZE;
    else if (!d->rec.has_area)
        rs->result = R_NFP_NO_AREA;
    else if (d->rec.access_id != id)
        rs->result = R_NFP_AREA_ID_MISMATCH;
    else
        d->area_open = 1;
    end(self);
}

// 8 GetApplicationArea(DeviceHandle, B buffer) -> u32: the bytes written (at most the area's 0xd8)
static void user_get_area(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    NfpDevice *d = mounted(self, rq, rs, MOUNT_RAM);
    if (!d) return;
    if (!d->rec.has_area)
        rs->result = R_NFP_NO_AREA;
    else if (!d->area_open)
        rs->result = R_NFP_WRONG_DEVICE_STATE;
    else {
        uint32_t n = (uint32_t)ipc_write_out(rq, rs, 0, d->rec.area, AMIIBO_AREA_SIZE);
        IPC_OUT(rs, n);
    }
    end(self);
}

// 9 SetApplicationArea(DeviceHandle, A buffer): the first bytes of the area change, in memory until Flush
static void user_set_area(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    NfpDevice *d = mounted(self, rq, rs, MOUNT_RAM);
    if (!d) return;
    IpcBuf in = ipc_in_buffer(rq, 0);
    if (!d->rec.has_area)
        rs->result = R_NFP_NO_AREA;
    else if (!d->area_open)
        rs->result = R_NFP_WRONG_DEVICE_STATE;
    else if (in.size > AMIIBO_AREA_SIZE)
        rs->result = R_NFP_AREA_TOO_LARGE;
    else if (in.size)
        memcpy(d->rec.area, (const void *)(uintptr_t)in.addr, in.size);
    end(self);
}

// 10 Flush(DeviceHandle): what was written goes to the figure's record; the write counter counts up
static void user_flush(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    NfpDevice *d = mounted(self, rq, rs, MOUNT_RAM);
    if (!d) return;
    commit(d, rs);
    end(self);
}

// 12 CreateApplicationArea(DeviceHandle, u32 access id, A buffer), 24 RecreateApplicationArea (the same, over an
// area that exists): written to the record at once, as nxnative reports the console does
static void user_create_area(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    uint32_t id;
    NfpDevice *d = mounted(self, rq, rs, MOUNT_RAM);
    if (!d) return;
    IpcBuf in = ipc_in_buffer(rq, 0);
    int recreate = rq->cmd == 24;
    if (!ipc_in(rq, &id, 8, 4))
        rs->result = R_INVALID_SIZE;
    else if (recreate ? !d->rec.has_area : d->rec.has_area)
        rs->result = recreate ? R_NFP_NO_AREA : R_NFP_AREA_EXISTS;
    else if (in.size > AMIIBO_AREA_SIZE)
        rs->result = R_NFP_AREA_TOO_LARGE;
    else {
        memset(d->rec.area, 0, sizeof d->rec.area);
        if (in.size) memcpy(d->rec.area, (const void *)(uintptr_t)in.addr, in.size);
        d->rec.has_area = 1;
        d->rec.access_id = id;
        d->area_open = 1;
        commit(d, rs);
    }
    end(self);
}

// The commands whose console answer for a mounted tag is not known (Restore, the extended application area): with no
// tag mounted they answer like the others; with one, the run stops naming the command.
static void user_unknown_for_tag(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    NfpDevice *d = begin(self, rq, rs, NULL);
    if (!d) return;
    if (d->state != DEV_MOUNTED) {
        rs->result = R_NFP_WRONG_DEVICE_STATE;
        end(self);
        return;
    }
    rt_say("nfp:user: IUser command %u on a mounted tag: the console's answer is not known here", rq->cmd);
    kern_exit_process(79, "an undocumented nfp:user request was reached");
}

static void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v, p[1] = (uint8_t)(v >> 8); }
static void put_date(uint8_t *p, AmiiboDate d) { put16(p, d.year), p[2] = d.month, p[3] = d.day; }

// 13 GetTagInfo(DeviceHandle) -> TagInfo (0x58): the UID, protocol 1 (type A) and tag type 2 (type 2): yuzu's values
// for an NTAG215 (an assumption: services.md#nfpuser)
static void user_get_tag_info(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    NfpDevice *d = begin(self, rq, rs, NULL);
    if (!d) return;
    if (d->state != DEV_TAG_FOUND && d->state != DEV_MOUNTED)
        rs->result = R_NFP_WRONG_DEVICE_STATE;
    else {
        uint8_t b[0x58] = {0};
        memcpy(b, d->tag.uid, AMIIBO_UID_LEN);
        b[0xa] = AMIIBO_UID_LEN;
        b[0x20] = 1;
        b[0x24] = 2;
        ipc_write_out(rq, rs, 0, b, sizeof b);
    }
    end(self);
}

// 14 GetRegisterInfo -> RegisterInfo (0x100): mounted with the Rom; an unregistered figure has none
static void user_get_register_info(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    NfpDevice *d = mounted(self, rq, rs, MOUNT_ROM);
    if (!d) return;
    if (!d->rec.registered)
        rs->result = R_NFP_NOT_REGISTERED;
    else {
        uint8_t b[0x100] = {0};
        memcpy(b, d->rec.mii, AMIIBO_MII_SIZE);
        put_date(b + 0x58, d->rec.first_write);
        memcpy(b + 0x5c, d->rec.nickname, AMIIBO_NAME_SIZE);
        b[0x85] = d->rec.font_region;
        ipc_write_out(rq, rs, 0, b, sizeof b);
    }
    end(self);
}

// 15 GetCommonInfo -> CommonInfo (0x40): mounted with the Rom
static void user_get_common_info(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    NfpDevice *d = mounted(self, rq, rs, MOUNT_ROM);
    if (!d) return;
    uint8_t b[0x40] = {0};
    put_date(b, d->rec.last_write);
    put16(b + 4, d->rec.write_counter);
    b[8] = AMIIBO_AREA_SIZE;
    ipc_write_out(rq, rs, 0, b, sizeof b);
    end(self);
}

// 16 GetModelInfo -> ModelInfo (0x40): character id (3 bytes, as the tag has them), series at +3, the model number
// byte-swapped at +4, the figure type at +6 (nxnative's notes on the SDK's structure)
static void user_get_model_info(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    NfpDevice *d = mounted(self, rq, rs, 0);
    if (!d) return;
    uint8_t b[0x40] = {0};
    const uint8_t *m = d->tag.model_raw;
    memcpy(b, m, 3);
    b[3] = m[6];
    b[4] = m[5], b[5] = m[4];
    b[6] = m[3];
    ipc_write_out(rq, rs, 0, b, sizeof b);
    end(self);
}

// 17 GetActivateEventHandle(DeviceHandle), 18 GetDeactivateEventHandle(DeviceHandle) -> event
static void user_device_event(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    int slot;
    NfpDevice *d = begin(self, rq, rs, &slot);
    if (!d) return;
    NfpUser *u = self->state;
    copy_event(rs, rq->cmd == 17 ? &u->activate[slot] : &u->deactivate[slot]);
    end(self);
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
    if (d >= 0) refresh(u);
    uint32_t state = d < 0 ? DEV_UNAVAILABLE : u->dev[d].state;
    plat_mutex_unlock(&u->lock);
    IPC_OUT(rs, state);
}

// 21 GetNpadId(DeviceHandle) -> u32: the controller the reader is in
static void user_get_npad_id(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    int slot;
    NfpDevice *d = begin(self, rq, rs, &slot);
    if (!d) return;
    uint32_t npad = slot_npad(slot);
    IPC_OUT(rs, npad);
    end(self);
}

// 22 GetApplicationAreaSize(DeviceHandle) -> u32: a fixed 0xd8 (switchbrew)
static void user_get_application_area_size(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    NfpDevice *d = begin(self, rq, rs, NULL);
    if (!d) return;
    uint32_t size = AMIIBO_AREA_SIZE;
    IPC_OUT(rs, size);
    end(self);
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
    nfc_unlisten(u->listener);
    if (u->watching) nfc_watch(0);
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
    {5, "Mount", user_mount},
    {6, "Unmount", user_unmount},
    {7, "OpenApplicationArea", user_open_area},
    {8, "GetApplicationArea", user_get_area},
    {9, "SetApplicationArea", user_set_area},
    {10, "Flush", user_flush},
    {11, "Restore", user_unknown_for_tag},
    {12, "CreateApplicationArea", user_create_area},
    {13, "GetTagInfo", user_get_tag_info},
    {14, "GetRegisterInfo", user_get_register_info},
    {15, "GetCommonInfo", user_get_common_info},
    {16, "GetModelInfo", user_get_model_info},
    {17, "AttachActivateEvent", user_device_event},
    {18, "AttachDeactivateEvent", user_device_event},
    {19, "GetState", user_get_state},
    {20, "GetDeviceState", user_get_device_state},
    {21, "GetNpadId", user_get_npad_id},
    {22, "GetApplicationAreaSize", user_get_application_area_size},
    {23, "AttachAvailabilityChangeEvent", user_availability_event},
    {24, "RecreateApplicationArea", user_create_area},
    {300, "InitializeWithExtendedApplicationArea", user_initialize},
    {301, "GetExtendedApplicationAreaInfo", user_unknown_for_tag},
    {302, "GetExtendedApplicationArea", user_unknown_for_tag},
    {303, "SetExtendedApplicationArea", user_unknown_for_tag},
};
static const IpcInterface USER = {"nn::nfp::detail::IUser", USER_CMDS, COUNT(USER_CMDS), 0, 0, user_destroy};

// ---- IUserManager
static void create_user_interface(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self, (void)rq;
    NfpUser *u = calloc(1, sizeof *u);
    if (!u) rt_fatal("nfp:user: out of host memory");
    u->listener = nfc_listen(on_source_change, u);
    if (u->listener < 0) rt_log("nfp:user: no room for another listener on the tag source: this session sees tags only when it asks");
    ipc_object_return(rs, ipc_object_new(&USER, u));
}

static const IpcCommand MANAGER_CMDS[] = {
    {0, "CreateUserInterface", create_user_interface},
};
static const IpcInterface MANAGER = {"nfp:user (nn::nfp::detail::IUserManager)", MANAGER_CMDS, COUNT(MANAGER_CMDS), 0,
                                     0, NULL};

IpcObject *nfp_user_new(void) { return ipc_object_new(&MANAGER, NULL); }
