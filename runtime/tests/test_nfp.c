// Self-test of nfp:user: the service through its manager and the IUser it hands out, as the SDK's nn::nfp client
// drives it, against NFC readers that never hold a tag. doc: docs/dev/reference/services.md#nfpuser
#include <stdio.h>
#include <string.h>

#include "base/result.h"
#include "kernel/kernel.h"
#include "base/cfg.h"
#include "nfc/nfc.h"
#include "platform/platform.h"
#include "selftest.h"
#include "services/services.h"

#define R_NFP_NO_DEVICE R_MODULE(115, 64)
#define R_NFP_BAD_STATE R_MODULE(115, 73)
#define R_NFP_BAD_ARG R_MODULE(115, 65)
#define R_NFP_AREA_BIG R_MODULE(115, 68)
#define R_NFP_NOT_REGISTERED R_MODULE(115, 120)
#define R_NFP_NO_AREA R_MODULE(115, 128)
#define R_NFP_ID_MISMATCH R_MODULE(115, 152)
#define R_NFP_AREA_EXISTS R_MODULE(115, 168)

static uint32_t g_style[0x21];   // the style each npad shows: 1 FullKey, 2 Handheld, 4 JoyDual, 8 JoyLeft, 16 JoyRight
static uint32_t style_of(uint32_t id) { return id < 0x21 ? g_style[id] : 0; }

static uint64_t g_hbuf;
// 1 when the event behind handle h is signalled now (a wait with a timeout of zero)
static int signalled(Cpu *c, uint32_t h) {
    if (!g_hbuf) g_hbuf = st_alloc(0x1000);
    *(uint32_t *)(uintptr_t)g_hbuf = h;
    return st_svc(c, 0x18, 4, (uint64_t)0, g_hbuf, (uint64_t)1, (uint64_t)0) == 0;
}

static uint32_t call_h(IpcObject *u, uint32_t cmd, uint64_t handle, IpcResponse *rs) {
    IpcRequest rq = {.in = (const uint8_t *)&handle, .in_size = 8};
    return st_call(u, cmd, &rq, rs);
}

static uint32_t call_args(IpcObject *u, uint32_t cmd, uint64_t dev, uint32_t a, uint32_t b, const void *buf, uint32_t n,
                          IpcResponse *rs);

static uint32_t out32(const IpcResponse *rs) {
    uint32_t v = 0xdeadbeef;
    if (rs->out_size >= 4) memcpy(&v, rs->out, 4);
    return v;
}

static void check_events(Cpu *c, IpcObject *u, uint64_t dev) {
    IpcResponse rs;
    for (uint32_t cmd = 17; cmd <= 18; cmd++) {   // AttachActivateEvent, AttachDeactivateEvent
        CHECK_EQ(call_h(u, cmd, dev, &rs), 0);
        CHECK_EQ(rs.ncopy, 1);
        if (rs.ncopy == 1) {
            CHECK(!signalled(c, rs.copy[0]));   // no tag is ever held to the reader
            st_svc(c, 0x16, 1, (uint64_t)rs.copy[0]);
        }
    }
    IpcRequest none = {0};
    CHECK_EQ(st_call(u, 23, &none, &rs), 0);   // AttachAvailabilityChangeEvent: NFC never switches
    CHECK_EQ(rs.ncopy, 1);
    if (rs.ncopy == 1) {
        CHECK(!signalled(c, rs.copy[0]));
        st_svc(c, 0x16, 1, (uint64_t)rs.copy[0]);
    }
    CHECK_EQ(call_h(u, 17, 0x1234567800000000ull, &rs), R_NFP_NO_DEVICE);   // a handle that names no device
}

static void t_nfp(Cpu *c) {
    nfp_set_npad_source(style_of);
    memset(g_style, 0, sizeof g_style);
    IpcObject *mgr = nfp_user_new();
    IpcRequest none = {0};
    IpcResponse rs;
    CHECK_EQ(st_call(mgr, 0, &none, &rs), 0);   // CreateUserInterface
    CHECK_EQ(rs.nobjects, 1);
    IpcObject *u = rs.objects[0];

    CHECK_EQ(st_call(u, 19, &none, &rs), 0);    // GetState before InitializeNfp: NonInitialized
    CHECK_EQ(out32(&rs), 0);

    uint64_t zero[2] = {0, 0};
    IpcRequest init = {.in = (const uint8_t *)zero, .in_size = 16};
    CHECK_EQ(st_call(u, 0, &init, &rs), R_INVALID_HANDLE);   // InitializeNfp wants the process id
    init.send_pid = 1;
    CHECK_EQ(st_call(u, 0, &init, &rs), 0);
    CHECK_EQ(st_call(u, 19, &none, &rs), 0);
    CHECK_EQ(out32(&rs), 1);

    uint64_t g = st_alloc(0x1000);
    IpcRequest list = {.c = {{g, 10 * 8}}, .nc = 1};
    CHECK_EQ(st_call(u, 2, &list, &rs), R_NFP_NO_DEVICE);   // ListDevices with no controller: no device
    g_style[0] = 1, g_style[1] = 8, g_style[2] = 16, g_style[0x20] = 2;   // Pro, left Joy-Con alone, right alone, handheld
    memset((void *)(uintptr_t)g, 0, 80);
    CHECK_EQ(st_call(u, 2, &list, &rs), 0);
    CHECK_EQ(out32(&rs), 3);                     // the left Joy-Con alone has no reader
    CHECK_EQ(rs.c_written[0], 3 * 8);
    uint64_t dev[3];
    memcpy(dev, (void *)(uintptr_t)g, sizeof dev);
    CHECK(dev[0] != dev[1] && dev[1] != dev[2]);
    IpcRequest small = {.c = {{g, 8}}, .nc = 1};   // room for one handle: the list is cut there
    CHECK_EQ(st_call(u, 2, &small, &rs), 0);
    CHECK_EQ(out32(&rs), 1);

    CHECK_EQ(call_h(u, 20, dev[0], &rs), 0);     // GetDeviceState: Initialized
    CHECK_EQ(out32(&rs), 0);
    CHECK_EQ(call_h(u, 21, dev[0], &rs), 0);     // GetNpadId: the first is No1
    CHECK_EQ(out32(&rs), 0);
    CHECK_EQ(call_h(u, 21, dev[2], &rs), 0);
    CHECK_EQ(out32(&rs), 0x20);                  // the last is Handheld
    CHECK_EQ(call_h(u, 22, dev[0], &rs), 0);     // GetApplicationAreaSize
    CHECK_EQ(out32(&rs), 0xd8);

    CHECK_EQ(call_h(u, 3, dev[0], &rs), 0);      // StartDetection: searching, and it finds nothing
    CHECK_EQ(call_h(u, 20, dev[0], &rs), 0);
    CHECK_EQ(out32(&rs), 1);
    CHECK_EQ(call_h(u, 20, dev[1], &rs), 0);     // another device is untouched
    CHECK_EQ(out32(&rs), 0);
    CHECK_EQ(call_h(u, 3, dev[0], &rs), R_NFP_BAD_STATE);   // already searching
    check_events(c, u, dev[0]);

    // every command that needs a tag: the device is searching, so its state is wrong
    static const uint32_t NEED_TAG[] = {5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 24, 301, 302, 303};
    for (int i = 0; i < COUNT(NEED_TAG); i++) CHECK_EQ(call_args(u, NEED_TAG[i], dev[0], 0, 1, NULL, 0, &rs), R_NFP_BAD_STATE);
    CHECK_EQ(call_h(u, 13, 0x1234567800000000ull, &rs), R_NFP_NO_DEVICE);

    CHECK_EQ(call_h(u, 4, dev[0], &rs), 0);      // StopDetection: back to Initialized, again is fine
    CHECK_EQ(call_h(u, 4, dev[0], &rs), 0);
    CHECK_EQ(call_h(u, 20, dev[0], &rs), 0);
    CHECK_EQ(out32(&rs), 0);
    CHECK_EQ(call_h(u, 3, dev[0], &rs), 0);

    g_style[0] = 0;                              // the Pro Controller goes away: its device is gone, its state reset
    CHECK_EQ(call_h(u, 3, dev[0], &rs), R_NFP_NO_DEVICE);
    CHECK_EQ(call_h(u, 20, dev[0], &rs), 0);
    CHECK_EQ(out32(&rs), 5);                     // Unavailable
    g_style[0] = 1;
    CHECK_EQ(call_h(u, 20, dev[0], &rs), 0);
    CHECK_EQ(out32(&rs), 0);

    CHECK_EQ(st_call(u, 1, &none, &rs), 0);      // FinalizeNfp
    CHECK_EQ(st_call(u, 19, &none, &rs), 0);
    CHECK_EQ(out32(&rs), 0);
    CHECK_EQ(st_call(u, 300, &init, &rs), 0);    // InitializeWithExtendedApplicationArea is the same
    CHECK_EQ(st_call(u, 19, &none, &rs), 0);
    CHECK_EQ(out32(&rs), 1);

    ipc_object_unref(u);
    ipc_object_unref(mgr);
    nfp_set_npad_source(NULL);
}

// A request with the handle and up to two u32 after it, and an A buffer
static uint32_t call_args(IpcObject *u, uint32_t cmd, uint64_t dev, uint32_t a, uint32_t b, const void *buf, uint32_t n,
                          IpcResponse *rs) {
    uint8_t in[16];
    memcpy(in, &dev, 8), memcpy(in + 8, &a, 4), memcpy(in + 12, &b, 4);
    IpcRequest rq = {.in = in, .in_size = 16};
    if (buf) rq.a[0] = (IpcBuf){(uint64_t)(uintptr_t)buf, n}, rq.na = 1;
    return st_call(u, cmd, &rq, rs);
}

static uint32_t call_out(IpcObject *u, uint32_t cmd, uint64_t dev, void *out, uint32_t cap, IpcResponse *rs) {
    static uint64_t guest;   // guest memory: the service writes only there
    if (!guest) guest = st_alloc(0x1000);
    IpcRequest rq = {.in = (const uint8_t *)&dev, .in_size = 8};
    rq.c[0] = (IpcBuf){guest, cap}, rq.nc = 1;
    memset((void *)(uintptr_t)guest, 0, cap);
    uint32_t r = st_call(u, cmd, &rq, rs);
    memcpy(out, (void *)(uintptr_t)guest, cap);
    return r;
}

static uint32_t event_of(IpcObject *u, uint32_t cmd, uint64_t dev) {
    IpcResponse rs;
    return call_h(u, cmd, dev, &rs) == 0 && rs.ncopy == 1 ? rs.copy[0] : 0;
}

// 1 when the event is signalled; it is reset again
static int fired(Cpu *c, uint32_t h) {
    int on = signalled(c, h);
    st_svc(c, 0x17, 1, (uint64_t)h);
    return on;
}

static void t_nfp_tag(Cpu *c) {
    char dir[1000], why[200];
    CHECK(st_folder("nfp-tag", dir, sizeof dir));
    CHECK(plat_mkdir_p(dir));
    cfg_set("save-dir", dir, "self-test");
    cfg_set("amiibo-dir", dir, "self-test");
    cfg_set("amiibo", "", "self-test");
    nfp_set_npad_source(style_of);
    memset(g_style, 0, sizeof g_style);
    g_style[0] = 1;   // one Pro Controller at No1
    uint8_t d[540];
    st_amiibo_dump(d, sizeof d, 0x77, 0x0102, 3, 1, 0x0456, 8);
    char path[1100];
    snprintf(path, sizeof path, "%s/fig.bin", dir);
    CHECK(plat_file_write(path, d, sizeof d));

    IpcObject *mgr = nfp_user_new();
    IpcRequest none = {0};
    IpcResponse rs;
    CHECK_EQ(st_call(mgr, 0, &none, &rs), 0);
    IpcObject *u = rs.objects[0];
    uint64_t zero[2] = {0, 0};
    IpcRequest init = {.in = (const uint8_t *)zero, .in_size = 16, .send_pid = 1};
    CHECK_EQ(st_call(u, 0, &init, &rs), 0);
    uint64_t g = st_alloc(0x1000);
    IpcRequest list = {.c = {{g, 80}}, .nc = 1};
    CHECK_EQ(st_call(u, 2, &list, &rs), 0);
    uint64_t dev;
    memcpy(&dev, (void *)(uintptr_t)g, 8);
    uint32_t act = event_of(u, 17, dev), deact = event_of(u, 18, dev);
    CHECK(act && deact);

    CHECK_EQ(call_h(u, 3, dev, &rs), 0);   // searching, nothing held
    CHECK_EQ(call_h(u, 20, dev, &rs), 0);
    CHECK_EQ(out32(&rs), 1);
    CHECK(!fired(c, act));
    CHECK(nfc_present("fig.bin", why, sizeof why));   // the amiibo is put on the reader: found
    CHECK(fired(c, act));
    CHECK(!fired(c, deact));
    CHECK_EQ(call_h(u, 20, dev, &rs), 0);
    CHECK_EQ(out32(&rs), 2);
    uint8_t out[0x100];
    CHECK_EQ(call_out(u, 13, dev, out, 0x58, &rs), 0);   // GetTagInfo: before the mount, too
    CHECK(!memcmp(out, "\x04\xa1\xb2\xc3\xd4\xe5\x77", 7) && out[0xa] == 7);
    CHECK_EQ(call_out(u, 16, dev, out, 0x40, &rs), R_NFP_BAD_STATE);   // not mounted
    CHECK_EQ(call_args(u, 5, dev, 1, 3, NULL, 0, &rs), R_NFP_BAD_ARG);   // ModelType 1 does not exist
    CHECK_EQ(call_args(u, 5, dev, 0, 0, NULL, 0, &rs), R_NFP_BAD_ARG);   // no mount target
    CHECK_EQ(call_args(u, 5, dev, 0, 1, NULL, 0, &rs), 0);   // Mount: amiibo, Rom only
    CHECK_EQ(call_h(u, 20, dev, &rs), 0);
    CHECK_EQ(out32(&rs), 4);
    CHECK_EQ(call_args(u, 5, dev, 0, 1, NULL, 0, &rs), R_NFP_BAD_STATE);   // already mounted
    CHECK_EQ(call_out(u, 16, dev, out, 0x40, &rs), 0);   // GetModelInfo
    CHECK(out[0] == 0x01 && out[1] == 0x02 && out[2] == 3 && out[3] == 8 && out[4] == 0x56 && out[5] == 0x04 && out[6] == 1);
    CHECK_EQ(call_out(u, 15, dev, out, 0x40, &rs), 0);   // GetCommonInfo: never written
    CHECK(out[4] == 0 && out[5] == 0 && out[8] == 0xd8);
    CHECK_EQ(call_out(u, 14, dev, out, 0x100, &rs), R_NFP_NOT_REGISTERED);
    CHECK_EQ(call_args(u, 7, dev, 0x1234, 0, NULL, 0, &rs), R_NFP_BAD_STATE);   // the area needs the Ram mount
    CHECK_EQ(call_h(u, 6, dev, &rs), 0);   // Unmount: found again
    CHECK_EQ(call_h(u, 20, dev, &rs), 0);
    CHECK_EQ(out32(&rs), 2);

    CHECK_EQ(call_args(u, 5, dev, 0, 3, NULL, 0, &rs), 0);   // Rom and Ram
    CHECK_EQ(call_args(u, 7, dev, 0x1234, 0, NULL, 0, &rs), R_NFP_NO_AREA);
    uint8_t area[0xd8], big[0xd9];
    memset(area, 0x31, sizeof area), memset(big, 0, sizeof big);
    CHECK_EQ(call_args(u, 12, dev, 0x1234, 0, big, sizeof big, &rs), R_NFP_AREA_BIG);
    CHECK_EQ(call_args(u, 12, dev, 0x1234, 0, area, 0x20, &rs), 0);   // CreateApplicationArea
    CHECK_EQ(call_args(u, 12, dev, 0x1234, 0, area, 0x20, &rs), R_NFP_AREA_EXISTS);
    CHECK_EQ(call_out(u, 15, dev, out, 0x40, &rs), 0);
    CHECK_EQ(out[4], 1);   // created: written once
    CHECK_EQ(call_args(u, 7, dev, 0x9999, 0, NULL, 0, &rs), R_NFP_ID_MISMATCH);
    CHECK_EQ(call_args(u, 7, dev, 0x1234, 0, NULL, 0, &rs), 0);
    CHECK_EQ(call_out(u, 8, dev, out, 0xd8, &rs), 0);   // GetApplicationArea
    CHECK_EQ(out32(&rs), 0xd8);
    CHECK(out[0] == 0x31 && out[0x1f] == 0x31 && out[0x20] == 0);
    memset(area, 0x42, 8);
    CHECK_EQ(call_args(u, 9, dev, 0, 0, area, 8, &rs), 0);   // SetApplicationArea in memory
    CHECK_EQ(call_h(u, 6, dev, &rs), 0);   // Unmount without Flush: dropped
    CHECK_EQ(call_args(u, 5, dev, 0, 3, NULL, 0, &rs), 0);
    CHECK_EQ(call_args(u, 7, dev, 0x1234, 0, NULL, 0, &rs), 0);
    CHECK_EQ(call_out(u, 8, dev, out, 0xd8, &rs), 0);
    CHECK_EQ(out[0], 0x31);
    CHECK_EQ(call_args(u, 9, dev, 0, 0, area, 8, &rs), 0);
    CHECK_EQ(call_h(u, 10, dev, &rs), 0);   // Flush: kept, counted
    CHECK_EQ(call_out(u, 15, dev, out, 0x40, &rs), 0);
    CHECK_EQ(out[4], 2);

    CHECK(nfc_register_held("Ana"));   // registered through the tag source's call: a new mount shows it
    CHECK_EQ(call_h(u, 6, dev, &rs), 0);
    CHECK_EQ(call_args(u, 5, dev, 0, 1, NULL, 0, &rs), 0);
    CHECK_EQ(call_out(u, 14, dev, out, 0x100, &rs), 0);
    CHECK(!strcmp((const char *)out + 0x5c, "Ana"));
    CHECK_EQ(out[0x10], 'A');

    nfc_remove();   // taken off while mounted: removed, the deactivate event fires
    CHECK(fired(c, deact));
    CHECK_EQ(call_h(u, 20, dev, &rs), 0);
    CHECK_EQ(out32(&rs), 3);
    CHECK_EQ(call_out(u, 16, dev, out, 0x40, &rs), R_NFP_BAD_STATE);
    CHECK_EQ(call_h(u, 10, dev, &rs), R_NFP_BAD_STATE);
    CHECK_EQ(call_h(u, 3, dev, &rs), 0);   // searching again
    CHECK_EQ(call_h(u, 20, dev, &rs), 0);
    CHECK_EQ(out32(&rs), 1);
    CHECK(nfc_present("fig.bin", why, sizeof why));   // back: found, and what was kept is still there
    CHECK(fired(c, act));
    CHECK_EQ(call_args(u, 5, dev, 0, 3, NULL, 0, &rs), 0);
    CHECK_EQ(call_args(u, 7, dev, 0x1234, 0, NULL, 0, &rs), 0);
    CHECK_EQ(call_out(u, 8, dev, out, 0xd8, &rs), 0);
    CHECK(out[0] == 0x42 && out[7] == 0x42 && out[8] == 0x31);

    CHECK_EQ(call_h(u, 4, dev, &rs), 0);   // StopDetection with the tag held
    CHECK_EQ(call_h(u, 20, dev, &rs), 0);
    CHECK_EQ(out32(&rs), 0);
    CHECK_EQ(call_h(u, 3, dev, &rs), 0);   // a tag already on the reader is found at once
    CHECK_EQ(call_h(u, 20, dev, &rs), 0);
    CHECK_EQ(out32(&rs), 2);
    nfc_remove();

    st_svc(c, 0x16, 1, (uint64_t)act), st_svc(c, 0x16, 1, (uint64_t)deact);
    ipc_object_unref(u);
    ipc_object_unref(mgr);
    nfp_set_npad_source(NULL);
}

const SelfTest st_nfp[] = {
    {"services-nfp-tag", NULL, t_nfp_tag},
    {"services-nfp", NULL, t_nfp},
    {NULL, NULL, NULL},
};
