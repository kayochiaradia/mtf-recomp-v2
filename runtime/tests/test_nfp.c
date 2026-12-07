// Self-test of nfp:user: the service through its manager and the IUser it hands out, as the SDK's nn::nfp client
// drives it, against NFC readers that never hold a tag. doc: docs/dev/reference/services.md#nfpuser
#include <string.h>

#include "base/result.h"
#include "kernel/kernel.h"
#include "selftest.h"
#include "services/services.h"

#define R_NFP_NO_DEVICE R_MODULE(115, 64)
#define R_NFP_BAD_STATE R_MODULE(115, 73)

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
    for (int i = 0; i < COUNT(NEED_TAG); i++) CHECK_EQ(call_h(u, NEED_TAG[i], dev[0], &rs), R_NFP_BAD_STATE);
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

const SelfTest st_nfp[] = {
    {"services-nfp", NULL, t_nfp},
    {NULL, NULL, NULL},
};
