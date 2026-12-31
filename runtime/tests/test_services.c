// Self-tests of the services the boot reaches after the NRO: acc:u0 and its IProfile, the user account kept on the
// host, aoc:u, applet storages and the launch parameters appletOE pops, and the system language.
// doc: docs/dev/reference/services.md
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "base/log.h"
#include "base/result.h"
#include "kernel/kernel.h"
#include "platform/platform.h"
#include "selftest.h"
#include "memory/mem.h"
#include "override/overrides.h"
#include "input/npad.h"
#include "input/pad.h"
#include "input/pad_map.h"
#include "services/pl_buttons.h"
#include "services/pl_fonts.h"
#include "services/services.h"

static IpcRequest uid_request(const uint8_t uid[16]) { return (IpcRequest){.in = uid, .in_size = 16}; }

static void account_queries(IpcObject *acc, const uint8_t *uid) {
    IpcRequest rq = {0};
    IpcResponse rs;
    uint8_t zero[16] = {0}, other[16] = {7};
    CHECK_EQ(st_call(acc, 0, &rq, &rs), 0);   // GetUserCount
    CHECK_EQ(rs.out[0], 1);
    rq = uid_request(uid);
    CHECK_EQ(st_call(acc, 1, &rq, &rs), 0);   // GetUserExistence
    CHECK_EQ(rs.out[0], 1);
    rq = uid_request(zero);
    CHECK_EQ(st_call(acc, 1, &rq, &rs), 0);
    CHECK_EQ(rs.out[0], 0);
    uint64_t g = st_alloc(0x1000);
    memset((void *)(uintptr_t)g, 0xee, 0x80);
    IpcRequest list = {.c = {{g, 0x80}}, .nc = 1};
    CHECK_EQ(st_call(acc, 2, &list, &rs), 0);   // ListAllUsers: the user, then zero Uids
    CHECK(!memcmp((void *)(uintptr_t)g, uid, 16));
    CHECK(!memcmp((void *)(uintptr_t)(g + 16), zero, 16));
    CHECK(!memcmp((void *)(uintptr_t)(g + 0x70), zero, 16));
    CHECK_EQ(rs.c_written[0], 0x80);
    rq = uid_request(other);
    CHECK_EQ(st_call(acc, 5, &rq, &rs), 0x7c | 100 << 9);   // GetProfile of nobody: 124-100
    CHECK_EQ(st_call(acc, 101, &rq, &rs), 0x7c | 100 << 9);
    rq = (IpcRequest){0};
    CHECK_EQ(st_call(acc, 5, &rq, &rs), 0x7c | 20 << 9);    // no Uid: 124-20
    CHECK_EQ(st_call(acc, 150, &rq, &rs), 0);                 // IsUserAccountSwitchLocked: no
    CHECK_EQ(rs.out[0], 0);
    CHECK_EQ(st_call(acc, 160, &rq, &rs), R_INVALID_HANDLE);   // InitializeApplicationInfoV2 needs the process id
    rq.send_pid = 1;
    CHECK_EQ(st_call(acc, 160, &rq, &rs), 0);
}

static void t_account(Cpu *c) {
    (void)c;
    const AccountUser *u = account_user();
    uint8_t zero[16] = {0};
    CHECK(memcmp(u->uid, zero, 16) != 0);
    CHECK(!strcmp((const char *)u->profile + 0x18, "Player"));
    char path[1200];
    snprintf(path, sizeof path, "%s/account/profile.bin", cfg_str("save-dir"));
    uint64_t n = 0;
    uint8_t *f = plat_file_read(path, &n);   // kept on the host: the next run has the same user
    CHECK(f && n == ACCOUNT_PROFILE_SIZE && !memcmp(f, u->profile, ACCOUNT_PROFILE_SIZE));
    free(f);
    CHECK(account_is_user(u->uid));
    CHECK(!account_is_user(zero));
    IpcObject *acc = ipc_service_open("acc:u0");
    CHECK(acc != NULL);
    if (!acc) return;
    account_queries(acc, u->uid);
    IpcRequest rq = uid_request(u->uid);
    IpcResponse rs;
    CHECK_EQ(st_call(acc, 5, &rq, &rs), 0);   // GetProfile -> IProfile
    IpcObject *profile = rs.nobjects ? rs.objects[0] : NULL;
    if (profile) {
        CHECK_EQ(st_call(profile, 1, &rq, &rs), 0);   // GetBase: the ProfileBase
        CHECK_EQ(rs.out_size, ACCOUNT_PROFILE_SIZE);
        CHECK(!memcmp(rs.out, u->profile, ACCOUNT_PROFILE_SIZE));
        uint64_t g = st_alloc(0x1000);
        memset((void *)(uintptr_t)g, 0xee, 0x80);
        IpcRequest get = {.c = {{g, 0x80}}, .nc = 1};
        CHECK_EQ(st_call(profile, 0, &get, &rs), 0);   // Get: UserData (zero) and the ProfileBase
        CHECK_EQ(((uint8_t *)(uintptr_t)g)[0x7f], 0);
        CHECK(!memcmp(rs.out, u->profile, ACCOUNT_PROFILE_SIZE));
        // the profile image: GetImageSize, then LoadImage into the game's 128 KiB and into a short buffer
        uint64_t isize = 0;
        const uint8_t *img = account_image(&isize);
        CHECK(isize > 0x100 && img[0] == 0xff && img[1] == 0xd8);   // a JPEG (written to account/image.jpg)
        CHECK_EQ(st_call(profile, 10, &rq, &rs), 0);
        CHECK_EQ(*(uint32_t *)(void *)rs.out, isize);
        uint64_t big = st_alloc(0x20000);
        IpcRequest load = {.b = {{big, 0x20000}}, .nb = 1};
        CHECK_EQ(st_call(profile, 11, &load, &rs), 0);
        CHECK_EQ(*(uint32_t *)(void *)rs.out, isize);
        CHECK(!memcmp((void *)(uintptr_t)big, img, isize));
        memset((void *)(uintptr_t)big, 0xee, 0x40);
        load.b[0].size = 0x20;   // the size is the image's, the copy what the buffer holds
        CHECK_EQ(st_call(profile, 11, &load, &rs), 0);
        CHECK_EQ(*(uint32_t *)(void *)rs.out, isize);
        CHECK(!memcmp((void *)(uintptr_t)big, img, 0x20));
        CHECK_EQ(((uint8_t *)(uintptr_t)big)[0x20], 0xee);
        snprintf(path, sizeof path, "%s/account/image.jpg", cfg_str("save-dir"));
        f = plat_file_read(path, &n);
        CHECK(f && n == isize && !memcmp(f, img, isize));
        free(f);
        ipc_object_unref(profile);
    }
    CHECK_EQ(st_call(acc, 101, &rq, &rs), 0);   // GetBaasAccountManagerForApplication
    CHECK_EQ(rs.nobjects, 1);
    if (rs.nobjects) {
        IpcResponse status;
        CHECK_EQ(st_call(rs.objects[0], 0, &rq, &status), R_ACCOUNT(200));
        ipc_object_unref(rs.objects[0]);
    }
    ipc_object_unref(acc);
}

static void t_aoc(Cpu *c) {
    (void)c;
    IpcObject *aoc = ipc_service_open("aoc:u");
    CHECK(aoc != NULL);
    if (!aoc) return;
    uint64_t reserved = 0;
    IpcRequest rq = {.in = (const uint8_t *)&reserved, .in_size = 8};
    IpcResponse rs;
    CHECK_EQ(st_call(aoc, 50, &rq, &rs), R_INVALID_HANDLE);   // CheckAddOnContentMountStatus wants the process id
    rq.send_pid = 1;
    CHECK_EQ(st_call(aoc, 50, &rq, &rs), 0);
    ipc_object_unref(aoc);
}

// IStorage / IStorageAccessor: one accessor at a time, reads and writes inside the storage
static void t_applet_storage(Cpu *c) {
    (void)c;
    uint8_t data[0x20];
    for (int i = 0; i < 0x20; i++) data[i] = (uint8_t)i;
    IpcObject *st = am_storage_new(data, sizeof data);
    IpcRequest rq = {0};
    IpcResponse rs;
    CHECK_EQ(st_call(st, 0, &rq, &rs), 0);   // Open
    IpcObject *acc = rs.nobjects ? rs.objects[0] : NULL;
    CHECK_EQ(st_call(st, 0, &rq, &rs), 0x80 | 502 << 9);   // a second accessor: 128-502
    if (!acc) return;
    CHECK_EQ(st_call(acc, 0, &rq, &rs), 0);   // GetSize
    CHECK_EQ(rs.out[0], 0x20);
    uint64_t g = st_alloc(0x1000), off = 4;
    IpcRequest rd = {.in = (const uint8_t *)&off, .in_size = 8, .b = {{g, 8}}, .nb = 1};
    CHECK_EQ(st_call(acc, 11, &rd, &rs), 0);   // Read(offset, B buffer)
    CHECK(!memcmp((void *)(uintptr_t)g, data + 4, 8));
    off = 0x1c;
    CHECK_EQ(st_call(acc, 11, &rd, &rs), 0x80 | 503 << 9);   // past the end: 128-503
    off = 0;
    memcpy((void *)(uintptr_t)(g + 0x100), "abcd", 4);
    IpcRequest wr = {.in = (const uint8_t *)&off, .in_size = 8, .a = {{g + 0x100, 4}}, .na = 1};
    CHECK_EQ(st_call(acc, 10, &wr, &rs), 0);   // Write(offset, A buffer)
    CHECK_EQ(st_call(acc, 11, &rd, &rs), 0);
    CHECK(!memcmp((void *)(uintptr_t)g, "abcd\4\5\6\7", 8));
    ipc_object_unref(acc);
    CHECK_EQ(st_call(st, 0, &rq, &rs), 0);   // the accessor closed: another may open
    if (rs.nobjects) ipc_object_unref(rs.objects[0]);
    ipc_object_unref(st);
}

// ---- closing the window (window.md#closing): the application's exit lock, as app/main.c uses it. Not locked: nothing
// to ask. Locked: the wait times out; the close request queues message 4 for the application; its UnlockExit, from
// another thread, ends the wait.
static IpcObject *g_exit_sc;

static void unlock_later(void *arg) {
    (void)arg;
    plat_sleep_ns(100000000ull);
    IpcRequest rq = {0};
    IpcResponse rs;
    st_call(g_exit_sc, 2, &rq, &rs);   // UnlockExit: the application's answer to message 4
}

static void exit_lock(Cpu *c, IpcObject *proxy, IpcObject *sc) {
    (void)c;
    IpcRequest rq = {0};
    IpcResponse rs;
    CHECK_EQ(applet_exit_request(), 0);   // not locked: the run may end at once
    CHECK_EQ(applet_exit_wait(0), 1);
    CHECK_EQ(st_call(sc, 1, &rq, &rs), 0);   // LockExit
    uint64_t t0 = plat_now_ns();
    CHECK_EQ(applet_exit_wait(50000000ull), 0);   // locked: the wait gives up after 50 ms
    CHECK(plat_now_ns() - t0 >= 50000000ull);
    CHECK_EQ(applet_exit_request(), 1);
    CHECK_EQ(st_call(proxy, 0, &rq, &rs), 0);   // GetCommonStateGetter: ReceiveMessage gives 4 (ExitRequest)
    IpcObject *csg = rs.nobjects ? rs.objects[0] : NULL;
    if (csg) {
        CHECK_EQ(st_call(csg, 1, &rq, &rs), 0);
        uint32_t m = 0;
        memcpy(&m, rs.out, 4);
        CHECK_EQ(m, 4);
        CHECK_EQ(st_call(csg, 1, &rq, &rs), R_AM(3));   // nothing else
        ipc_object_unref(csg);
    }
    g_exit_sc = sc;
    PlatThread *t = plat_thread_start(unlock_later, NULL, 0, "unlock-later");
    CHECK(t != NULL);
    t0 = plat_now_ns();
    CHECK_EQ(applet_exit_wait(3000000000ull), 1);   // released after about 100 ms, not at the 3 s cap
    uint64_t took = plat_now_ns() - t0;
    CHECK(took >= 50000000ull && took < 2000000000ull);
    if (t) plat_thread_join(t);
    CHECK_EQ(applet_exit_request(), 0);   // unlocked again
}

// The proxy's other interfaces the boot reaches after the NRO: the operation and performance modes, their change
// notifications, and the graphics scale (docked: scale 0, the whole GPU)
static void application_modes(Cpu *c, IpcObject *proxy, IpcObject *af) {
    IpcRequest rq = {0};
    IpcResponse rs;
    CHECK_EQ(st_call(af, 23, &rq, &rs), 0);   // GetDisplayVersion: 0x10 bytes (empty: no game in this build)
    CHECK_EQ(rs.out_size, 0x10);
    CHECK_EQ(st_call(af, 210, &rq, &rs), 0);   // the operation-mode change event, as a copy handle
    CHECK_EQ(rs.ncopy, 1);
    CHECK_EQ(st_call(proxy, 0, &rq, &rs), 0);   // GetCommonStateGetter
    IpcObject *csg = rs.nobjects ? rs.objects[0] : NULL;
    if (csg) {
        int docked = strcmp(cfg_str("console-mode"), "handheld") != 0;
        CHECK_EQ(st_call(csg, 5, &rq, &rs), 0);   // GetOperationMode: 1, docked
        CHECK_EQ(rs.out_size, 1);
        CHECK_EQ(rs.out[0], docked);
        CHECK_EQ(st_call(csg, 6, &rq, &rs), 0);   // GetPerformanceMode: 1, boost (docked)
        CHECK_EQ(rs.out[0], docked);
        CHECK_EQ(st_call(csg, 60, &rq, &rs), 0);   // GetDefaultDisplayResolution: 1920x1080 docked
        int32_t wh[2] = {0, 0};
        CHECK_EQ(rs.out_size, 8);
        memcpy(wh, rs.out, 8);
        CHECK(wh[0] == (docked ? 1920 : 1280) && wh[1] == (docked ? 1080 : 720));
        CHECK_EQ(st_call(csg, 61, &rq, &rs), 0);   // its change event: a copy handle, never signalled
        CHECK_EQ(rs.ncopy, 1);
        if (rs.ncopy) {
            uint64_t idx = st_alloc(16);
            *(uint32_t *)(uintptr_t)idx = rs.copy[0];
            CHECK_EQ(st_svc(c, 0x18, 4, idx, idx, 1, 0), R_TIMED_OUT);   // WaitSynchronization, no wait
            st_svc(c, 0x16, 1, rs.copy[0]);
        }
        ipc_object_unref(csg);
    }
    uint8_t on = 1;
    IpcRequest flag = {.in = &on, .in_size = 1};
    CHECK_EQ(st_call(proxy, 1, &rq, &rs), 0);   // GetSelfController
    IpcObject *sc = rs.nobjects ? rs.objects[0] : NULL;
    if (sc) {
        CHECK_EQ(st_call(sc, 11, &flag, &rs), 0);
        CHECK_EQ(st_call(sc, 12, &flag, &rs), 0);
        exit_lock(c, proxy, sc);   // LockExit, the close request (message 4), UnlockExit
        ipc_object_unref(sc);
    }
    CHECK_EQ(st_call(proxy, 60, &rq, &rs), 0);   // GetGraphicsScalingParametersFunctions
    IpcObject *gs = rs.nobjects ? rs.objects[0] : NULL;
    if (gs) {
        CHECK_EQ(st_call(gs, 1050, &flag, &rs), 0);
        CHECK_EQ(st_call(gs, 10, &rq, &rs), 0);
        uint32_t p[3] = {1, 1, 1};
        CHECK_EQ(rs.out_size, 12);
        memcpy(p, rs.out, 12);
        CHECK_EQ(p[0], 10);   // nn::oe::GetCurrentGraphicsScale maps 10 to scale 0
        CHECK_EQ(p[1] | p[2], 0);
        ipc_object_unref(gs);
    }
}

// A handle's readiness with no wait: 0 signalled, R_TIMED_OUT not; the handle is closed.
static uint32_t poll_handle(Cpu *c, uint32_t h) {
    uint64_t idx = st_alloc(16);
    *(uint32_t *)(uintptr_t)idx = h;
    uint32_t r = (uint32_t)st_svc(c, 0x18, 4, idx, idx, 1, 0);   // WaitSynchronization, timeout 0
    st_svc(c, 0x16, 1, h);
    return r;
}

// A command whose answer is one copy handle to an event that is not signalled.
static void quiet_event(Cpu *c, IpcObject *o, uint32_t cmd) {
    IpcRequest rq = {0};
    IpcResponse rs;
    CHECK_EQ(st_call(o, cmd, &rq, &rs), 0);
    CHECK_EQ(rs.ncopy, 1);
    if (rs.ncopy) CHECK_EQ(poll_handle(c, rs.copy[0]), R_TIMED_OUT);
}

// The rest of what the boot asks of appletOE (phase 3 and 4 commands): the message queue an application launched
// in focus finds, the focus, the window controller, the settings it stores, and the interfaces with no command yet.
static void application_state(Cpu *c, IpcObject *proxy, IpcObject *af) {
    IpcRequest rq = {0};
    IpcResponse rs;
    CHECK_EQ(st_call(proxy, 0, &rq, &rs), 0);
    IpcObject *csg = rs.nobjects ? rs.objects[0] : NULL;
    if (csg) {
        CHECK_EQ(st_call(csg, 0, &rq, &rs), 0);   // GetEventHandle: signalled while a message waits
        uint32_t ev = rs.ncopy ? rs.copy[0] : 0;
        CHECK_EQ(rs.ncopy, 1);
        if (ev) {
            uint64_t idx = st_alloc(16);
            *(uint32_t *)(uintptr_t)idx = ev;
            CHECK_EQ(st_svc(c, 0x18, 4, idx, idx, 1, 0), 0);
        }
        uint32_t m[2] = {0, 0};
        CHECK_EQ(st_call(csg, 1, &rq, &rs), 0);   // ReceiveMessage: 15 FocusStateChanged, then 1 ChangeIntoForeground
        memcpy(&m[0], rs.out, 4);
        CHECK_EQ(st_call(csg, 1, &rq, &rs), 0);
        memcpy(&m[1], rs.out, 4);
        CHECK(m[0] == 15 && m[1] == 1);
        CHECK_EQ(st_call(csg, 1, &rq, &rs), R_AM(3));   // then none (128-3); the event is cleared
        if (ev) CHECK_EQ(poll_handle(c, ev), R_TIMED_OUT);
        CHECK_EQ(st_call(csg, 9, &rq, &rs), 0);   // GetCurrentFocusState: 1, in focus
        CHECK(rs.out_size == 1 && rs.out[0] == 1);
        uint32_t mode = 1;
        IpcRequest word = {.in = (const uint8_t *)&mode, .in_size = 4};
        CHECK_EQ(st_call(csg, 66, &word, &rs), 0);   // SetCpuBoostMode: kept
        CHECK_EQ(st_call(csg, 66, &rq, &rs), R_INVALID_SIZE);
        CHECK_EQ(st_call(csg, 900, &rq, &rs), 0);
        ipc_object_unref(csg);
    }
    uint8_t on = 1;
    IpcRequest flag = {.in = &on, .in_size = 1};
    CHECK_EQ(st_call(proxy, 1, &rq, &rs), 0);
    IpcObject *sc = rs.nobjects ? rs.objects[0] : NULL;
    if (sc) {
        uint8_t focus[3] = {0, 0, 1};
        IpcRequest three = {.in = focus, .in_size = 3};
        CHECK_EQ(st_call(sc, 13, &three, &rs), 0);   // SetFocusHandlingMode: three bools
        CHECK_EQ(st_call(sc, 13, &rq, &rs), R_INVALID_SIZE);
        CHECK_EQ(st_call(sc, 16, &flag, &rs), 0);
        CHECK_EQ(st_call(sc, 2400, &flag, &rs), 0);
        uint32_t none = 0;
        IpcRequest idle = {.in = (const uint8_t *)&none, .in_size = 4};
        CHECK_EQ(st_call(sc, 62, &idle, &rs), 0);   // SetIdleTimeDetectionExtension: kept, no output
        CHECK_EQ(rs.out_size, 0);
        CHECK_EQ(st_call(sc, 62, &rq, &rs), R_INVALID_SIZE);
        quiet_event(c, sc, 91);   // GetAccumulatedSuspendedTickChangedEvent: never suspended here
        for (int k = 0; k < 2; k++) {   // GetLibraryAppletLaunchableEvent: signalled, not cleared by a wait
            CHECK_EQ(st_call(sc, 9, &rq, &rs), 0);
            CHECK_EQ(rs.ncopy, 1);
            if (rs.ncopy) CHECK_EQ(poll_handle(c, rs.copy[0]), 0);
        }
        ipc_object_unref(sc);
    }
    CHECK_EQ(st_call(proxy, 2, &rq, &rs), 0);
    IpcObject *wc = rs.nobjects ? rs.objects[0] : NULL;
    if (wc) {
        CHECK_EQ(st_call(wc, 1, &rq, &rs), 0);   // GetAppletResourceUserId: the process id
        uint64_t aruid = 0;
        CHECK_EQ(rs.out_size, 8);
        memcpy(&aruid, rs.out, 8);
        CHECK_EQ(aruid, kern_process_id());
        CHECK_EQ(st_call(wc, 10, &rq, &rs), 0);   // AcquireForegroundRights
        ipc_object_unref(wc);
    }
    // audio, display, perf, debug: no command yet; the applet creator's are test_applet.c's
    static const uint32_t no_commands_yet[] = {3, 4, 11, 40, 1000};
    for (unsigned i = 0; i < sizeof no_commands_yet / sizeof *no_commands_yet; i++) {
        CHECK_EQ(st_call(proxy, no_commands_yet[i], &rq, &rs), 0);
        CHECK_EQ(rs.nobjects, 1);
        if (rs.nobjects) ipc_object_unref(rs.objects[0]);
    }
    quiet_event(c, af, 130);   // GetGpuErrorDetectedSystemEvent
    CHECK_EQ(st_call(af, 320, &rq, &rs), 0);   // screenshots and recording initially enabled: both
    CHECK(rs.out_size == 2 && rs.out[0] == 1 && rs.out[1] == 1);
    CHECK_EQ(st_call(af, 321, &rq, &rs), 0);   // screen sharing enabled
    CHECK(rs.out_size == 1 && rs.out[0] == 1);
}

// appletOE -> IApplicationProxy -> IApplicationFunctions: PopLaunchParameter, GetDesiredLanguage,
// SetTerminateResult
static void t_launch_parameter(Cpu *c) {
    (void)c;
    IpcObject *oe = ipc_service_open("appletOE");
    IpcRequest rq = {0};
    IpcResponse rs;
    CHECK_EQ(st_call(oe, 0, &rq, &rs), R_INVALID_HANDLE);   // OpenApplicationProxy wants the process's handle
    rq.ncopy = 1;
    rq.copy[0] = 0xffff8001;
    CHECK_EQ(st_call(oe, 0, &rq, &rs), 0);
    IpcObject *proxy = rs.nobjects ? rs.objects[0] : NULL;
    ipc_object_unref(oe);
    if (!proxy) return;
    CHECK_EQ(st_call(proxy, 20, &rq, &rs), 0);
    IpcObject *af = rs.nobjects ? rs.objects[0] : NULL;
    if (!af) return;
    application_state(c, proxy, af);
    application_modes(c, proxy, af);
    ipc_object_unref(proxy);
    uint32_t kind = 1;
    IpcRequest pop = {.in = (const uint8_t *)&kind, .in_size = 4};
    CHECK_EQ(st_call(af, 1, &pop, &rs), 0x80 | 2 << 9);   // UserChannel: nothing pushed (128-2)
    kind = 2;
    CHECK_EQ(st_call(af, 1, &pop, &rs), 0);   // PreselectedUser: the console's user
    IpcObject *st = rs.nobjects ? rs.objects[0] : NULL;
    CHECK_EQ(st_call(af, 1, &pop, &rs), 0x80 | 2 << 9);   // popped once
    if (st) {
        CHECK_EQ(st_call(st, 0, &rq, &rs), 0);
        IpcObject *acc = rs.nobjects ? rs.objects[0] : NULL;
        uint64_t g = st_alloc(0x1000), off = 0;
        IpcRequest rd = {.in = (const uint8_t *)&off, .in_size = 8, .b = {{g, 0x88}}, .nb = 1};
        if (acc) {
            CHECK_EQ(st_call(acc, 0, &rq, &rs), 0);
            CHECK_EQ(rs.out[0], 0x88);
            CHECK_EQ(st_call(acc, 11, &rd, &rs), 0);
            const uint8_t *p = (const uint8_t *)(uintptr_t)g;
            CHECK_EQ(p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24, 0xC79497CAu);
            CHECK_EQ(p[4], 1);
            CHECK(!memcmp(p + 8, account_user()->uid, 16));
            ipc_object_unref(acc);
        }
        ipc_object_unref(st);
    }
    CHECK_EQ(st_call(af, 21, &rq, &rs), 0);   // GetDesiredLanguage: the system language (fr-CA, set by the runner)
    CHECK(!memcmp(rs.out, "fr-CA\0\0\0", 8));
    uint32_t result = 0x11a0b;   // SetTerminateResult (the abort observer's): taken, no output
    IpcRequest tr = {.in = (const uint8_t *)&result, .in_size = 4};
    CHECK_EQ(st_call(af, 22, &tr, &rs), 0);
    CHECK_EQ(rs.out_size, 0);
    // 50 GetPseudoDeviceId: 16 bytes, the same on every call, a version 4 UUID, not all zero
    CHECK_EQ(st_call(af, 50, &rq, &rs), 0);
    CHECK_EQ(rs.out_size, 16);
    uint8_t pseudo[16];
    memcpy(pseudo, rs.out, 16);
    static const uint8_t zero16[16] = {0};
    CHECK(memcmp(pseudo, zero16, 16) != 0);
    CHECK_EQ(pseudo[6] >> 4, 4);
    CHECK_EQ(pseudo[8] >> 6, 2);
    CHECK_EQ(st_call(af, 50, &rq, &rs), 0);
    CHECK(!memcmp(pseudo, rs.out, 16));
    // 190 SendServerMaintenanceOverlayNotification(PosixTime, PosixTime): accepted, no output; the second may be 0
    int64_t window[2] = {1700000000, 1700003600};
    IpcRequest mn = {.in = (const uint8_t *)window, .in_size = 16};
    CHECK_EQ(st_call(af, 190, &mn, &rs), 0);
    CHECK_EQ(rs.out_size, 0);
    window[1] = 0;
    CHECK_EQ(st_call(af, 190, &mn, &rs), 0);
    mn.in_size = 8;
    CHECK_EQ(st_call(af, 190, &mn, &rs), R_INVALID_SIZE);   // two times are asked
    // set 0 GetLanguageCode: the system language, which the game has here, so the value GetDesiredLanguage gave
    CHECK_EQ(st_call(af, 21, &rq, &rs), 0);
    uint8_t lang[8];
    memcpy(lang, rs.out, 8);
    IpcObject *set = ipc_service_open("set");
    CHECK(set != NULL);
    if (set) {
        CHECK_EQ(st_call(set, 0, &rq, &rs), 0);
        CHECK_EQ(rs.out_size, 8);
        CHECK(!memcmp(rs.out, lang, 8));
        ipc_object_unref(set);
    }
    ipc_object_unref(af);
}

// The boot's first requests to lm, appletOE (OpenApplicationProxy2) and time:u (GetTimeZoneService).
// Days since 1970-01-01 of a proleptic Gregorian date (the civil-from-days inverse), to read a calendar time back
// as seconds without the C library's zone.
static int64_t days_from_civil(int64_t y, int m, int d) {
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    int64_t yoe = y - era * 400, doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    return era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
}

// ITimeZoneService 101 ToCalendarTimeWithMyRule in the computer's zone: the calendar time read as UTC is the posix
// time plus the zone's offset, whatever zone this computer is in; the layout is 8 + 0x18 bytes.
static void time_zone_checks(IpcObject *tz) {
    IpcResponse location;
    CHECK_EQ(st_call(tz, 0, &(IpcRequest){0}, &location), 0);
    CHECK_EQ(location.out_size, 36);
    CHECK(location.out[0] && !location.out[35]);
    static const int64_t times[] = {1796634976, 1700000000, 1751328000};   // Dec 2026, Nov 2023, July 2025
    for (int i = 0; i < 3; i++) {
        IpcRequest rq = {.in = (const uint8_t *)&times[i], .in_size = 8};
        IpcResponse rs;
        CHECK_EQ(st_call(tz, 101, &rq, &rs), 0);
        CHECK_EQ(rs.out_size, 0x20);
        const uint8_t *o = (const uint8_t *)rs.out;
        int16_t year;
        int32_t offset;
        uint32_t wday, yday, dst;
        memcpy(&year, o, 2);
        memcpy(&wday, o + 8, 4);
        memcpy(&yday, o + 12, 4);
        memcpy(&dst, o + 0x18, 4);
        memcpy(&offset, o + 0x1c, 4);
        int64_t days = days_from_civil(year, o[2], o[3]);
        int64_t as_utc = days * 86400 + o[4] * 3600 + o[5] * 60 + o[6];
        CHECK_EQ(as_utc - times[i], offset);
        CHECK_EQ(wday, (uint32_t)((days % 7 + 11) % 7));   // 1970-01-01 was a Thursday
        CHECK_EQ(yday, (uint32_t)(days - days_from_civil(year, 1, 1)));
        CHECK(dst <= 1);
        CHECK(o[0x10] != 0);   // a zone abbreviation
        PlatLocalTime lt;
        CHECK(plat_local_time(times[i], &lt));
        CHECK_EQ(lt.utc_offset, offset);
    }
    int64_t t = 1796634976;
    IpcRequest rq = {.in = (const uint8_t *)&t, .in_size = 8};
    IpcResponse rs;
    CHECK_EQ(st_call(tz, 101, &rq, &rs), 0);
    int16_t year;
    memcpy(&year, rs.out, 2);
    CHECK_EQ(year, 2026);   // December 2026 in every zone
    CHECK_EQ(rs.out[2], 12);
}

static void t_boot_services(Cpu *c) {
    (void)c;
    IpcRequest rq = {0};
    IpcResponse rs;
    IpcObject *lm = ipc_service_open("lm");
    CHECK_EQ(st_call(lm, 0, &rq, &rs), 0);   // OpenLogger
    CHECK_EQ(rs.nobjects, 1);
    if (rs.nobjects) {
        CHECK_EQ(st_call(rs.objects[0], 1, &rq, &rs), 0);   // SetDestination: kept as the console's default
        ipc_object_unref(rs.objects[0]);
    }
    ipc_object_unref(lm);
    IpcObject *oe = ipc_service_open("appletOE");
    CHECK_EQ(st_call(oe, 10, &rq, &rs), R_INVALID_HANDLE);   // OpenApplicationProxy2 wants the process's handle too
    IpcRequest self = {.ncopy = 1, .copy = {0xffff8001}};
    CHECK_EQ(st_call(oe, 10, &self, &rs), 0);
    CHECK_EQ(rs.nobjects, 1);
    if (rs.nobjects) ipc_object_unref(rs.objects[0]);
    ipc_object_unref(oe);
    IpcObject *time = ipc_service_open("time:u");
    CHECK_EQ(st_call(time, 3, &rq, &rs), 0);   // GetTimeZoneService
    CHECK_EQ(rs.nobjects, 1);
    if (rs.nobjects) {
        time_zone_checks(rs.objects[0]);
        ipc_object_unref(rs.objects[0]);
    }
    ipc_object_unref(time);
}

static void t_settings_language(Cpu *c) {
    (void)c;
    static const struct {
        const char *tag;
        const char *code;
    } MAP[] = {
        {"en-US", "en-US"}, {"en-CA", "en-US"}, {"en-AU", "en-GB"}, {"en", "en-GB"},       {"fr-FR", "fr"},
        {"fr-CA", "fr-CA"}, {"es-ES", "es"},    {"es", "es"},       {"es-MX", "es-419"},   {"pt-BR", "pt-BR"},
        {"pt-PT", "pt"},    {"zh-CN", "zh-CN"}, {"zh-TW", "zh-TW"}, {"zh-HK", "zh-Hant"}, {"zh-Hans-SG", "zh-Hans"},
        {"ja-JP", "ja"},
        {"de_DE", "de"},    {"ko", "ko"},       {"nl-BE", "nl"},    {"ru-RU", "ru"},       {"it-IT", "it"},
    };
    for (unsigned i = 0; i < sizeof MAP / sizeof MAP[0]; i++) {
        int got = settings_language_from_tag(MAP[i].tag), want = settings_language_index(MAP[i].code);
        if (got != want) rt_say("selftest: language tag %s", MAP[i].tag);
        CHECK_EQ(got, want);
    }
    CHECK_EQ(settings_language_from_tag("sv-SE"), -1);   // no Swedish on the console
    CHECK_EQ(settings_language_index("en-US"), 1);
    CHECK_EQ(settings_language_index("pt-BR"), 17);
    uint64_t code = settings_language_code(1);
    CHECK(!memcmp(&code, "en-US\0\0\0", 8));
    CHECK_EQ(settings_language_code(18), 0);
    // what the game is told: a language of its own list (its code finds Japanese for any other), itself when it has it
    static const char *const GAME[] = {"ja", "en-US", "fr-CA", "es-419", "en-GB", "fr", "de", "it", "es", "nl",
                                       "zh-Hans", "ko", "zh-Hant", "pt-BR"};
    for (int i = 0; i < SETTINGS_LANGUAGE_COUNT; i++) {
        int told = settings_title_language(i), has = 0, same = 0;
        for (unsigned k = 0; k < sizeof GAME / sizeof GAME[0]; k++) {
            has |= settings_language_index(GAME[k]) == told;
            same |= settings_language_index(GAME[k]) == i;
        }
        CHECK(has && (!same || told == i));
    }
    CHECK_EQ(settings_title_language(settings_language_index("pt")), settings_language_index("pt-BR"));
    CHECK_EQ(settings_title_language(settings_language_index("ru")), settings_language_index("en-US"));
    CHECK_EQ(settings_title_language(settings_language_index("zh-CN")), settings_language_index("zh-Hans"));
    CHECK_EQ(settings_title_language(settings_language_index("zh-TW")), settings_language_index("zh-Hant"));
    CHECK_EQ(settings_language(), settings_language_index("fr-CA"));   // the option, set by the runner
}

// pl:u's parts: the shared-font option, the layout of six fonts (each behind its header, 4-byte aligned, a font given
// for several types once), and the button glyphs: a made-up font with a format 4 character map whose code points
// address a glyph id array and a four-component composite glyph, rewritten for a family and for the keyboard.
static void put_be16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 8), p[1] = (uint8_t)v; }
static void put_be32(uint8_t *p, uint32_t v) { put_be16(p, v >> 16), put_be16(p + 2, v & 0xffff); }

// A font of 4 tables: cmap (U+E000..E002 -> glyphs 1, 2, 3 through the glyph id array), glyf (glyph 3 a composite of
// glyph 1 four times), head (short loca), loca. 0x100 bytes; offsets: cmap 0x50, glyf 0x90, head 0xc0, loca 0xf8.
enum { TF_SIZE = 0x100, TF_CMAP = 0x50, TF_GLYF = 0x90, TF_HEAD = 0xc0, TF_LOCA = 0xf8 };
static void test_font(uint8_t f[TF_SIZE]) {
    memset(f, 0, TF_SIZE);
    put_be32(f, 0x00010000u);
    put_be16(f + 4, 4);
    static const struct { const char *tag; uint32_t off, len; } T[4] = {
        {"cmap", TF_CMAP, 0x40}, {"glyf", TF_GLYF, 0x30}, {"head", TF_HEAD, 54}, {"loca", TF_LOCA, 8}};
    for (int i = 0; i < 4; i++) {
        memcpy(f + 12 + 16 * i, T[i].tag, 4);
        put_be32(f + 12 + 16 * i + 8, T[i].off);
        put_be32(f + 12 + 16 * i + 12, T[i].len);
    }
    uint8_t *c = f + TF_CMAP;   // version 0, one record (3, 1) at 12
    put_be16(c + 2, 1);
    put_be16(c + 4, 3), put_be16(c + 6, 1), put_be32(c + 8, 12);
    uint8_t *s = c + 12;   // format 4, 2 segments: E000..E002 by the array, FFFF
    put_be16(s, 4), put_be16(s + 2, 16 + 4 * 2 * 2 + 6), put_be16(s + 6, 4);
    put_be16(s + 14, 0xE002), put_be16(s + 16, 0xFFFF);           // ends
    put_be16(s + 20, 0xE000), put_be16(s + 22, 0xFFFF);           // starts (after the pad at 18)
    put_be16(s + 26, 1);                                          // deltas: 0, 1
    put_be16(s + 28, 4), put_be16(s + 30, 0);                     // range offsets: 4 bytes on to the array
    put_be16(s + 32, 1), put_be16(s + 34, 2), put_be16(s + 36, 3);   // the glyph id array
    uint8_t *g = f + TF_GLYF;   // glyph 3 at 0: numberOfContours -1, then 4 components (words args, more)
    put_be16(g, 0xFFFF);
    for (int i = 0; i < 4; i++) {
        uint8_t *k = g + 10 + 8 * i;
        put_be16(k, 0x0001 | (i < 3 ? 0x0020 : 0));
        put_be16(k + 2, 1);
    }
    put_be16(f + TF_HEAD + 50, 0);   // short loca (offsets / 2): glyphs 0..2 empty at 42, glyph 3 at 0
    for (int i = 0; i < 3; i++) put_be16(f + TF_LOCA + 2 * i, 21);
}

static void t_pl_parts(Cpu *c) {
    (void)c;
    char path[PL_FONT_TYPES][PL_FONT_PATH], why[256];
    CHECK(pl_fonts_parse_override("", path, why, sizeof why) && !path[0][0] && !path[5][0]);
    CHECK(pl_fonts_parse_override("C:/f/a.ttf", path, why, sizeof why) && !strcmp(path[3], "C:/f/a.ttf"));
    CHECK(pl_fonts_parse_override("1=a.otf;5=b.ttf", path, why, sizeof why));
    CHECK(!path[0][0] && !strcmp(path[1], "a.otf") && !strcmp(path[5], "b.ttf") && !path[4][0]);
    CHECK(!pl_fonts_parse_override("7=x.ttf", path, why, sizeof why) && !path[1][0]);
    CHECK(!pl_fonts_parse_override("1=a.ttf;1=b.ttf", path, why, sizeof why));
    uint8_t a[10], b[100], e[5];
    memset(a, 0xaa, sizeof a), memset(b, 0xbb, sizeof b), memset(e, 0xee, sizeof e);
    const uint8_t *font[PL_FONT_TYPES] = {a, b, a, e, b, e};
    const uint32_t size[PL_FONT_TYPES] = {10, 100, 10, 5, 100, 5};
    PlFont at[PL_FONT_TYPES];
    uint32_t total = 0;
    uint8_t *img = pl_fonts_layout(font, size, &total, at);
    CHECK(img != NULL);
    if (!img) return;
    CHECK(at[0].offset == 8 && at[1].offset == 8 + 12 + 8 && at[3].offset == 28 + 100 + 8 && total == 0x1000);
    CHECK(at[2].offset == at[0].offset && at[4].offset == at[1].offset && at[5].offset == at[3].offset);
    for (int t = 0; t < PL_FONT_TYPES; t++) {
        uint8_t want[8];
        pl_font_header(want, size[t]);
        CHECK(at[t].offset % 4 == 0 && at[t].size == size[t] && !memcmp(img + at[t].offset - 8, want, 8));
        CHECK(!memcmp(img + at[t].offset, font[t], size[t]));
    }
    free(img);
    for (int t = 0; t < PL_FONT_TYPES; t++) CHECK(pl_font_file(t) != NULL);
    CHECK(pl_font_file(6) == NULL);
    // the button glyphs
    static uint8_t ttf[TF_SIZE], work[TF_SIZE];
    test_font(ttf);
    CHECK_EQ(pl_buttons_slot(ttf, TF_SIZE, 0xE001), TF_CMAP + 12 + 34);
    CHECK_EQ(pl_buttons_slot(ttf, TF_SIZE, 0xE003), 0);
    uint32_t comp[4];
    CHECK_EQ(pl_buttons_components(ttf, TF_SIZE, 3, comp, 4), 4);
    CHECK(comp[0] == TF_GLYF + 12 && comp[3] == TF_GLYF + 12 + 24);
    CHECK_EQ(pl_buttons_components(ttf, TF_SIZE, 1, comp, 4), 0);
    static PlButtonMap m;
    static const char MAP[] = "# a comment\nmtfr-buttons 1\nfont 256 0\nfamily xbox label E001=7\n"
                              "family xbox position E000=8 E001=7\nkeycap L 20 21\nkeycap W 30 31\nkeycap S 32 33\n"
                              "keyfn E000 A\nkeycluster E002 3 LS_UP LS_LEFT LS_DOWN LS_RIGHT\n";
    CHECK(pl_buttons_parse(MAP, &m, why, sizeof why));
    CHECK(m.font_size == 256 && m.nfam == 2 && m.fam[1].position && m.fam[1].n == 2 && m.nkey == 3 && m.ncl == 1);
    CHECK(!pl_buttons_parse("mtfr-buttons 2\n", &m, why, sizeof why));
    CHECK(!pl_buttons_parse("mtfr-buttons 1\nfont 256 0\nfamily xbox sideways E000=1\n", &m, why, sizeof why));
    CHECK(pl_buttons_parse(MAP, &m, why, sizeof why));
    const char *keys[MAP_TARGETS] = {0};
    for (int t = 0; t < MAP_TARGETS; t++) {
        const char *n = pad_map_target_name(t);
        keys[t] = !strcmp(n, "A") ? "L" : !strcmp(n, "LS_UP") ? "W" : !strcmp(n, "LS_DOWN") ? "S" : NULL;
    }
    CHECK(pl_buttons_apply(work, ttf, TF_SIZE, &m, "xbox", 1, keys, why, sizeof why));
    CHECK(work[TF_CMAP + 12 + 33] == 8 && work[TF_CMAP + 12 + 35] == 7 && work[TF_CMAP + 12 + 37] == 3);
    CHECK(pl_buttons_apply(work, ttf, TF_SIZE, &m, "xbox", 0, keys, why, sizeof why));
    CHECK(work[TF_CMAP + 12 + 33] == 1 && work[TF_CMAP + 12 + 35] == 7);   // by label the game's A stays A
    CHECK(pl_buttons_apply(work, ttf, TF_SIZE, &m, "keyboard", 0, keys, why, sizeof why));
    CHECK(work[TF_CMAP + 12 + 33] == 20 && work[TF_CMAP + 12 + 35] == 2);   // A is the L key; U+E001 untouched
    CHECK(work[TF_GLYF + 13] == 31 && work[TF_GLYF + 21] == 1 && work[TF_GLYF + 29] == 33 && work[TF_GLYF + 37] == 1);
    CHECK(pl_buttons_apply(work, ttf, TF_SIZE, &m, "nintendo", 0, keys, why, sizeof why));
    CHECK(!memcmp(work, ttf, TF_SIZE));
    CHECK(!pl_buttons_apply(work, ttf, TF_SIZE, &m, "steam", 0, keys, why, sizeof why) && !memcmp(work, ttf, TF_SIZE));
    // the player's own layout: A and B traded show each other's icon; a button without its own code point keeps it
    CHECK(pl_buttons_parse("mtfr-buttons 1\nfont 256 0\nkeyfn E000 A\nkeyfn E001 B\nkeyfn E002 ZL\n", &m, why, sizeof why));
    memcpy(work, ttf, TF_SIZE);
    uint8_t a0 = work[TF_CMAP + 12 + 33], b0 = work[TF_CMAP + 12 + 35], z0 = work[TF_CMAP + 12 + 37];
    pl_buttons_layout(work, TF_SIZE, &m, pad_layout_bind(PAD_LAYOUT_USUAL, 0, 1));
    CHECK(a0 != b0 && work[TF_CMAP + 12 + 33] == b0 && work[TF_CMAP + 12 + 35] == a0 && work[TF_CMAP + 12 + 37] == z0);
    memcpy(work, ttf, TF_SIZE);
    pl_buttons_layout(work, TF_SIZE, &m, pad_layout_bind(PAD_LAYOUT_USUAL, 0, 2));   // X has no icon in this map
    CHECK(!memcmp(work, ttf, TF_SIZE));
    // the game's own pictures (fonts.md#button-pictures-in-texts): themselves unless the pad's letters are elsewhere
    CHECK_EQ(pl_buttons_letters("xbox", 0, PAD_LAYOUT_USUAL), 0xE4);
    CHECK_EQ(pl_buttons_letters("nintendo", 1, PAD_LAYOUT_USUAL), 0xE4);
    CHECK_EQ(pl_buttons_letters("playstation", 1, PAD_LAYOUT_USUAL), 0xE4);
    CHECK_EQ(pl_buttons_letters("keyboard", 1, pad_layout_bind(PAD_LAYOUT_USUAL, 0, 1)), 0xE4);
    CHECK_EQ(pl_buttons_letters("xbox", 1, PAD_LAYOUT_USUAL), 0xB1);   // B, A, Y, X
    CHECK_EQ(pl_buttons_letters("steam", 1, PAD_LAYOUT_USUAL), 0xB1);
    CHECK_EQ(pl_buttons_letters("xbox", 0, pad_layout_bind(PAD_LAYOUT_USUAL, 0, 1)), 0xE1);
    CHECK_EQ(pl_buttons_letters("xbox", 1, pad_layout_bind(PAD_LAYOUT_USUAL, 0, 1)), 0xB4);
    CHECK(!strcmp(pl_buttons_family_of(NULL), "nintendo") && !strcmp(pl_buttons_family_of("DualSense"), "playstation"));
    CHECK(!strcmp(pl_buttons_family_of("Xbox 360"), "xbox360") && !strcmp(pl_buttons_family_of("Keyboard"), "keyboard"));
    CHECK(!strcmp(pl_buttons_family_of("Some new pad"), "generic"));
}

// The button icons while the game runs (docs/dev/reference/fonts.md#changed-while-the-game-runs): the game starts with
// the keyboard alone, a gamepad connects, the keyboard is used, the gamepad again, then leaves.
static uint8_t g_live_font[TF_SIZE];
static int g_live_writes, g_live_refuse;
static int live_write(const uint8_t *font, uint32_t size) {
    if (g_live_refuse || size != TF_SIZE) return 0;
    memcpy(g_live_font, font, size);
    return ++g_live_writes;
}
static void live_sample(PadDevice *d, uint64_t since_start_ns, PadState *out) {
    (void)since_start_ns;
    *out = *(const PadState *)d->state;
}
static int live_a(void) { return g_live_font[TF_CMAP + 12 + 33]; }   // the glyph the game's A shows

static void t_pl_live(Cpu *c) {
    (void)c;
    enum { KEY_L = 20, XBOX_A = 7 };
    const uint64_t s = 1000000000u;
    static const char MAP[] = "mtfr-buttons 1\nfont 256 0\nfamily xbox label E000=9\nfamily xbox position E000=7\n"
                              "keycap L 20 21\nkeyfn E000 A\n";
    char dir[1100], path[1200];
    CHECK(st_folder("live-icons", dir, sizeof dir) && plat_mkdir_p(dir));
    snprintf(path, sizeof path, "%s/buttons.map", dir);
    CHECK(plat_file_write(path, MAP, sizeof MAP - 1));
    static const uint32_t IDS[] = {0, 1};
    npad_test_reset();
    hid_npad_set_styles(0x1f), hid_npad_set_ids(IDS, 2), hid_npad_activate();
    PadState keys = {.connected = 1}, buttons = {.connected = 1};
    PadDevice kb = {.name = "keyboard", .family = PAD_FAMILY_KEYBOARD, .sample = live_sample, .state = &keys};
    PadDevice pad = {.name = "gamepad", .family = "Xbox One / Series", .sample = live_sample, .state = &buttons};
    npad_device_add(&kb, NPAD_JOIN_PLAYER1);
    npad_tick(0);
    char face[32];
    snprintf(face, sizeof face, "%s", cfg_str("face-buttons"));
    cfg_set("face-buttons", "position", "self-tests");
    cfg_set("button-glyphs", "auto", "self-tests");
    test_font(g_live_font);
    g_live_writes = 0, g_live_refuse = 0;
    pl_buttons_attach(g_live_font, TF_SIZE, path, live_write);
    CHECK_EQ(live_a(), KEY_L);
    CHECK(!pl_buttons_refresh(s) && !g_live_writes);   // nothing changed since: the game draws nothing again
    npad_device_add(&pad, NPAD_JOIN_OWN);
    npad_tick(1);
    g_live_refuse = 1;   // no shared memory yet: asked again at the next step
    CHECK(!pl_buttons_refresh(2 * s));
    g_live_refuse = 0;
    CHECK(pl_buttons_refresh(2 * s) && g_live_writes == 1);
    CHECK_EQ(live_a(), XBOX_A);
    CHECK(text_icon(1) == 2 && text_icon(2) == 1 && text_icon(5) == 6 && text_icon(6) == 5);   // the game's pictures
    CHECK(text_icon(0x29) == 0x2A && text_icon(0x2E) == 0x2D && text_icon(3) == 3 && text_icon(0x15) == 0x15);
    CHECK(!pl_buttons_refresh(3 * s) && g_live_writes == 1);
    keys.buttons = PAD_A;
    npad_tick(2);
    CHECK(!pl_buttons_refresh(2 * s + s / 4));   // too soon after the last change: it waits, it is not lost
    CHECK(pl_buttons_refresh(3 * s) && live_a() == KEY_L);
    CHECK(text_icon(1) == 1 && text_icon(6) == 6);
    buttons.buttons = PAD_B;
    npad_tick(3);
    CHECK(pl_buttons_refresh(4 * s) && live_a() == XBOX_A);
    npad_device_remove(&pad);   // no controller: the icons stay until the next one
    npad_tick(4);
    CHECK(!pl_buttons_refresh(5 * s) && live_a() == XBOX_A);
    npad_device_remove(&kb);
    npad_test_reset();
    cfg_set("face-buttons", face, "self-tests");
    cfg_set("button-glyphs", "nintendo", "self-tests");   // the pictures are the game's again
    pl_buttons_attach(g_live_font, TF_SIZE, path, live_write);
    CHECK_EQ(text_icon(1), 1);
}

// The font engine's own table of glyphs by character: an icon's place is emptied in every font, a letter's is kept.
static void t_font_forget(Cpu *c) {
    (void)c;
    enum { MASK = 0x3FF };
    uint16_t glyphs[2][MASK + 1][2] = {{{0}}};
    uint64_t loaded[2][8] = {{0}}, sub[3][8] = {{0}}, set[8] = {0}, state[8] = {0};
    uint8_t fonts[3 * 0x18] = {0};
    uint32_t icon = 0xE0E0u * 0x41A7u & MASK, letter = 'A' * 0x41A7u & MASK;
    for (int f = 0; f < 3; f++) {   // the third font is not loaded yet
        uint64_t at = (uint64_t)(uintptr_t)sub[f];
        memcpy(fonts + f * 0x18, &at, 8);
        if (f == 2) break;
        loaded[f][0x28 / 8] = (uint64_t)(uintptr_t)glyphs[f], loaded[f][0x30 / 8] = MASK;
        sub[f][0x38 / 8] = (uint64_t)(uintptr_t)loaded[f];
        glyphs[f][icon][0] = 0xE0E0, glyphs[f][icon][1] = 7;
        glyphs[f][letter][0] = 'A', glyphs[f][letter][1] = 9;
    }
    set[0x20 / 8] = 3;
    state[0x10 / 8] = (uint64_t)(uintptr_t)set, state[0x20 / 8] = (uint64_t)(uintptr_t)fonts;
    font_forget_icon((uint64_t)(uintptr_t)state, 'A');
    font_forget_icon((uint64_t)(uintptr_t)state, 0xE0E1);   // another icon's place
    CHECK(glyphs[0][letter][1] == 9 && glyphs[0][icon][1] == 7);
    font_forget_icon((uint64_t)(uintptr_t)state, 0xE0E0);
    for (int f = 0; f < 2; f++) CHECK(!glyphs[f][icon][0] && !glyphs[f][icon][1] && glyphs[f][letter][1] == 9);
}

// pl:u: the built-in fonts' shared memory, made from six font files of the test's own in a font folder (sfnt headers
// and some bytes; type 5 the made-up font above with its glyph map): the record of a type, the shared memory's handle
// and size, the header before each font and the font's bytes.
static void t_pl(Cpu *c) {
    char dir[1100], path[1200];
    CHECK(st_folder("fonts", dir, sizeof dir) && plat_mkdir_p(dir));
    static uint8_t font[PL_FONT_TYPES][TF_SIZE];
    for (int t = 0; t < PL_FONT_TYPES; t++) {
        if (t == 5) test_font(font[t]);
        else {
            memset(font[t], 0x10 * t + 1, TF_SIZE);
            memcpy(font[t], t % 2 ? "OTTO" : "\0\1\0\0", 4);
        }
        snprintf(path, sizeof path, "%s/%s", dir, pl_font_file(t));
        CHECK(plat_file_write(path, font[t], 100 + 4 * t + (t == 5 ? TF_SIZE - 120 : 0)));
    }
    snprintf(path, sizeof path, "%s/buttons.map", dir);
    static const char MAP[] = "mtfr-buttons 1\nfont 256 0\nfamily xbox label E001=7\n";
    CHECK(plat_file_write(path, MAP, sizeof MAP - 1));
    cfg_set("font-dir", dir, "self-tests");
    cfg_set("button-glyphs", "nintendo", "self-tests");
    IpcObject *pl = ipc_service_open("pl:u");
    uint8_t ask[2] = {3, 0};   // type 3, flag 0
    IpcRequest rq = {.in = ask, .in_size = 2};
    IpcResponse rs;
    CHECK_EQ(st_call(pl, 2010, &rq, &rs), 0);   // GetBuiltInFontData
    CHECK_EQ(rs.out_size, 16);
    uint32_t offset = 0, size = 0;
    memcpy(&offset, rs.out + 8, 4);
    memcpy(&size, rs.out + 12, 4);
    CHECK(rs.out[0] == 1 && rs.out[4] == 3 && rs.out[5] == 0 && size == 112);
    CHECK_EQ(offset, 8 + 100 + 8 + 104 + 8 + 108 + 8);
    IpcRequest none = {0};
    CHECK_EQ(st_call(pl, 2000, &none, &rs), 0);   // the shared memory: a copy handle and its size
    CHECK(rs.ncopy == 1 && rs.out_size == 4);
    uint32_t shm_size = 0;
    memcpy(&shm_size, rs.out, 4);
    CHECK_EQ(shm_size, 0x1000);
    if (rs.ncopy == 1) {
        uint64_t a = mem_region("stack").base + 0xc00000;
        CHECK_EQ(st_svc(c, 0x13, 4, (uint64_t)rs.copy[0], a, (uint64_t)shm_size, (uint64_t)MEM_PERM_R), 0);
        const uint8_t *m = (const uint8_t *)(uintptr_t)a;
        for (int t = 0; t < PL_FONT_TYPES; t++) {
            PlFont f;
            CHECK(pl_font(t, &f));
            uint8_t want[8];
            pl_font_header(want, f.size);
            CHECK(!memcmp(m + f.offset - 8, want, 8) && !memcmp(m + f.offset, font[t], f.size));
        }
        // the decoder's marker (little-endian 0x18029a7f) and the size XOR the key, big-endian
        CHECK(m[0] == 0x7f && m[1] == 0x9a && m[2] == 0x02 && m[3] == 0x18);
        CHECK(m[4] == 0x49 && m[5] == 0x62 && m[6] == 0x18 && m[7] == (uint8_t)(0x06 ^ 100));
        st_svc(c, 0x14, 3, (uint64_t)rs.copy[0], a, (uint64_t)shm_size);   // UnmapSharedMemory
        st_svc(c, 0x16, 1, (uint64_t)rs.copy[0]);
    }
    ask[0] = 5;
    ask[1] = 1;
    CHECK_EQ(st_call(pl, 2010, &rq, &rs), 0);   // the flag comes back
    CHECK(rs.out[0] == 1 && rs.out[4] == 5 && rs.out[5] == 1);
    memcpy(&size, rs.out + 12, 4);
    CHECK_EQ(size, TF_SIZE);
    uint8_t short_in[1] = {0};
    IpcRequest cut = {.in = short_in, .in_size = 1};
    CHECK_EQ(st_call(pl, 2010, &cut, &rs), R_INVALID_SIZE);
    ipc_object_unref(pl);
}

const SelfTest st_services[] = {
    {"services-account", NULL, t_account},
    {"services-aoc", NULL, t_aoc},
    {"services-applet-storage", NULL, t_applet_storage},
    {"services-application", NULL, t_launch_parameter},
    {"services-boot", NULL, t_boot_services},
    {"services-language", NULL, t_settings_language},
    {"services-pl", NULL, t_pl},
    {"services-pl-parts", NULL, t_pl_parts},
    {"services-pl-live", NULL, t_pl_live},
    {"services-pl-forget", NULL, t_font_forget},
    {NULL, NULL, NULL},
};
