// appletOE: the application's view of the applet manager (nn::am::service::IApplicationProxyService and the
// interfaces it hands out). Only the commands the boot reaches; each answers what the console's AM answers for an
// application launched in focus, docked. doc: docs/dev/reference/services.md#appletoe
// Written for mtf-recomp-v2 from switchbrew's "Applet Manager services" (command ids, message numbers) and the
// documented behaviour of Ryujinx's AppletStateMgr (the messages an application finds at launch); no code copied.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "base/log.h"
#include "base/step_rate.h"
#include "dispatch.h"
#include "base/result.h"
#include "boot/game.h"
#include "platform/platform.h"
#include "applet_library.h"
#include "services.h"

#define R_AM_NO_MESSAGES R_AM(3)
#define R_AM_NO_STORAGE R_AM(2)   // switchbrew Error codes: 128-2, IStorage not available

// AppletMessage numbers (switchbrew)
enum { MSG_CHANGE_INTO_FOREGROUND = 1, MSG_EXIT_REQUEST = 4, MSG_FOCUS_STATE_CHANGED = 15 };

// ---- the application's state, shared by every interface (one application per process)
static struct {
    PlatMutex lock;
    KObject *msg_event;            // signalled while a message waits
    uint32_t queue[32];
    int head, count;
    uint8_t focus;                 // 1 InFocus, 2 OutOfFocus, 3 Background (applet_focus_menu)
    uint8_t menu_open, applet_in_front;   // what the focus follows
    uint8_t operation_mode;        // 0 handheld, 1 console (docked)
    uint32_t performance_mode;     // 0 normal, 1 boost
    uint8_t exit_to_library_applet_at_next_program;   // ICommonStateGetter 900; read by nothing this host runs
    uint32_t cpu_boost_mode;       // ICommonStateGetter 66: the game asks for faster CPU clocks while it loads
    uint8_t preselected_popped;    // the PreselectedUser launch parameter was popped (the channel holds one)
    uint8_t graphics_scale_notify; // IGraphicsScalingParametersFunctions 1050: a message when the scale changes
} g_am = {PLAT_MUTEX_INIT, NULL, {0}, 0, 0, 1, 0, 0, 1, 1, 0, 0, 0, 0};

static void am_init_once(void) {
    if (g_am.msg_event) return;
    const char *profile = cfg_choice("console-mode");
    g_am.operation_mode = strcmp(profile, "handheld") != 0;
    g_am.performance_mode = g_am.operation_mode;
    rt_log("appletOE: console profile %s (operation %u, performance %u)", profile,
           g_am.operation_mode, g_am.performance_mode);
    g_am.msg_event = kern_event_new(0);
    // an application launched in focus finds these two (Ryujinx's AppletStateMgr.SetFocus(true))
    g_am.queue[0] = MSG_FOCUS_STATE_CHANGED;
    g_am.queue[1] = MSG_CHANGE_INTO_FOREGROUND;
    g_am.count = 2;
    kern_event_signal(g_am.msg_event);
}

static IpcObject *child(const IpcInterface *it) { return ipc_object_new(it, NULL); }

#define NO_CMDS(var, label)                                                                                            \
    static const IpcInterface var = {label, NULL, 0, 0, 0, NULL};

// The readable side of ev, copied to the client.
static void copy_event(IpcResponse *rs, KObject *ev) {
    KObject *r = kern_event_readable(ev);
    uint32_t h;
    rs->result = kern_handle_add(r, &h);
    kern_obj_unref(r);
    if (!rs->result) rs->copy[rs->ncopy++] = h;
}

// An event created at first use and never signalled: what it reports does not happen here (this host never
// suspends the application, for one).
static KObject *quiet_event(KObject **slot) {
    plat_mutex_lock(&g_am.lock);
    if (!*slot) *slot = kern_event_new(0);
    plat_mutex_unlock(&g_am.lock);
    return *slot;
}

// ---- ICommonStateGetter
static void csg_get_event_handle(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    (void)rq;
    copy_event(rs, g_am.msg_event);
}

static void csg_receive_message(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    (void)rq;
    plat_mutex_lock(&g_am.lock);
    if (!g_am.count) {
        plat_mutex_unlock(&g_am.lock);
        rs->result = R_AM_NO_MESSAGES;
        return;
    }
    uint32_t m = g_am.queue[g_am.head];
    g_am.head = (g_am.head + 1) % 32;
    if (!--g_am.count) kern_event_clear(g_am.msg_event);
    plat_mutex_unlock(&g_am.lock);
    rt_log("appletOE: message %u delivered", m);
    IPC_OUT(rs, m);
}

static void csg_get_operation_mode(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    (void)rq;
    IPC_OUT(rs, g_am.operation_mode);
}

static void csg_get_performance_mode(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    (void)rq;
    IPC_OUT(rs, g_am.performance_mode);
}

static void csg_get_current_focus_state(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    (void)rq;
    plat_mutex_lock(&g_am.lock);
    uint8_t f = g_am.focus;
    plat_mutex_unlock(&g_am.lock);
    IPC_OUT(rs, f);
}

// The focus follows its two owners (services.h): the settings menu standing for HOME takes it to the background (3),
// a library applet in front takes it out of focus (2, libnx applet.h: "Out of focus - LibraryApplet open"), HOME
// before an applet: with both, 3. A change queues the message the application finds, as at launch; before the
// application opened AM only the state changes, and the launch's own message 15 then reports it.
static void focus_update(void) {
    int focus = g_am.menu_open ? 3 : g_am.applet_in_front ? 2 : 1;
    plat_mutex_lock(&g_am.lock);
    int changed = g_am.focus != (uint8_t)focus;
    g_am.focus = (uint8_t)focus;
    if (changed && g_am.msg_event && g_am.count < 32) {
        g_am.queue[(g_am.head + g_am.count++) % 32] = MSG_FOCUS_STATE_CHANGED;
        kern_event_signal(g_am.msg_event);
    }
    plat_mutex_unlock(&g_am.lock);
    step_rate_focus(focus == 1);   // out of focus a match at N steps a second goes to 60 (frame-pipeline.md#the-match-signal)
    if (changed) rt_log("appletOE: focus %d (message 15 queued)", focus);
}

static PlatMutex g_focus_lock = PLAT_MUTEX_INIT;   // the two owners' calls, one at a time
void applet_focus_menu(int open) {
    plat_mutex_lock(&g_focus_lock);
    g_am.menu_open = open != 0;
    focus_update();
    plat_mutex_unlock(&g_focus_lock);
}

void applet_focus_library_applet(int in_front) {
    plat_mutex_lock(&g_focus_lock);
    g_am.applet_in_front = in_front != 0;
    focus_update();
    plat_mutex_unlock(&g_focus_lock);
}

int applet_focus(void) {
    plat_mutex_lock(&g_am.lock);
    int f = g_am.focus;
    plat_mutex_unlock(&g_am.lock);
    return f;
}

static void csg_set_exit_to_la_at_next_program(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    (void)rq;
    (void)rs;
    g_am.exit_to_library_applet_at_next_program = 1;
}

// The default display resolution: 1920x1080 docked, 1280x720 handheld (switchbrew's ICommonStateGetter 60, as the
// Switch answers; nxnative hle_oe.c answers a Switch 2 game the same). Assumption: the Switch 2 answers alike; a
// Switch 2 trace of the command would verify it (its handheld screen is 1920x1080).
static void csg_get_default_display_resolution(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    (void)rq;
    const int32_t wh[2] = {g_am.operation_mode ? 1920 : 1280, g_am.operation_mode ? 1080 : 720};
    IPC_OUT(rs, wh);
}

// The default display resolution changes when the console moves between the dock and handheld; this host's mode never
// changes (operation_mode above), so the event is never signalled.
static KObject *g_display_resolution_event;
static void csg_get_default_display_resolution_change_event(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    (void)rq;
    copy_event(rs, quiet_event(&g_display_resolution_event));
}

// The console changes its CPU clock; the host runs at its own speed, so the mode is kept and logged only.
static void csg_set_cpu_boost_mode(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    uint32_t mode;
    if (!ipc_in(rq, &mode, 0, 4)) {
        rs->result = R_INVALID_SIZE;
        return;
    }
    g_am.cpu_boost_mode = mode;
    rt_log("appletOE: CPU boost mode %u", mode);
}

static const IpcCommand CSG_CMDS[] = {
    {0, "GetEventHandle", csg_get_event_handle},
    {1, "ReceiveMessage", csg_receive_message},
    {5, "GetOperationMode", csg_get_operation_mode},
    {6, "GetPerformanceMode", csg_get_performance_mode},
    {9, "GetCurrentFocusState", csg_get_current_focus_state},
    {60, "GetDefaultDisplayResolution", csg_get_default_display_resolution},
    {61, "GetDefaultDisplayResolutionChangeEvent", csg_get_default_display_resolution_change_event},
    {66, "SetCpuBoostMode", csg_set_cpu_boost_mode},
    {900, "SetRequestExitToLibraryAppletAtExecuteNextProgramEnabled", csg_set_exit_to_la_at_next_program},
};
static const IpcInterface CSG = {"nn::am::service::ICommonStateGetter", CSG_CMDS, COUNT(CSG_CMDS), 0, 0, NULL};

NO_CMDS(AUDIO, "nn::am::service::IAudioController")
NO_CMDS(DISPLAY, "nn::am::service::IDisplayController")
NO_CMDS(WINDING, "nn::am::service::IProcessWindingController")
NO_CMDS(DEBUGFUNCS, "nn::am::service::IDebugFunctions")
NO_CMDS(PERF, "nn::am::service::IPerformanceFunctions")

// ---- IGraphicsScalingParametersFunctions (Switch 2; command names from switchbrew, arguments measured at the
// SDK's call sites). The graphics scale is the share of the GPU the system leaves the application: all of it unless
// the system needs the GPU itself (GameChat's video), which never happens on this host, so the scale never changes
// and no change message is ever posted (docs/dev/reference/services.md#appletoe).
// 1050 SetGraphicsScaleChangedNotificationEnabled(bool)
static void gs_set_scale_changed_notification(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    (void)rs;
    uint8_t on = 0;
    ipc_in(rq, &on, 0, 1);
    plat_mutex_lock(&g_am.lock);
    g_am.graphics_scale_notify = on != 0;
    plat_mutex_unlock(&g_am.lock);
}

// 10 GetGraphicsScalingParameters() -> 12 bytes (measured: the SDK copies a u64 and a u32 out). The SDK's
// nn::oe::GetCurrentGraphicsScale maps the first word 10 / 20 / 30 to scale 0 / 1 / 2 and aborts on anything else;
// 10 is scale 0, the whole GPU. The other two words are read by no SDK function this game imports (their meaning is
// not known: switchbrew's debug commands suggest a GPU quota and a screen ratio); answered zero.
static void gs_get_parameters(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    (void)rq;
    uint32_t p[3] = {10, 0, 0};
    ipc_out(rs, p, sizeof p);
}

static const IpcCommand GSCALING_CMDS[] = {
    {10, "GetGraphicsScalingParameters", gs_get_parameters},
    {1050, "SetGraphicsScaleChangedNotificationEnabled", gs_set_scale_changed_notification},
};
static const IpcInterface GSCALING = {"nn::am::service::IGraphicsScalingParametersFunctions", GSCALING_CMDS,
                                      COUNT(GSCALING_CMDS), 0, 0, NULL};

// ---- ISelfController
static KObject *g_suspended_tick_event;

static void sc_get_accumulated_suspended_tick_value(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    (void)rq;
    uint64_t ticks = 0;   // the application has never been suspended
    IPC_OUT(rs, ticks);
}

static void sc_get_accumulated_suspended_tick_changed_event(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    (void)rq;
    copy_event(rs, quiet_event(&g_suspended_tick_event));
}

// The settings below change which messages AM sends later (focus, mode and restart messages) and whether the
// application is suspended out of focus; this host never takes focus away nor changes the mode, so they are kept and
// logged, and nothing else follows from them.
static struct {
    int32_t screenshot_permission;
    uint8_t op_mode_notification, perf_mode_notification, focus_mode[3], restart_message, out_of_focus_suspending;
    uint8_t rtc_screen_sharing_audio, exit_locked;
    uint32_t idle_extension;
} g_sc;

#define SC_SETTER(fn, field, label)                                                  \
static void fn(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {             \
    (void)self;                                                                      \
    if (!ipc_in(rq, &g_sc.field, 0, sizeof g_sc.field)) rs->result = R_INVALID_SIZE; \
    else rt_log("appletOE: " label);                                                 \
}
SC_SETTER(sc_set_screenshot_permission, screenshot_permission, "screenshot permission set")
SC_SETTER(sc_set_op_mode_notification, op_mode_notification, "operation-mode notification set")
SC_SETTER(sc_set_perf_mode_notification, perf_mode_notification, "performance-mode notification set")
static uint8_t g_focus_asked;   // SetFocusHandlingMode was called

// SetFocusHandlingMode(bool, bool, bool) and SetOutOfFocusSuspendingEnabled(bool): logged with their values (what the
// console would do with the application when it leaves the focus: docs/dev/reference/ui.md#pause).
static void sc_set_focus_handling_mode(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    if (!ipc_in(rq, &g_sc.focus_mode, 0, sizeof g_sc.focus_mode)) {
        rs->result = R_INVALID_SIZE;
        return;
    }
    g_focus_asked = 1;
    rt_log("appletOE: focus handling mode set: %u %u %u", g_sc.focus_mode[0], g_sc.focus_mode[1], g_sc.focus_mode[2]);
}
SC_SETTER(sc_set_restart_message_enabled, restart_message, "restart message set")
static void sc_set_out_of_focus_suspending(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    if (!ipc_in(rq, &g_sc.out_of_focus_suspending, 0, sizeof g_sc.out_of_focus_suspending)) {
        rs->result = R_INVALID_SIZE;
        return;
    }
    rt_log("appletOE: out-of-focus suspending set: %u", g_sc.out_of_focus_suspending);
}

int applet_focus_handling(uint8_t mode[3], uint8_t *suspending) {
    memcpy(mode, g_sc.focus_mode, 3);
    *suspending = g_sc.out_of_focus_suspending;
    return g_focus_asked;
}
SC_SETTER(sc_set_rtc_screen_sharing_audio, rtc_screen_sharing_audio, "GameChat screen-sharing audio set")
// SetIdleTimeDetectionExtension (switchbrew ISelfController 62: a u32, 0 none, 1 extended, 2 extended without limit):
// how much longer the console waits without input before it dims the screen and sleeps. A PC has no such idle
// detection: kept and logged. The game sets 0 after 30 s without input in the main menu (measured 2026-12-07).
SC_SETTER(sc_set_idle_time_detection_extension, idle_extension, "idle-time detection extension set")

// LockExit: a request to close the application becomes message 4 (ExitRequested) for the application to answer, not
// an immediate end; UnlockExit undoes it (switchbrew ISelfController 1, 2). The game locks the exit early in its boot
// and keeps it locked; its answer to message 4 is to finish what it does and unlock (nn::oe's exit-request handling
// section). This host asks when the player closes the window (applet_exit_request, app/main.c), then waits for the
// unlock a bounded time (applet_exit_wait). doc: docs/dev/reference/window.md#closing
static int g_exit_asked;   // message 4 was queued

static void sc_lock_exit(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    (void)rq;
    (void)rs;
    __atomic_store_n(&g_sc.exit_locked, 1, __ATOMIC_RELEASE);
    rt_log("appletOE: exit locked (a close request comes as message 4)");
}
static void sc_unlock_exit(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    (void)rq;
    (void)rs;
    __atomic_store_n(&g_sc.exit_locked, 0, __ATOMIC_RELEASE);
    rt_log("appletOE: exit unlocked%s", __atomic_load_n(&g_exit_asked, __ATOMIC_ACQUIRE) ? " (the answer to message 4)" : "");
}

int applet_exit_request(void) {
    if (!__atomic_load_n(&g_sc.exit_locked, __ATOMIC_ACQUIRE)) return 0;
    plat_mutex_lock(&g_am.lock);
    int queued = g_am.msg_event && g_am.count < 32;
    if (queued) {
        g_am.queue[(g_am.head + g_am.count++) % 32] = MSG_EXIT_REQUEST;
        kern_event_signal(g_am.msg_event);
    }
    plat_mutex_unlock(&g_am.lock);
    if (queued) __atomic_store_n(&g_exit_asked, 1, __ATOMIC_RELEASE);
    rt_log(queued ? "appletOE: exit requested (message 4 queued)"
                  : "appletOE: exit requested, but no message can be queued (the queue is full or not open)");
    return queued;
}

int applet_exit_wait(uint64_t ns) {
    uint64_t until = plat_now_ns() + ns;
    while (__atomic_load_n(&g_sc.exit_locked, __ATOMIC_ACQUIRE)) {
        if (plat_now_ns() >= until) return 0;
        plat_sleep_ns(2000000ull);
    }
    return 1;
}

// 9 GetLibraryAppletLaunchableEvent -> an event (switchbrew: "autoclear=false"). This SDK's nn::applet waits on it
// before every CreateLibraryApplet and StartLibraryApplet (sdk+0x1c79c4, sdk+0x1c7fd8; read instruction by
// instruction, docs/research/controls-plano-14.md): it tells the application it may start a library applet now. The
// application here always may (one applet runs at a time and the application waits for it), so the event is
// signalled from its making and never cleared; Ryujinx's ISelfController signals it at every call (read for
// behaviour, MIT; no code copied).
static KObject *g_launchable_event;
static void sc_get_library_applet_launchable_event(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    (void)rq;
    plat_mutex_lock(&g_am.lock);
    if (!g_launchable_event) {
        g_launchable_event = kern_event_new(0);
        kern_event_signal(g_launchable_event);
    }
    plat_mutex_unlock(&g_am.lock);
    copy_event(rs, g_launchable_event);
}

static const IpcCommand SELF_CMDS[] = {
    {1, "LockExit", sc_lock_exit},
    {2, "UnlockExit", sc_unlock_exit},
    {9, "GetLibraryAppletLaunchableEvent", sc_get_library_applet_launchable_event},
    {10, "SetScreenShotPermission", sc_set_screenshot_permission},
    {11, "SetOperationModeChangedNotification", sc_set_op_mode_notification},
    {12, "SetPerformanceModeChangedNotification", sc_set_perf_mode_notification},
    {13, "SetFocusHandlingMode", sc_set_focus_handling_mode},
    {14, "SetRestartMessageEnabled", sc_set_restart_message_enabled},
    {16, "SetOutOfFocusSuspendingEnabled", sc_set_out_of_focus_suspending},
    {62, "SetIdleTimeDetectionExtension", sc_set_idle_time_detection_extension},
    {90, "GetAccumulatedSuspendedTickValue", sc_get_accumulated_suspended_tick_value},
    {91, "GetAccumulatedSuspendedTickChangedEvent", sc_get_accumulated_suspended_tick_changed_event},
    {2400, "SetRtcScreenSharingAudioEnabled", sc_set_rtc_screen_sharing_audio},   // Switch 2 (switchbrew)
};
static const IpcInterface SELF = {"nn::am::service::ISelfController", SELF_CMDS, COUNT(SELF_CMDS), 0, 0, NULL};

// ---- IApplicationFunctions
static KObject *g_gpu_error_event;

static void af_get_gpu_error_detected_system_event(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    (void)rq;
    copy_event(rs, quiet_event(&g_gpu_error_event));   // signalled by the console on a GPU error
}

// Command 320 (20.0.0+, unnamed on switchbrew): two bools, which nn::oe::InitializeApplet hands to
// nn::oe::detail::SetScreenShotAndContinuousRecordingInitiallyEnabled(screenshot, recording) (measured: the SDK's
// call site, docs/dev/game/boot.md). The console takes them from the title's control data (NACP Screenshot and
// VideoCapture), which a .nup does not carry; both are answered enabled. This host captures nothing either way.
static void af_get_capture_initially_enabled(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    (void)rq;
    uint8_t out[2] = {1, 1};
    ipc_out(rs, out, 2);
}

// Command 321 (Switch 2, 20.0.0+, unnamed on switchbrew): one bool, which nn::oe::InitializeApplet passes to
// nn::vi::sdk::ChangeBufferPermission(4, b) and nn::applet::SetRtcScreenSharingAudioEnabled(b) (measured: the SDK's
// call site): whether GameChat may share the screen. The console's source for it is not known here (the control data
// is the likely one); answered allowed. This host shares no screen.
static void af_get_screen_sharing_enabled(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    (void)rq;
    uint8_t on = 1;
    IPC_OUT(rs, on);
}

// Command 210 (20.0.0+, unnamed on switchbrew) -> a copy handle: an event, which the SDK's nn::oe operation-mode
// cache attaches as a system event and polls in nn::oe::GetOperationMode, asking ICommonStateGetter 5 again once it
// is signalled (measured: the SDK's call sites). So it is signalled when the operation mode changes; this host stays
// docked, so it never is.
static KObject *g_operation_mode_event;
static void af_get_operation_mode_changed_event(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    (void)rq;
    copy_event(rs, quiet_event(&g_operation_mode_event));
}

// Command 23 GetDisplayVersion() -> nn::oe::DisplayVersion (0x10 bytes, NUL-terminated): the console copies the
// title's control data (NACP DisplayVersion), which a .nup does not carry. The version this build was generated for
// is named as the game shows it (recomp/versions.py: "as the game shows it"), so that name is the answer.
static void af_get_display_version(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    (void)rq;
    char v[0x10] = {0};
    const GameGlue *g = game_glue();
    snprintf(v, sizeof v, "%s", g ? g->version : "");
    ipc_out(rs, v, sizeof v);
}

// Command 1 PopLaunchParameter(u32 kind) -> IStorage. Kind 1 (UserChannel) holds what the program that launched this
// one pushed: nothing, launched from the HOME menu. Kind 2 (account PreselectedUser) holds the user picked at launch
// when the title's control data asks for one; this game opens its user only with TryOpenPreselectedUser and imports
// no user selector, so it is launched that way (docs/dev/reference/services.md#appletoe, assumptions). The storage is
// 0x88 bytes: magic 0xC79497CA, u8 1, 3 bytes of padding, the Uid, 0x70 bytes unused (libnx acc.c, ISC: layout).
static void af_pop_launch_parameter(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    uint32_t kind = 0;
    ipc_in(rq, &kind, 0, 4);
    if (kind != 1 && kind != 2)
        rt_fatal("appletOE: PopLaunchParameter of kind %u, which this host does not know", kind);
    plat_mutex_lock(&g_am.lock);
    int give = kind == 2 && !g_am.preselected_popped;
    if (give) g_am.preselected_popped = 1;
    plat_mutex_unlock(&g_am.lock);
    if (!give) {
        rs->result = R_AM_NO_STORAGE;
        return;
    }
    uint8_t p[0x88] = {0};
    uint32_t magic = 0xC79497CAu;
    memcpy(p, &magic, 4);
    p[4] = 1;
    memcpy(p + 8, account_user()->uid, 16);
    ipc_object_return(rs, am_storage_new(p, sizeof p));
}

// Command 21 GetDesiredLanguage() -> LanguageCode: the system language when the title supports it, else the first
// language it supports in the console's order. A .nup carries no control data to list the title's languages: they are
// the game's own list, and the closest of it answers for the others.
// doc: docs/dev/reference/services.md#the-games-language
static void af_get_desired_language(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    (void)rq;
    int system = settings_language(), title = settings_title_language(system);
    uint64_t code = settings_language_code(title);
    if (title != system) rt_log("settings: the game has no %.8s: it is told %.8s",
                                (const char *)&(uint64_t){settings_language_code(system)}, (const char *)&code);
    IPC_OUT(rs, code);
}

// Command 22 SetTerminateResult(u32 result): the result the process ends with, which the console keeps for the error
// report it shows after an abort. The SDK's abort observer sends it just before svcBreak, so it is the first word of
// an abort: logged in the console's 2XXX-YYYY form, then success (switchbrew: input Result, no output; assumption
// that nothing else is answered, a console trace would verify it).
static void af_set_terminate_result(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    (void)rs;
    uint32_t r = 0;
    ipc_in(rq, &r, 0, 4);
    rt_say("appletOE: the game set its terminate result %#x (%04u-%04u): an abort follows", r, 2000 + (r & 0x1ff),
           (r >> 9) & 0x1fff);
}

// Command 50 GetPseudoDeviceId() -> Uuid: an identifier of this console for this application, the same on every
// call and every run, that tells nothing about the console (switchbrew: no input, a 0x10-byte nn::util::Uuid).
// Made from the user's Uid, which the host keeps (account_store.c), so it is stable for as long as the saves are and
// a new data folder is a new "console"; written as a version 4 UUID (an assumption: the console's version bits are
// not known). doc: docs/dev/reference/services.md#appletoe
static void af_get_pseudo_device_id(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    (void)rq;
    uint8_t id[16];
    for (int half = 0; half < 2; half++) {   // FNV-1a over the Uid and a label, with a different seed per half
        uint64_t h = 0xcbf29ce484222325ull ^ (uint64_t)(half * 0x9e3779b97f4a7c15ull);
        const uint8_t *uid = account_user()->uid;
        for (int i = 0; i < 16; i++) h = (h ^ uid[i]) * 0x100000001b3ull;
        for (const char *p = "pseudo-device-id"; *p; p++) h = (h ^ (uint8_t)*p) * 0x100000001b3ull;
        memcpy(id + half * 8, &h, 8);
    }
    id[6] = (uint8_t)((id[6] & 0x0f) | 0x40);
    id[8] = (uint8_t)((id[8] & 0x3f) | 0x80);
    ipc_out(rs, id, sizeof id);
}

// Command 190 SendServerMaintenanceOverlayNotification(PosixTime start, PosixTime end): the application tells the
// system a server maintenance window to show in the HOME menu overlay (switchbrew: two PosixTime in, nothing out; the
// second may be 0). The overlay does not exist on this host: accepted, logged, nothing shown.
static void af_send_server_maintenance_overlay_notification(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    int64_t t[2] = {0, 0};
    if (!ipc_in(rq, t, 0, sizeof t)) {
        rs->result = R_INVALID_SIZE;
        return;
    }
    rt_log("appletOE: server maintenance notice from %lld to %lld (POSIX time) accepted, not shown", (long long)t[0],
           (long long)t[1]);
}

static const IpcCommand APPFUNCS_CMDS[] = {
    {1, "PopLaunchParameter", af_pop_launch_parameter},
    {21, "GetDesiredLanguage", af_get_desired_language},
    {22, "SetTerminateResult", af_set_terminate_result},
    {23, "GetDisplayVersion", af_get_display_version},
    {50, "GetPseudoDeviceId", af_get_pseudo_device_id},
    {130, "GetGpuErrorDetectedSystemEvent", af_get_gpu_error_detected_system_event},
    {190, "SendServerMaintenanceOverlayNotification", af_send_server_maintenance_overlay_notification},
    {210, "GetOperationModeChangedEvent (our name)", af_get_operation_mode_changed_event},
    {320, "GetScreenShotAndContinuousRecordingInitiallyEnabled (our name)", af_get_capture_initially_enabled},
    {321, "GetScreenSharingEnabled (our name)", af_get_screen_sharing_enabled},
};
static const IpcInterface APPFUNCS = {"nn::am::service::IApplicationFunctions", APPFUNCS_CMDS, COUNT(APPFUNCS_CMDS), 0,
                                      0, NULL};

// ---- IWindowController
// An application's applet resource user id is its process id (the id hid, vi and the other services key it by).
static void wc_get_aruid(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    (void)rq;
    uint64_t id = kern_process_id();
    IPC_OUT(rs, id);
}

static void wc_acquire_foreground_rights(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    (void)rq;
    (void)rs;   // the application already has them: it was launched in the foreground
}

static const IpcCommand WINDOW_CMDS[] = {
    {1, "GetAppletResourceUserId", wc_get_aruid},
    {10, "AcquireForegroundRights", wc_acquire_foreground_rights},
};
static const IpcInterface WINDOW = {"nn::am::service::IWindowController", WINDOW_CMDS, COUNT(WINDOW_CMDS), 0, 0, NULL};

// ---- IApplicationProxy
#define GETTER(fn, it)                                                                                                 \
    static void fn(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {                                          \
        (void)self;                                                                                                    \
        (void)rq;                                                                                                      \
        ipc_object_return(rs, child(&it));                                                                             \
    }
GETTER(ap_common_state_getter, CSG)
GETTER(ap_self_controller, SELF)
GETTER(ap_window_controller, WINDOW)
GETTER(ap_audio_controller, AUDIO)
GETTER(ap_display_controller, DISPLAY)
GETTER(ap_winding_controller, WINDING)
static void ap_library_applet_creator(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    (void)rq;
    ipc_object_return(rs, library_applet_creator_new());   // applet_library.c
}
GETTER(ap_application_functions, APPFUNCS)
GETTER(ap_debug_functions, DEBUGFUNCS)
GETTER(ap_graphics_scaling, GSCALING)
GETTER(ap_performance, PERF)

static const IpcCommand PROXY_CMDS[] = {
    {0, "GetCommonStateGetter", ap_common_state_getter},
    {1, "GetSelfController", ap_self_controller},
    {2, "GetWindowController", ap_window_controller},
    {3, "GetAudioController", ap_audio_controller},
    {4, "GetDisplayController", ap_display_controller},
    {10, "GetProcessWindingController", ap_winding_controller},
    {11, "GetLibraryAppletCreator", ap_library_applet_creator},
    {20, "GetApplicationFunctions", ap_application_functions},
    {40, "GetPerformanceFunctions", ap_performance},                      // Switch 2 (switchbrew)
    {60, "GetGraphicsScalingParametersFunctions", ap_graphics_scaling},   // Switch 2 (switchbrew)
    {1000, "GetDebugFunctions", ap_debug_functions},
};
static const IpcInterface PROXY = {"nn::am::service::IApplicationProxy", PROXY_CMDS, COUNT(PROXY_CMDS), 0, 0, NULL};

// ---- appletOE: IApplicationProxyService
static void oe_open_application_proxy(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    if (rq->ncopy != 1) {
        rs->result = R_INVALID_HANDLE;
        return;
    }
    plat_mutex_lock(&g_am.lock);
    am_init_once();
    plat_mutex_unlock(&g_am.lock);
    ipc_object_return(rs, child(&PROXY));
}

// OpenApplicationProxy2 (switchbrew): command 0 with a u32 before the reserved process-id word; same answer.
static void oe_open_application_proxy2(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    uint32_t v = 0;
    ipc_in(rq, &v, 0, 4);
    static int logged;
    if (!logged++) rt_log("appletOE: OpenApplicationProxy2 with u32 %#x", v);
    oe_open_application_proxy(self, rq, rs);
}

static const IpcCommand OE_CMDS[] = {
    {0, "OpenApplicationProxy", oe_open_application_proxy},
    {10, "OpenApplicationProxy2", oe_open_application_proxy2},
};
static const IpcInterface OE = {"appletOE (nn::am::service::IApplicationProxyService)", OE_CMDS, COUNT(OE_CMDS), 0, 0,
                                NULL};

IpcObject *applet_oe_new(void) { return ipc_object_new(&OE, NULL); }
