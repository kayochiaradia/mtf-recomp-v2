// Self-tests of the controllers: the pad script, hid's shared memory as the SDK reads it, the hid service's commands,
// and friend:u. doc: docs/dev/reference/input.md#how-to-test-it
#include <stdio.h>
#include <string.h>

#include "base/result.h"
#include "input/hid_shmem.h"
#include "kernel/kernel.h"
#include "memory/mem.h"
#include "platform/platform.h"
#include "selftest.h"
#include "services/services.h"

static void t_pad_script(Cpu *c) {
    (void)c;
    char dir[1000], path[1100];
    CHECK(st_folder("input", dir, sizeof dir));
    CHECK(plat_mkdir_p(dir));
    snprintf(path, sizeof path, "%s/pad.txt", dir);
    FILE *f = fopen(path, "w");
    CHECK(f != NULL);
    if (!f) return;
    fputs("# a tap of A, then up with the left stick half up\n1.0 A\n1.5 -\n2 UP+LY=0.5\n", f);
    fclose(f);
    PadDevice *d = pad_script_new(path);
    PadState s;
    d->sample(d, 0, &s);
    CHECK_EQ(s.buttons, 0);
    d->sample(d, 1000000000ull, &s);
    CHECK_EQ(s.buttons, PAD_A);
    d->sample(d, 1499999999ull, &s);
    CHECK_EQ(s.buttons, PAD_A);
    d->sample(d, 1500000000ull, &s);
    CHECK_EQ(s.buttons, 0);
    d->sample(d, 9000000000ull, &s);
    CHECK_EQ(s.buttons, PAD_UP);
    CHECK_EQ(s.ly, PAD_STICK_MAX / 2);
    CHECK_EQ(d->style, 1);   // FullKey
}

static uint64_t rd64(uint64_t a) { return *(volatile uint64_t *)(uintptr_t)a; }
static uint32_t rd32(uint64_t a) { return *(volatile uint32_t *)(uintptr_t)a; }

// The newest entry of an npad lifo, read as nn::hid::detail::GetNpadStates does: even sequence, unchanged after.
static int newest(uint64_t lifo, uint64_t *sampling, uint64_t *buttons, uint32_t *attr, uint64_t *count) {
    for (int tries = 0; tries < 1000; tries++) {
        uint64_t tail = rd64(lifo + 0x10), at = lifo + 0x20 + tail * 0x30, seq = rd64(at);
        *count = rd64(lifo + 0x18);
        if (seq & 1) continue;
        *sampling = rd64(at + 8), *buttons = rd64(at + 0x10), *attr = rd32(at + 0x28);
        if (rd64(at) == seq) return 1;
    }
    return 0;
}

static void t_hid_shmem(Cpu *c) {
    uint32_t h;
    CHECK_EQ(kern_handle_add(hid_shmem(), &h), 0);
    uint64_t a = mem_region("stack").base + 0x800000;
    CHECK_EQ(st_svc(c, 0x13, 4, (uint64_t)h, a, (uint64_t)HID_SHMEM_SIZE, (uint64_t)MEM_PERM_R), 0);
    // the format: every lifo holds 17 entries, the input detector's 2
    CHECK_EQ(rd64(a + 0x8), 17);              // the first device lifo
    CHECK_EQ(rd64(a + 0x3ba08), 17);          // the last
    CHECK_EQ(rd64(a + 0x9a00 + 0x30), 17);    // npad 0, full key
    CHECK_EQ(rd64(a + 0x9a00 + 9 * 0x5000 + 0x4230), 17);
    CHECK_EQ(rd64(a + 0x5208), 2);
    CHECK_EQ(rd32(a + 0x9a00), 0);            // no controller yet
    hid_npad_attach(pad_script_new(NULL));
    KObject *ev = hid_npad_style_event(0);
    uint32_t eh;
    CHECK_EQ(kern_handle_add(ev, &eh), 0);
    kern_obj_unref(ev);
    hid_npad_set_styles(0x1f);
    uint32_t ids[] = {0, 1, 0x20};
    hid_npad_set_ids(ids, 3);
    CHECK_EQ(hid_npad_style(0), 0);           // not before ActivateNpad
    hid_npad_activate();
    CHECK_EQ(hid_npad_style(0), 1);
    uint64_t hs = st_alloc(0x1000);
    *(uint32_t *)(uintptr_t)hs = eh;
    CHECK_EQ(st_svc(c, 0x18, 4, (uint64_t)0, hs, (uint64_t)1, (uint64_t)0), 0);   // the style event was signalled
    CHECK_EQ(rd32(a + 0x9a00), 1);            // FullKey
    CHECK_EQ(rd32(a + 0x9a00 + 0x8), 0);      // its colour: Ok
    CHECK_EQ(rd32(a + 0x9a00 + 0x14), 2);     // Joy-Con colour: no controller
    CHECK_EQ(rd32(a + 0x9a00 + 0x4188), 1);   // device type FullKey
    CHECK_EQ(hid_npad_style(1), 0);
    plat_sleep_ns(30000000);                  // several 4 ms samples
    uint64_t s1, b1, n1, s2, b2, n2;
    uint32_t a1, a2;
    CHECK(newest(a + 0x9a00 + 0x28, &s1, &b1, &a1, &n1));
    CHECK(n1 >= 2);
    CHECK_EQ(a1, 1);                          // connected
    CHECK(newest(a + 0x9a00 + 0x378, &s2, &b2, &a2, &n2));   // handheld: sampled, not connected
    CHECK_EQ(a2, 0);
    uint64_t tail = rd64(a + 0x9a00 + 0x28 + 0x10), prev = (tail + 16) % 17;
    uint64_t sp = rd64(a + 0x9a00 + 0x28 + 0x20 + prev * 0x30 + 8), sn = rd64(a + 0x9a00 + 0x28 + 0x20 + tail * 0x30 + 8);
    CHECK(sn == sp + 1 || sn < sp + 1);       // consecutive (or a new sample landed between the reads)
    CHECK_EQ(st_svc(c, 0x14, 3, (uint64_t)h, a, (uint64_t)HID_SHMEM_SIZE), 0);
}

static IpcRequest in(const void *data, uint32_t n) { return (IpcRequest){.in = data, .in_size = n}; }

static void t_hid_service(Cpu *c) {
    IpcObject *hid = hid_new();
    IpcResponse rs;
    IpcRequest rq = {0};
    uint64_t aruid = 0x81;
    rq = in(&aruid, 8);
    CHECK_EQ(st_call(hid, 0, &rq, &rs), 0);   // CreateAppletResource
    CHECK_EQ(rs.nobjects, 1);
    IpcObject *ar = rs.objects[0];
    CHECK_EQ(st_call(ar, 0, &rq, &rs), 0);    // GetSharedMemoryHandle
    CHECK_EQ(rs.ncopy, 1);
    ipc_object_unref(ar);
    uint32_t vib[2] = {0x00000003u, 0};        // full key, npad No1, device 0
    rq = in(vib, 8);
    CHECK_EQ(st_call(hid, 200, &rq, &rs), 0);  // GetVibrationDeviceInfo
    CHECK_EQ(rs.out_size, 8);
    CHECK_EQ(((uint32_t *)(void *)rs.out)[0], 1);   // linear resonant actuator
    CHECK_EQ(((uint32_t *)(void *)rs.out)[1], 1);   // left
    vib[0] = 0x00010003u;
    CHECK_EQ(st_call(hid, 200, &rq, &rs), 0);
    CHECK_EQ(((uint32_t *)(void *)rs.out)[1], 2);   // right
    CHECK_EQ(st_call(hid, 211, &rq, &rs), 0);       // IsVibrationDeviceMounted: No1 has the Pro Controller
    CHECK_EQ(rs.out[0], 1);
    vib[0] = 0x00000109u;                            // style index 9: no such handle
    CHECK_EQ(st_call(hid, 200, &rq, &rs), R_INVALID_ARGUMENT);
    uint64_t mode[2] = {aruid, 2};
    rq = in(mode, 16);
    CHECK_EQ(st_call(hid, 128, &rq, &rs), 0);       // SetNpadHandheldActivationMode(None)
    rq = in(&aruid, 8);
    CHECK_EQ(st_call(hid, 129, &rq, &rs), 0);
    CHECK_EQ(rs.out[0], 2);
    mode[1] = 5;
    rq = in(mode, 16);
    CHECK_EQ(st_call(hid, 128, &rq, &rs), R_INVALID_ARGUMENT);
    uint32_t swap[4] = {2, 3, 0x81, 0};             // two npads with no controller: nothing moves
    rq = in(swap, 16);
    CHECK_EQ(st_call(hid, 130, &rq, &rs), 0);
    CHECK_EQ(st_call(hid, 125, &rq, &rs), 0);       // MergeSingleJoyAsDualJoy: the same
    uint32_t bad[4] = {0x11, 0, 0x81, 0};
    rq = in(bad, 16);
    CHECK_EQ(st_call(hid, 124, &rq, &rs), R_INVALID_ARGUMENT);   // npad id 0x11 is none
    uint32_t no1[4] = {0, 0, 0x81, 0};
    rq = in(no1, 16);
    for (uint32_t cmd = 122; cmd <= 124; cmd++) CHECK_EQ(st_call(hid, cmd, &rq, &rs), 0);   // assignment modes
    rq = in(&aruid, 8);
    static const uint32_t QUIET[] = {1, 11, 21, 31, 103, 109};       // activations: nothing to answer
    for (unsigned i = 0; i < sizeof QUIET / sizeof *QUIET; i++) CHECK_EQ(st_call(hid, QUIET[i], &rq, &rs), 0);
    CHECK_EQ(st_call(hid, 101, &rq, &rs), 0);       // GetSupportedNpadStyleSet: what input-hid-shmem set
    CHECK_EQ(rs.out_size, 4);
    CHECK_EQ(((uint32_t *)(void *)rs.out)[0], 0x1f);
    uint32_t styles[4] = {0x1f, 0, 0x81, 0};
    rq = in(styles, 16);
    CHECK_EQ(st_call(hid, 100, &rq, &rs), 0);
    uint32_t *ids = (uint32_t *)(uintptr_t)st_alloc(0x1000);
    ids[0] = 0, ids[1] = 0x20;
    rq = in(&aruid, 8);
    rq.x[0] = (IpcBuf){(uint64_t)(uintptr_t)ids, 8}, rq.x_index[0] = 0, rq.nx = 1;
    CHECK_EQ(st_call(hid, 102, &rq, &rs), 0);       // SetSupportedNpadIdType through its X buffer
    CHECK_EQ(hid_npad_style(0), 1);                 // No1 is still supported: still connected
    uint64_t hold[2] = {aruid, 0};
    rq = in(hold, 16);
    CHECK_EQ(st_call(hid, 120, &rq, &rs), 0);       // SetNpadJoyHoldType(Vertical)
    rq = in(&aruid, 8);
    CHECK_EQ(st_call(hid, 121, &rq, &rs), 0);
    CHECK_EQ(rs.out[0], 0);
    uint32_t sensor[4] = {0x00000003u, 0, 0x81, 0};
    rq = in(sensor, 16);
    for (uint32_t cmd = 66; cmd <= 67; cmd++) CHECK_EQ(st_call(hid, cmd, &rq, &rs), 0);
    CHECK_EQ(st_call(hid, 79, &rq, &rs), 0);
    sensor[0] = 0x00000002u;                        // style index 2: no six-axis sensor handle
    CHECK_EQ(st_call(hid, 66, &rq, &rs), R_INVALID_ARGUMENT);
    uint8_t values[0x20] = {0};
    rq = in(values, sizeof values);
    CHECK_EQ(st_call(hid, 201, &rq, &rs), 0);       // vibration values: taken, not played
    CHECK_EQ(st_call(hid, 206, &rq, &rs), 0);
    CHECK_EQ(st_call(hid, 214, &rq, &rs), 0);
    rq = in(&aruid, 8);
    CHECK_EQ(st_call(hid, 203, &rq, &rs), 0);       // CreateActiveVibrationDeviceList
    CHECK_EQ(rs.nobjects, 1);
    IpcObject *list = rs.objects[0];
    uint32_t vh = 0x00000003u;
    rq = in(&vh, 4);
    CHECK_EQ(st_call(list, 0, &rq, &rs), 0);        // ActivateVibrationDevice
    vh = 0x00000903u;                               // npad id 9: none
    CHECK_EQ(st_call(list, 0, &rq, &rs), R_INVALID_ARGUMENT);
    ipc_object_unref(list);
    uint32_t touch[4] = {1920, 1080, 0x81, 0};
    rq = in(touch, 16);
    CHECK_EQ(st_call(hid, 1004, &rq, &rs), 0);
    rq = in(touch, 4);
    CHECK_EQ(st_call(hid, 1004, &rq, &rs), R_INVALID_SIZE);
    // the controller leaves npad No1: the npad shows no style and its style event is signalled
    uint32_t id0[2] = {0, 0};
    rq = in(id0, 8);
    CHECK_EQ(st_call(hid, 106, &rq, &rs), 0);       // AcquireNpadStyleSetUpdateEventHandle
    CHECK_EQ(rs.ncopy, 1);
    uint32_t eh = rs.copy[0];
    uint64_t hs = st_alloc(0x1000);
    *(uint32_t *)(uintptr_t)hs = eh;
    CHECK_EQ(st_svc(c, 0x17, 1, (uint64_t)eh), 0);  // ResetSignal: clear what the connection left
    uint64_t disc[2] = {0, aruid};
    rq = in(disc, 16);
    CHECK_EQ(st_call(hid, 107, &rq, &rs), 0);       // DisconnectNpad(No1)
    CHECK_EQ(hid_npad_style(0), 0);
    CHECK_EQ(st_svc(c, 0x18, 4, (uint64_t)0, hs, (uint64_t)1, (uint64_t)0), 0);   // signalled
    ipc_object_unref(hid);
    IpcObject *fr = friend_u_new();
    rq = (IpcRequest){0};
    CHECK_EQ(st_call(fr, 0, &rq, &rs), 0);          // CreateFriendService
    CHECK_EQ(rs.nobjects, 1);
    ipc_object_unref(rs.objects[0]);
    ipc_object_unref(fr);
}

const SelfTest st_input[] = {
    {"input-pad-script", NULL, t_pad_script},
    {"input-hid-shmem", NULL, t_hid_shmem},
    {"input-hid-service", NULL, t_hid_service},
    {NULL, NULL, NULL},
};
