// The computer's gamepads, through SDL3's gamepad layer: the source side of the gamepad Adapter (pad_gamepad.c makes
// each one a Switch controller from the controller table). doc: docs/dev/reference/input.md#gamepads
//
// SDL3 is opened at run time (SDL3.dll beside the program on Windows, the system's libSDL3.so.0 on Linux), so a
// computer without it runs the game with the keyboard and the pad scripts. Every SDL call is made on one thread of
// this file ("gamepads"): SDL counts the thread that initialises it as its main thread, its start can take seconds
// (5 s measured on the test PC, input.md#gamepads) and open devices are read there every 2 ms into a
// reading per gamepad that hid's sampler takes under this file's lock. What the game asks of a gamepad (rumble, its
// player number) goes the other way, applied by the same thread. On Windows SDL finds devices on a thread of its own
// (SDL_HINT_JOYSTICK_THREAD's default), so no window of ours is involved. SDL's events are off: nothing pumps them.
//
// HD rumble (RenHDrum, Windows only) goes around this thread: the game's vibration values go to RenHDrum from hid's
// IPC threads, and RenHDrum's own threads write them to the controller.
//
// --list-controllers (pad_sdl_list) opens SDL on the calling thread instead, lists and closes.
#include "input.h"

#include <SDL3/SDL_error.h>
#include <SDL3/SDL_events.h>
#include <SDL3/SDL_gamepad.h>
#include <SDL3/SDL_guid.h>
#include <SDL3/SDL_hints.h>
#include <SDL3/SDL_init.h>
#include <SDL3/SDL_joystick.h>
#include <SDL3/SDL_power.h>
#include <SDL3/SDL_properties.h>
#include <SDL3/SDL_sensor.h>
#include <SDL3/SDL_stdinc.h>
#include <SDL3/SDL_version.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "base/cfg_hooks.h"
#include "base/cpu_account.h"
#include "base/log.h"
#include "dispatch.h"
#include "npad.h"
#include "pad_gamepad.h"
#include "pad_hd.h"
#include "hit_triggers.h"
#include "pad_hd_page.h"
#include "pad_hd_volume.h"
#include "pad_map.h"
#include "pad_speaker.h"
#include "pad_switch2.h"
#include "platform/platform.h"

#if MTF_RENHDRUM
#include "renhdrum_recomp_bridge.h"
#endif

// pad_map.h numbers buttons and types as SDL does
#define SAME(a, b) ((int)(a) == (int)(b))
_Static_assert(SAME(GP_SOUTH, SDL_GAMEPAD_BUTTON_SOUTH) && SAME(GP_MISC1, SDL_GAMEPAD_BUTTON_MISC1) &&
                   SAME(GP_RIGHT_PADDLE1, SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1) &&
                   SAME(GP_LEFT_PADDLE2, SDL_GAMEPAD_BUTTON_LEFT_PADDLE2) &&
                   SAME(GP_TOUCHPAD, SDL_GAMEPAD_BUTTON_TOUCHPAD),
               "pad_map.h's buttons are SDL's");
_Static_assert(SAME(GP_TYPE_XBOX360, SDL_GAMEPAD_TYPE_XBOX360) && SAME(GP_TYPE_PS5, SDL_GAMEPAD_TYPE_PS5) &&
                   SAME(GP_TYPE_JOYCON_PAIR, SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR) &&
                   SAME(GP_TYPE_STEAM, SDL_GAMEPAD_TYPE_STEAM) && SAME(GP_TYPES, SDL_GAMEPAD_TYPE_COUNT),
               "pad_map.h's types are SDL's");

#define SDL_FNS(X)                                                                                                     \
    X(SDL_GetVersion) X(SDL_GetError) X(SDL_SetHint) X(SDL_InitSubSystem) X(SDL_FlushEvents) X(SDL_free)              \
    X(SDL_SetGamepadEventsEnabled) X(SDL_SetJoystickEventsEnabled) X(SDL_UpdateGamepads) X(SDL_GetGamepads)            \
    X(SDL_GetJoysticks) X(SDL_IsGamepad) X(SDL_IsJoystickVirtual) X(SDL_GetJoystickNameForID)                          \
    X(SDL_GetJoystickGUIDForID) X(SDL_GetJoystickVendorForID) X(SDL_GetJoystickProductForID) X(SDL_GUIDToString)       \
    X(SDL_OpenJoystick) X(SDL_CloseJoystick) X(SDL_GetNumJoystickButtons) X(SDL_GetNumJoystickAxes)                    \
    X(SDL_GetNumJoystickHats) X(SDL_AddGamepadMapping) X(SDL_AddGamepadMappingsFromFile) X(SDL_OpenGamepad)            \
    X(SDL_CloseGamepad) X(SDL_GamepadConnected) X(SDL_GetGamepadName) X(SDL_GetGamepadVendor)                          \
    X(SDL_GetGamepadProduct) X(SDL_GetGamepadType) X(SDL_GetGamepadButtonLabel) X(SDL_GetGamepadButton)                \
    X(SDL_GetGamepadAxis) X(SDL_GamepadHasSensor) X(SDL_SetGamepadSensorEnabled) X(SDL_GetGamepadSensorData)           \
    X(SDL_RumbleGamepad) X(SDL_SetGamepadPlayerIndex) X(SDL_GetGamepadPowerInfo) X(SDL_GetGamepadConnectionState)      \
    X(SDL_GetGamepadProperties) X(SDL_GetBooleanProperty) X(SDL_GetGamepadSerial) X(SDL_GetGamepadPath)            \
    X(SDL_GetGamepadSteamHandle) X(SDL_GetGamepadID) X(SDL_SendGamepadEffect)

static struct {
    void *lib;
#define X(f) __typeof__(f) *f;
    SDL_FNS(X)
#undef X
} sdl;

// Every SDL call goes through SD(function, arguments...), which times it: SDL can hold this thread for seconds (listing
// devices, a driver that does not answer), and the log then says which call and for how long, once a second for each.
// TIMED does the same for the calls into RenHDrum's bridge, which call SDL. The clock costs some 50 ns a call.
// doc: docs/dev/reference/input.md#slow-sdl-calls
typedef struct { const char *what; uint64_t t0; } Timed;
static void timed_end(Timed *t) {
    static GpSlow slow;   // SDL's one thread: "gamepads", or --list-controllers' main thread
    uint64_t now = plat_now_ns();
    uint32_t unsaid = 0;
    if (now - t->t0 < GP_SLOW_NS || !gp_slow(&slow, t->what, now - t->t0, now, &unsaid)) return;
    char more[48] = "";
    if (unsaid) snprintf(more, sizeof more, " (%u more since the last line)", unsaid);
    rt_log("input: slow: %s took %.1f ms%s", t->what, (double)(now - t->t0) / 1e6, more);
}
#define TIMED(name, ...) \
    ({ __attribute__((cleanup(timed_end))) Timed timed_ = {name, plat_now_ns()}; __VA_ARGS__; })
#define SD(f, ...) TIMED(#f, sdl.f(__VA_ARGS__))

// One gamepad SDL has open: made, read and closed by the gamepads thread; the fields under g.lock are what hid's
// sampler takes and asks (the device's GpSource calls, made with npad.c's lock held: lock order npad, then this).
typedef struct Slot {
    SDL_JoystickID id;
    SDL_Gamepad *pad;
    PadDevice *dev;
    int sensors;        // its motion sensors are read: 0, 1, 2 (a Joy-Con pair's own: ACCEL_L / GYRO_L, _R)
    int hd;             // its family has a RenHDrum engine: pad_hd.c may give it to RenHDrum
    int volume;         // its Windows volume is asked for (pad_hd_volume.h): a wired DualSense RenHDrum plays
    struct Slot *next;
    // under g.lock
    GpSamples samples;
    uint16_t rumble[2];
    uint32_t rumble_ms;
    int rumble_new, player, player_new;
} Slot;

#define MAX_TRIED 32
#define MAX_OPEN 16
static struct {
    PlatMutex lock;   // the slots' fields marked so
    PlatThread *thread;
    int stop, done;   // atomic: shutdown may be requested by a crash handler
    PlatMutex idle_lock;
    PlatCond idle;
    int state;   // 0 not tried, 1 running, -1 not available
    int closed;  // the gamepads quiet() closed at exit
    GpFace face;
    Slot *slots;
    uint64_t up_ns, next_scan_ns, next_flush_ns;
    int settled;                         // the player options were settled (npad_choices_settle)
    SDL_JoystickID failed[MAX_TRIED];   // gamepads that would not open (said once each)
    int nfailed;
    char tried[MAX_TRIED][40];          // joysticks without a mapping that were looked at (by GUID)
    int ntried;
    int rh_loaded;                       // RenHDrum's library is up
    // under g.lock: the gamepads open now, for the settings menu's controllers list (cfg_hooks.h CFG_LIST_CONTROLLERS)
    struct {
        char id[PAD_ID_MAX], name[96];
    } listed[MAX_OPEN];
    int nlisted;
    GpAsk ask;    // input-on-read: the game's reads ask for a reading (src_ask), this thread answers
    int open;     // atomic: a gamepad is open, there is something to ask for
} g = {.lock = PLAT_MUTEX_INIT};

#define POLL_NS 2000000ull       // SDL is read every 2 ms (hid samples every 4)
#define SCAN_NS 50000000ull      // a gamepad that connects is a player within 50 ms
#define FLUSH_NS 1000000000ull   // SDL events nobody reads (audio devices RenHDrum opens) are dropped every second
// The gamepads present at the start are those found within 1 s of SDL being up (an assumption: input.md#known-problems)
#define SETTLE_NS 1000000000ull

// ---- RenHDrum's host hooks (the bridge calls these: integrations/recomp-c/README.md)
#if MTF_RENHDRUM
void hos_log(const char *fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    rt_log("%s", buf);
}
int64_t hos_now_ns(void) { return (int64_t)plat_now_ns(); }
// One reference a subsystem for the whole run. The bridge asks for SDL's audio at every try to open a DualSense's audio
// device, and SDL counts its callers in 8 bits: after 256 tries the count wrapped and the next one started its audio over.
// doc: docs/dev/reference/input.md#hd-rumble   (the finding is mkw-recomp's, MIT, 46427e38)
int hos_sdl_init(uint32_t subsystems) {
    static uint32_t held;   // this thread alone calls it, as the rest of the bridge
    uint32_t want = subsystems & ~held;
    if (want && !SD(SDL_InitSubSystem, want)) return 0;
    held |= want;
    return 1;
}

// How long the bridge keeps its caller, which holds npad.c's lock (hid's threads read the controllers under it): two
// clock reads a value, reported at the end. Atomics: hid's IPC threads and this one call it.
// doc: docs/dev/reference/input.md#hd-rumble
#define VIB_SLOW_NS 1000000ull
static struct {
    uint64_t values, slow, worst_ns;
} g_vib;
static void hd_vibrate(void *ctx, int side, const PadVibration *v) {
    SDL_Gamepad *pad = __atomic_load_n(&((Slot *)ctx)->pad, __ATOMIC_ACQUIRE);
    if (!pad) return;   // closed at exit (quiet): to the bridge no pad means every pad
    uint64_t t0 = plat_now_ns();
    if (!rh_vibration_for(pad, side, v->amp_low, v->freq_low, v->amp_high, v->freq_high)) pad_hd_dropped();
    uint64_t ns = plat_now_ns() - t0, worst = __atomic_load_n(&g_vib.worst_ns, __ATOMIC_RELAXED);
    __atomic_fetch_add(&g_vib.values, 1, __ATOMIC_RELAXED);
    if (ns > VIB_SLOW_NS) __atomic_fetch_add(&g_vib.slow, 1, __ATOMIC_RELAXED);
    while (ns > worst && !__atomic_compare_exchange_n(&g_vib.worst_ns, &worst, ns, 0, __ATOMIC_RELAXED,
                                                      __ATOMIC_RELAXED)) {}
}
static void vib_report(void) {
    uint64_t n = __atomic_load_n(&g_vib.values, __ATOMIC_RELAXED);
    if (!n) return;
    rt_log("input: RenHDrum took %llu vibration values, the slowest call %.2f ms, %llu over 1 ms",
           (unsigned long long)n, (double)__atomic_load_n(&g_vib.worst_ns, __ATOMIC_RELAXED) / 1e6,
           (unsigned long long)__atomic_load_n(&g_vib.slow, __ATOMIC_RELAXED));
}

// The bridge behind pad_hd.c's routing, on this thread (rh_attach and rh_detach call SDL); `pad` is our Slot.
static int playing(Slot *s, int on) {   // the volume follows whether RenHDrum plays a wired DualSense
    int want = on && SD(SDL_GetGamepadType, s->pad) == SDL_GAMEPAD_TYPE_PS5 &&
               SD(SDL_GetGamepadConnectionState, s->pad) == SDL_JOYSTICK_CONNECTION_WIRED;
    if (want && !s->volume) pad_hd_volume_start(NULL);
    if (!want && s->volume) pad_hd_volume_stop();
    s->volume = want;
    return on;
}
static int bridge_attach(void *ctx, void *pad) {
    (void)ctx;
    Slot *s = pad;
    rh_attach(s->pad);
    return playing(s, rh_is_active(s->pad));
}
static void bridge_detach(void *ctx, void *pad) {
    (void)ctx;
    rh_detach(((Slot *)pad)->pad);
    playing(pad, 0);   // after the bridge's last sound
}
static void bridge_enable(void *ctx, int on) {
    (void)ctx;
    rh_set_enabled(on);
}
static int bridge_active(void *ctx, void *pad) {
    (void)ctx;
    return playing(pad, rh_is_active(((Slot *)pad)->pad));
}

// ---- RenHDrum's own options behind HD rumble's page (pad_hd_page.c): the bridge's rh_option_* calls, its status
// line, and the test pattern renhdrum.dll exports (the bridge does not pass that one on: looked up in the library the
// bridge loaded, beside the program)
static int (*g_demo)(int32_t, uint32_t, RenHdSideSample *, RenHdSideSample *);

static int opt_count(void *ctx) {
    (void)ctx;
    return rh_option_count();
}
static int opt_at(void *ctx, int i, HdOption *out) {
    (void)ctx;
    const RenHdcOption *o = rh_option_at(i);
    if (!o || !o->key) return 0;
    *out = (HdOption){o->key, o->label ? o->label : o->key, o->help ? o->help : "", o->choices ? o->choices : "",
                      o->kind, o->min, o->max, o->step, o->def, o->devices, o->tier, o->link, o->requires_row,
                      o->flags};
    return 1;
}
static int opt_get(void *ctx, const char *key, int *v) {
    (void)ctx;
    return rh_option_get(key, v) == RENHDRUM_OK;
}
static int opt_set(void *ctx, const char *key, int v) {
    (void)ctx;
    return rh_option_set(key, v) == RENHDRUM_OK;
}
// rh_option_reset turns the bridge's master switch on: ours is put back (the switches are the host's, pad_hd.c)
static void opt_reset(void *ctx) {
    (void)ctx;
    rh_option_reset();
    rh_set_enabled(pad_hd_on());
}
static void opt_status(void *ctx, char *out, size_t cap) {
    (void)ctx;
    snprintf(out, cap, "%s", rh_status_line());
}
static int opt_demo(void *ctx, uint32_t t_ms, PadVibration *l, PadVibration *r) {
    (void)ctx;
    RenHdSideSample a, b;
    int running = g_demo(RENHDRUM_DEMO_QUICK_PING, t_ms, &a, &b) == 1;
    *l = (PadVibration){a.amp_low, a.freq_low, a.amp_high, a.freq_high};
    *r = (PadVibration){b.amp_low, b.freq_low, b.amp_high, b.freq_high};
    return running;
}

// The test vibration's pulse on L2/R2, on a DualSense with HD Haptics+ on and only on a trigger held then
static void opt_test(void *ctx) {
    (void)ctx;
    rh_trigger_test_start();
}

// Whether the player has a renhdrum.ini, asked before the library loads (the bridge keeps it beside the program).
static int settings_file_there(void) {
    char path[1024];
    return !plat_exe_dir(path, sizeof path - 16) || plat_file_exists(strcat(path, "\\renhdrum.ini"));
}

static void start_page(int fresh) {
    char path[1024];
    void *lib = plat_exe_dir(path, sizeof path - 16) ? (strcat(path, "\\renhdrum.dll"), plat_lib_open(path)) : NULL;
    uint32_t (*version)(void) = lib ? (uint32_t(*)(void))plat_lib_sym(lib, "renhdrum_version") : NULL;
    g_demo = lib ? (__typeof__(g_demo))plat_lib_sym(lib, "renhdrum_demo_sample") : NULL;
    pad_hd_page_start(&(HdOptionsSource){.count = opt_count, .at = opt_at, .get = opt_get, .set = opt_set,
                                         .reset = opt_reset, .status = opt_status,
                                         .demo = g_demo ? opt_demo : NULL, .test = opt_test,
                                         .version = version ? version() : 0, .fresh = fresh});
}
#endif

// ---- the triggers' effects behind hit_triggers.c: SDL's driver writes them by cable and by Bluetooth. RenHDrum's
// bridge stops its own output on a trigger the host owns; its haptics and its speaker go on.
static int trigger_send(void *ctx, void *pad, const uint8_t report[TRIGGER_REPORT]) {
    (void)ctx;
    SDL_Gamepad *p = ((Slot *)pad)->pad;
    return p && SD(SDL_SendGamepadEffect, p, report, TRIGGER_REPORT);
}
static void trigger_own(void *ctx, int on) {
    (void)ctx;
    rt_log("input: the triggers are %s", on ? "the match's (hit-triggers)" : "RenHDrum's own again");
#if MTF_RENHDRUM
    if (g.rh_loaded) rh_trigger_external(0, on), rh_trigger_external(1, on);
#endif
}

// ---- the hits' sounds on the controller's speaker behind pad_speaker.c: RenHDrum mixes them with the vibration
#if MTF_RENHDRUM
// ours, added to the bridge by tools/build/renhdrum-speaker-pad.patch
int rh_game_audio_push_for(void *pad, uint32_t voice_id, int cls, const float *pcm, size_t frames, int channels,
                           int rate);
static int speaker_play(void *ctx, void *pad, uint32_t voice, const float *pcm, int frames, int rate) {
    (void)ctx;
    Slot *s = pad;
    if (s->volume && pad_hd_volume_own()) return 0;   // Windows plays the whole game on it already
    return rh_game_audio_push_for(s->pad, voice, RENHDRUM_SND_HIT, pcm, (size_t)frames, 1, rate);
}
static const char *speaker_quiet(void *ctx) {
    (void)ctx;
    int v = 0;
    if (!g.rh_loaded || !pad_hd_on()) return "still: HD rumble is off";
    return rh_option_get("dualsense_hd_haptics", &v) == RENHDRUM_OK && v ? NULL : "still: HD Haptics+ is off";
}
static const SpeakerSink SPEAKER = {.play = speaker_play, .quiet = speaker_quiet};
#else
static int speaker_play(void *ctx, void *pad, uint32_t voice, const float *pcm, int frames, int rate) {
    return (void)ctx, (void)pad, (void)voice, (void)pcm, (void)frames, (void)rate, 0;
}
static const SpeakerSink SPEAKER = {.play = speaker_play};
#endif

// ---- a gamepad's readings
static int16_t axis(SDL_Gamepad *p, SDL_GamepadAxis a) { return SD(SDL_GetGamepadAxis, p, a); }
static int32_t up(int16_t v) { return v == -32768 ? 32767 : -v; }   // SDL's y axes grow downward

static void read_sensor(SDL_Gamepad *p, SDL_SensorType accel, SDL_SensorType gyro, int k, GpReading *r) {
    if (SD(SDL_GetGamepadSensorData, p, accel, r->accel[k], 3) && SD(SDL_GetGamepadSensorData, p, gyro, r->gyro[k], 3))
        r->motion_valid |= 1 << k;
}

static int battery_percent(SDL_Gamepad *p, int *charging) {
    int percent = -1;
    SDL_PowerState ps = SD(SDL_GetGamepadPowerInfo, p, &percent);
    if (charging) *charging = ps == SDL_POWERSTATE_CHARGING;
    return ps == SDL_POWERSTATE_ON_BATTERY || ps == SDL_POWERSTATE_CHARGING || ps == SDL_POWERSTATE_CHARGED ? percent
                                                                                                           : -1;
}

// What the gamepad shows now (on the gamepads thread, no lock held).
static void read_now(Slot *s, GpReading *r) {
    SDL_Gamepad *p = s->pad;
    *r = (GpReading){.battery_percent = -1};
    r->connected = SD(SDL_GamepadConnected, p);
    if (!r->connected) return;
    r->battery_percent = battery_percent(p, &r->charging);
    r->wired = SD(SDL_GetGamepadConnectionState, p) == SDL_JOYSTICK_CONNECTION_WIRED;
    if (!plat_input_focused()) return;   // another program has the focus: nothing held, nothing turning
    for (int b = 0; b < GP_BUTTONS; b++)
        if (SD(SDL_GetGamepadButton, p, (SDL_GamepadButton)b)) r->raw.buttons |= 1u << b;
    r->raw.lx = axis(p, SDL_GAMEPAD_AXIS_LEFTX), r->raw.ly = up(axis(p, SDL_GAMEPAD_AXIS_LEFTY));
    r->raw.rx = axis(p, SDL_GAMEPAD_AXIS_RIGHTX), r->raw.ry = up(axis(p, SDL_GAMEPAD_AXIS_RIGHTY));
    r->raw.lt = axis(p, SDL_GAMEPAD_AXIS_LEFT_TRIGGER), r->raw.rt = axis(p, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER);
    if (r->raw.lt < 0) r->raw.lt = 0;
    if (r->raw.rt < 0) r->raw.rt = 0;
    if (s->sensors == 2) {
        read_sensor(p, SDL_SENSOR_ACCEL_L, SDL_SENSOR_GYRO_L, 0, r);
        read_sensor(p, SDL_SENSOR_ACCEL_R, SDL_SENSOR_GYRO_R, 1, r);
    } else if (s->sensors == 1) {
        read_sensor(p, SDL_SENSOR_ACCEL, SDL_SENSOR_GYRO, 0, r);
    }
}

// The GpSource calls (hid's sampler, npad.c's lock held): the last reading; requests for the gamepads thread.
static void src_read(void *ctx, GpReading *r) {
    Slot *s = ctx;
    plat_mutex_lock(&g.lock);
    gp_samples_read(&s->samples, r, plat_input_session());
    plat_mutex_unlock(&g.lock);
}
static void src_rumble(void *ctx, uint16_t low, uint16_t high, uint32_t ms) {
    Slot *s = ctx;
    plat_mutex_lock(&g.lock);
    s->rumble[0] = low, s->rumble[1] = high, s->rumble_ms = ms, s->rumble_new = 1;
    plat_mutex_unlock(&g.lock);
}
static void src_lights(void *ctx, int player) {
    Slot *s = ctx;
    plat_mutex_lock(&g.lock);
    s->player = player, s->player_new = 1;
    plat_mutex_unlock(&g.lock);
}

// One gamepad's round on the gamepads thread: its reading for hid, then what hid asked of it. The player number 1..8
// is SDL's player index 0..7 (player lights, a light bar's colour); 0 none (-1).
static void poll_slot(Slot *s) {
    GpReading r;
    uint64_t session = plat_input_session();
    read_now(s, &r);
    plat_mutex_lock(&g.lock);
    gp_samples_publish(&s->samples, &r, session);
    int rumble = s->rumble_new, lights = s->player_new, player = s->player;
    uint16_t low = s->rumble[0], high = s->rumble[1];
    uint32_t ms = s->rumble_ms;
    s->rumble_new = s->player_new = 0;
    plat_mutex_unlock(&g.lock);
    if (rumble) SD(SDL_RumbleGamepad, s->pad, low, high, ms);
    if (lights) SD(SDL_SetGamepadPlayerIndex, s->pad, player - 1);
}

// npad.c's ask, on the game's thread (input-on-read): a reading of every gamepad as of now, within gp_ask's bound. No
// SDL call is made here and no lock is held that this file's thread keeps across one.
static void ask_wake(void) {
    plat_mutex_lock(&g.idle_lock);
    plat_cond_signal(&g.idle);
    plat_mutex_unlock(&g.idle_lock);
}
static void src_ask(void) {
    if (__atomic_load_n(&g.open, __ATOMIC_ACQUIRE)) gp_ask(&g.ask, ask_wake);
}

// Every open gamepad's round, SDL's state having been brought up to date at now for the asks up to `want`.
static void poll_slots(uint64_t want, uint64_t now) {
    for (Slot *s = g.slots; s; s = s->next) poll_slot(s);
    uint64_t late = gp_answer(&g.ask, want, now);
    static int said;
    if (late && said++ < 64)
        rt_log("input: the gamepads were not read for %.1f ms after the game asked: it went on with the last reading",
               (double)late / 1e6);
}

// ---- what a gamepad is
static int enable_sensors(SDL_Gamepad *p, SDL_SensorType accel, SDL_SensorType gyro) {
    return SD(SDL_GamepadHasSensor, p, accel) && SD(SDL_GamepadHasSensor, p, gyro) &&
           SD(SDL_SetGamepadSensorEnabled, p, accel, true) && SD(SDL_SetGamepadSensorEnabled, p, gyro, true);
}

static char label_letter(SDL_GamepadButtonLabel l) {
    return l == SDL_GAMEPAD_BUTTON_LABEL_A ? 'A' : l == SDL_GAMEPAD_BUTTON_LABEL_B ? 'B' :
           l == SDL_GAMEPAD_BUTTON_LABEL_X ? 'X' : l == SDL_GAMEPAD_BUTTON_LABEL_Y ? 'Y' : 0;
}

// An open gamepad as SDL reports it: its description (sensors enabled where it has an accelerometer and a gyro both; a
// Joy-Con pair's each Joy-Con's) and its row of the controller table.
static const GpFamily *describe(SDL_Gamepad *p, GpDesc *d) {
    SDL_GamepadType type = SD(SDL_GetGamepadType, p);
    *d = (GpDesc){.name = SD(SDL_GetGamepadName, p), .vendor = SD(SDL_GetGamepadVendor, p),
                  .product = SD(SDL_GetGamepadProduct, p),
                  .type = type > SDL_GAMEPAD_TYPE_UNKNOWN && type < SDL_GAMEPAD_TYPE_COUNT ? (GpType)type
                                                                                           : GP_TYPE_UNKNOWN};
    for (int b = 0; b < 4; b++) d->labels[b] = label_letter(SD(SDL_GetGamepadButtonLabel, p, (SDL_GamepadButton)b));
    const GpFamily *f = pad_map_family_of(d);
    if (f->kind == PAD_KIND_JOY_PAIR && enable_sensors(p, SDL_SENSOR_ACCEL_L, SDL_SENSOR_GYRO_L) &&
        enable_sensors(p, SDL_SENSOR_ACCEL_R, SDL_SENSOR_GYRO_R))
        d->sensors = 2;
    else if (enable_sensors(p, SDL_SENSOR_ACCEL, SDL_SENSOR_GYRO))
        d->sensors = 1;
    SDL_PropertiesID props = SD(SDL_GetGamepadProperties, p);
    d->rumble = SD(SDL_GetBooleanProperty, props, SDL_PROP_GAMEPAD_CAP_RUMBLE_BOOLEAN, false);
    d->player_lights = SD(SDL_GetBooleanProperty, props, SDL_PROP_GAMEPAD_CAP_PLAYER_LED_BOOLEAN, false) ||
                       SD(SDL_GetBooleanProperty, props, SDL_PROP_GAMEPAD_CAP_RGB_LED_BOOLEAN, false);
    // Steam Input's virtual gamepad (a Steam handle) and SDL's own virtual joysticks stand for a real controller.
    // SDL 3.4.22 already shows only one of the two (docs/research/controls-plano-14.md): this keeps RenHDrum off it.
    d->stand_in = SD(SDL_GetGamepadSteamHandle, p) != 0 || SD(SDL_IsJoystickVirtual, SD(SDL_GetGamepadID, p));
    return f;
}

// Its identity (pad_map_identity, input.md#controller-identity): from its serial number or a stable path, or the lowest
// rank no controller in `taken` has; the same identity twice (one controller listed twice, through two connections)
// gets ".2", ".3"..
static void identify(SDL_Gamepad *p, const GpDesc *d, char taken[][PAD_ID_MAX], int ntaken, char *out, size_t cap) {
    const char *serial = SD(SDL_GetGamepadSerial, p), *path = SD(SDL_GetGamepadPath, p);
    int ranked = !(serial && serial[0]) && !pad_map_path_stable(path);
    char base[PAD_ID_MAX];
    pad_map_identity(d->vendor, d->product, serial, path, 1, base, sizeof base);
    for (int k = 1; k < 100; k++) {
        if (ranked) pad_map_identity(d->vendor, d->product, NULL, NULL, k, out, cap);
        else if (k == 1) snprintf(out, cap, "%s", base);
        else snprintf(out, cap, "%.*s.%d", PAD_ID_MAX - 4, base, k);
        int used = 0;
        for (int t = 0; t < ntaken && !used; t++) used = !strcmp(taken[t], out);
        if (!used) return;
    }
}

static const char *kind_text(PadKind k) {
    return k == PAD_KIND_FULL ? "a Pro Controller" : k == PAD_KIND_JOY_PAIR ? "a Joy-Con pair" :
           k == PAD_KIND_JOY_LEFT ? "a left Joy-Con" : "a right Joy-Con";
}

// ---- finding and opening gamepads (the gamepads thread)
static int was_failed(SDL_JoystickID id) {
    for (int i = 0; i < g.nfailed; i++)
        if (g.failed[i] == id) return 1;
    return 0;
}

static void say_unopened(SDL_JoystickID id) {
    // the console's answer for a controller that cannot be used: it is not connected
    rt_say("input: %s (%04x:%04x) cannot be opened (%s): it is not a controller for the game",
           SD(SDL_GetJoystickNameForID, id) ? SD(SDL_GetJoystickNameForID, id) : "a gamepad",
           SD(SDL_GetJoystickVendorForID, id), SD(SDL_GetJoystickProductForID, id), SD(SDL_GetError));
}

// ---- the settings' view of the gamepads: is one connected, which ones (docs/dev/reference/settings.md#appliers-and-
// capabilities). Kept under g.lock by the gamepads thread; read by the menu's thread.
static void listed_update(void) {
    plat_mutex_lock(&g.lock);
    g.nlisted = 0;
    for (Slot *o = g.slots; o && g.nlisted < MAX_OPEN; o = o->next, g.nlisted++) {
        snprintf(g.listed[g.nlisted].id, sizeof g.listed[0].id, "%s", o->dev->id);
        snprintf(g.listed[g.nlisted].name, sizeof g.listed[0].name, "%s", o->dev->name);
    }
    plat_mutex_unlock(&g.lock);
}

static void listed_remove(Slot *s) {
    plat_mutex_lock(&g.lock);
    for (int i = 0; i < g.nlisted; i++)
        if (!strcmp(g.listed[i].id, s->dev->id)) {
            memmove(&g.listed[i], &g.listed[i + 1], sizeof g.listed[0] * (size_t)(g.nlisted - i - 1));
            g.nlisted--;
            break;
        }
    plat_mutex_unlock(&g.lock);
}

static int cap_gamepad(void *ctx) {
    (void)ctx;
    plat_mutex_lock(&g.lock);
    int n = g.nlisted;
    plat_mutex_unlock(&g.lock);
    return n > 0 || switch2_listed(0, NULL, 0, NULL, 0);
}

static int cap_hd_rumble(void *ctx) {   // RenHDrum's library is up (this build has its bridge, renhdrum.dll loaded)
    (void)ctx;
    return __atomic_load_n(&g.rh_loaded, __ATOMIC_ACQUIRE);
}

static int list_controllers(void *ctx, int i, char *value, size_t vcap, char *name, size_t ncap) {
    (void)ctx;
    plat_mutex_lock(&g.lock);
    int n = g.nlisted, ok = i >= 0 && i < n;
    if (ok) snprintf(value, vcap, "%s", g.listed[i].id), snprintf(name, ncap, "%s", g.listed[i].name);
    plat_mutex_unlock(&g.lock);
    return ok || (i >= n && switch2_listed(i - n, value, vcap, name, ncap));   // then those by Bluetooth
}

static void open_gamepad(SDL_JoystickID id) {
    SDL_Gamepad *p = SD(SDL_OpenGamepad, id);
    if (!p) {
        say_unopened(id);
        if (g.nfailed < MAX_TRIED) g.failed[g.nfailed++] = id;
        return;
    }
    Slot *s = calloc(1, sizeof *s);
    if (!s) rt_fatal("input: out of memory");
    s->id = id, s->pad = p;
    GpDesc d;
    const GpFamily *f = describe(p, &d);
    s->sensors = d.sensors;
    char taken[MAX_OPEN][PAD_ID_MAX], ident[PAD_ID_MAX];
    int nt = 0;
    for (Slot *o = g.slots; o && nt < MAX_OPEN; o = o->next) snprintf(taken[nt++], PAD_ID_MAX, "%s", o->dev->id);
    identify(p, &d, taken, nt, ident, sizeof ident);
    d.id = ident;
    GpSource src = {.ctx = s, .read = src_read, .rumble = src_rumble, .lights = src_lights};
#if MTF_RENHDRUM
    // RenHDrum has an engine for its family: it may play it, while a player holds it (pad_hd.c)
    if (pad_map_hd_engine(&d) && g.rh_loaded) src.hd = hd_vibrate, s->hd = 1;
    if (d.stand_in) rt_log("input: %s is a virtual gamepad (Steam Input's, or SDL's): no HD rumble on it", d.name);
#endif
    GpReading initial;
    uint64_t session = plat_input_session();
    read_now(s, &initial);   // connected from its first sample
    gp_samples_publish(&s->samples, &initial, session);
    s->dev = pad_gamepad_new(&d, &src, g.face);
    rt_log("input: %s [%s]: style of %s, %s, %s, %s", s->dev->name, s->dev->id, kind_text(f->kind),
           d.sensors ? "motion sensors" : "no motion sensor",
           s->dev->vibration == PAD_VIB_HD ? "HD rumble (RenHDrum), else rumble" :
           s->dev->vibration == PAD_VIB_RUMBLE ? "rumble" : "no vibration",
           s->dev->set_player ? "player lights" : "no player lights");
    s->next = g.slots, g.slots = s;
    npad_device_add(s->dev, NPAD_JOIN_OWN);
    if (s->hd) pad_hd_add(s->dev, s);
    if (pad_map_hd_engine(&d) == HD_DUALSENSE) hit_triggers_add(s->dev, s), pad_speaker_add(s->dev, s);
    listed_update();
}

static void close_slot(Slot *s) {
    npad_device_remove(s->dev);   // hid's sampler no longer calls it once this returns
    listed_remove(s);
    hit_triggers_remove(s->dev), pad_speaker_remove(s->dev);
    if (s->hd) pad_hd_remove(s->dev);   // RenHDrum lets it go if it played it
    SD(SDL_CloseGamepad, s->pad);
    pad_gamepad_free(s->dev);
    free(s);
}

// A joystick SDL has no mapping for gets the fallback one (pad_map_fallback), said in the log with its GUID so the
// player can put a corrected line in the gamepad-mappings file.
static void map_unknown_joysticks(void) {
    int n = 0;
    SDL_JoystickID *ids = SD(SDL_GetJoysticks, &n);
    for (int i = 0; ids && i < n; i++) {
        if (SD(SDL_IsGamepad, ids[i]) || SD(SDL_IsJoystickVirtual, ids[i])) continue;
        char guid[40];
        SD(SDL_GUIDToString, SD(SDL_GetJoystickGUIDForID, ids[i]), guid, sizeof guid);
        int seen = 0;
        for (int k = 0; k < g.ntried && !seen; k++) seen = !strcmp(g.tried[k], guid);
        if (seen || g.ntried == MAX_TRIED) continue;
        snprintf(g.tried[g.ntried++], sizeof g.tried[0], "%s", guid);
        SDL_Joystick *j = SD(SDL_OpenJoystick, ids[i]);
        if (!j) continue;
        int nb = SD(SDL_GetNumJoystickButtons, j), na = SD(SDL_GetNumJoystickAxes, j),
            nh = SD(SDL_GetNumJoystickHats, j);
        SD(SDL_CloseJoystick, j);
        const char *name = SD(SDL_GetJoystickNameForID, ids[i]);
        char m[512];
        if (!pad_map_fallback(guid, name ? name : "joystick", nb, na, nh, m, sizeof m)) {
            rt_log("input: %s (%s): %d buttons, %d axes: not a gamepad, left alone", name ? name : "a joystick", guid,
                   nb, na);
            continue;
        }
        if (SD(SDL_AddGamepadMapping, m) < 0) {
            rt_say("input: the fallback mapping of %s was refused (%s)", guid, SD(SDL_GetError));
            continue;
        }
        rt_say("input: %s has no mapping in SDL's database: it gets the fallback one; if its buttons are wrong, put a "
               "corrected copy of this line in the gamepad-mappings file (docs/user/controllers.md#other-gamepads): %s",
               name ? name : "a joystick", m);
    }
    SD(SDL_free, ids);
}

static void scan(void) {
    map_unknown_joysticks();
    int n = 0;
    SDL_JoystickID *ids = SD(SDL_GetGamepads, &n);
    for (Slot **pp = &g.slots; *pp;) {   // gone: no longer listed, or listed but disconnected
        Slot *s = *pp;
        int listed = 0;
        for (int i = 0; ids && i < n && !listed; i++) listed = ids[i] == s->id;
        if (listed && SD(SDL_GamepadConnected, s->pad)) {
            pp = &s->next;
            continue;
        }
        *pp = s->next;
        close_slot(s);
    }
    for (int i = 0; ids && i < n; i++) {
        int open = 0, count = 0;
        for (Slot *s = g.slots; s; s = s->next) open |= s->id == ids[i], count++;
        if (!open && !was_failed(ids[i]) && count < MAX_OPEN) open_gamepad(ids[i]);
    }
    SD(SDL_free, ids);
}

static void list_joysticks(void) {
    int n = 0;
    SDL_JoystickID *ids = SD(SDL_GetJoysticks, &n);
    rt_log("input: SDL sees %d joystick%s", n, n == 1 ? "" : "s");
    for (int i = 0; ids && i < n; i++) {
        char guid[40];
        SD(SDL_GUIDToString, SD(SDL_GetJoystickGUIDForID, ids[i]), guid, sizeof guid);
        const char *name = SD(SDL_GetJoystickNameForID, ids[i]);
        rt_log("input:   %s, %04x:%04x, GUID %s%s%s", name ? name : "(no name)", SD(SDL_GetJoystickVendorForID, ids[i]),
               SD(SDL_GetJoystickProductForID, ids[i]), guid,
               SD(SDL_IsGamepad, ids[i]) ? ", a gamepad" : ", no mapping",
               SD(SDL_IsJoystickVirtual, ids[i]) ? ", virtual" : "");
    }
    SD(SDL_free, ids);
}

// ---- start
// The time of each step of SDL's start, for one line of the log: it took 5.1 s in 4 of 11 runs and nothing said where.
static struct { char text[400]; uint64_t last; } up_steps;
static void up_step(const char *name) {
    uint64_t now = plat_now_ns();
    if (name) {
        size_t n = strlen(up_steps.text);
        snprintf(up_steps.text + n, sizeof up_steps.text - n, "%s%s %.1f ms", n ? ", " : "", name,
                 (double)(now - up_steps.last) / 1e6);
    }
    up_steps.last = now;
}

static int load(char *why, size_t cap) {
#ifdef _WIN32
    char path[1024];
    if (!plat_exe_dir(path, sizeof path - 16)) return snprintf(why, cap, "the program's folder is unknown"), 0;
    strcat(path, "\\SDL3.dll");
#else
    const char *path = "libSDL3.so.0";
#endif
    sdl.lib = plat_lib_open(path);
    if (!sdl.lib) return snprintf(why, cap, "%s is not there", path), 0;
#define X(f)                                                                                                           \
    if (!(sdl.f = (__typeof__(f) *)plat_lib_sym(sdl.lib, #f))) return snprintf(why, cap, "%s has no %s", path, #f), 0;
    SDL_FNS(X)
#undef X
    int v = SD(SDL_GetVersion);
    if (SDL_VERSIONNUM_MAJOR(v) != 3 || SDL_VERSIONNUM_MINOR(v) < 2)
        return snprintf(why, cap, "%s is SDL %d.%d.%d, 3.2 or later is needed", path, SDL_VERSIONNUM_MAJOR(v),
                        SDL_VERSIONNUM_MINOR(v), SDL_VERSIONNUM_MICRO(v)), 0;
    return 1;
}

// SDL3 loaded and its gamepad layer up (on the calling thread, which SDL takes as its main thread); 0 and why not.
static int init_sdl(char *why, size_t cap) {
    up_step(NULL);
    if (!load(why, cap)) return 0;
    up_step("library");
    // A single Joy-Con reports in its own upright frame, as a console's does (the game turns it for the way it is
    // held); a left and a right Joy-Con together are one controller, as on the console in the dual assignment mode.
    SD(SDL_SetHint, SDL_HINT_JOYSTICK_HIDAPI_VERTICAL_JOY_CONS, "1");
    SD(SDL_SetHint, SDL_HINT_JOYSTICK_HIDAPI_COMBINE_JOY_CONS, "1");
    // A DualShock 3 on Windows reads through Sony's sixaxis.sys when the player has it (or DsHidMini's mode that
    // copies it); SDL leaves that off by default. Nothing is installed by the game.
    SD(SDL_SetHint, SDL_HINT_JOYSTICK_HIDAPI_PS3_SIXAXIS_DRIVER, "1");
    // Sensors at their full rate where the controller has a richer report for them (DualShock 4, DualSense)
    SD(SDL_SetHint, SDL_HINT_JOYSTICK_ENHANCED_REPORTS, "1");
    uint64_t t0 = plat_now_ns();
    // The gamepad layer starts the two below it itself (SDL_InitSubSystem, SDL 3.4.22); one at a time and in its own
    // order they are timed apart. The joystick layer is where the drivers look for devices.
    int ok = SD(SDL_InitSubSystem, SDL_INIT_EVENTS);
    up_step("events");
    if (ok) ok = SD(SDL_InitSubSystem, SDL_INIT_JOYSTICK), up_step("joysticks");
    if (ok) ok = SD(SDL_InitSubSystem, SDL_INIT_GAMEPAD), up_step("gamepads");
    if (!ok)
        return snprintf(why, cap, "SDL's gamepad layer did not start: %s", SD(SDL_GetError)), 0;
    SD(SDL_SetGamepadEventsEnabled, false);   // state is read directly; nothing would pump the events
    SD(SDL_SetJoystickEventsEnabled, false);
    int v = SD(SDL_GetVersion);
    rt_log("input: SDL %d.%d.%d's gamepad layer is up (%.2f s to start)", SDL_VERSIONNUM_MAJOR(v),
           SDL_VERSIONNUM_MINOR(v), SDL_VERSIONNUM_MICRO(v), (double)(plat_now_ns() - t0) / 1e9);
    const char *maps = cfg_str("gamepad-mappings");
    if (maps[0]) {
        int n = SD(SDL_AddGamepadMappingsFromFile, maps);
        if (n < 0) rt_say("input: the gamepad-mappings file %s was not read (%s)", maps, SD(SDL_GetError));
        else rt_log("input: %d gamepad mappings from %s", n, maps);
        up_step("mappings file");
    }
    return 1;
}

// RenHDrum is loaded whatever the switches say, so turning vibration or hd-rumble on in the menu needs no restart; its
// master switch is ours (pad_hd.c), set before rh_load so renhdrum.ini's enable_hd_rumble does not override it (the
// bridge keeps the host's value once the host has set one). `listing` (--list-controllers): on, to say what it could
// play. RenHDrum's own HOS_RENHDRUM=0 still keeps it from loading.
static void load_renhdrum(int listing) {
#if MTF_RENHDRUM
    rh_set_switch_gen(2);   // a Switch 2 game (RenHDrum's nx2 mode)
    rh_set_enabled(listing || pad_hd_on());
    int fresh = !settings_file_there();
    int up = TIMED("RenHDrum's load", rh_load());
    __atomic_store_n(&g.rh_loaded, up, __ATOMIC_RELEASE);
    if (!up) rt_say("input: HD rumble is off (renhdrum.dll did not load): controllers rumble plainly");
    else if (!listing) {
        pad_hd_start(&(HdBridge){.attach = bridge_attach, .detach = bridge_detach, .enable = bridge_enable,
                                 .active = bridge_active});
        start_page(fresh);
    }
#else
    (void)listing;
#endif
}

static void start(void) {
    char why[256];
    g.state = -1;
    if (!init_sdl(why, sizeof why)) {
        rt_say("input: no gamepads (%s): the keyboard and the pad scripts are the controllers", why);
        if (up_steps.text[0]) rt_log("input: SDL's start by step: %s", up_steps.text);
        return;
    }
    load_renhdrum(0);
    hit_triggers_start(&(TriggerSink){.send = trigger_send, .own = trigger_own});
    pad_speaker_start(&SPEAKER);
    up_step("RenHDrum");
    g.state = 1;
    g.up_ns = plat_now_ns();
    list_joysticks();
    up_step("device list");
    rt_log("input: SDL's start by step: %s", up_steps.text);
}

// At exit, on this thread (SDL's gamepads are this thread's): every motor stops; RenHDrum shuts down (a neutral packet
// to its controller, a DualSense's speaker and triggers released, its threads ended); then every gamepad is closed.
// Closing is what makes SDL take a wired Switch Pro Controller out of its full-report mode (0x30): left open, the
// controller stays in it after the program ends and Windows reads a stick held and buttons pressed until it is
// unplugged (RenHDrum 0.7.2 docs/integration/recomp-games.md section 10.2 and lesson 1 of section 11, in that order:
// rh_shutdown first). The slots stay allocated: hid's sampler may still read their last readings (no SDL call).
// doc: docs/dev/reference/input.md#at-exit
static void quiet(void) {
    for (Slot *s = g.slots; s; s = s->next) SD(SDL_RumbleGamepad, s->pad, 0, 0, 0);
    hit_triggers_stop(), pad_speaker_stop();
    pad_hd_page_stop();
    pad_hd_stop();   // the controller RenHDrum plays goes back to its motors (still: the game's values stop here)
#if MTF_RENHDRUM
    if (g.rh_loaded) rh_shutdown();
    vib_report();
#endif
    int n = 0;
    for (Slot *s = g.slots; s; s = s->next, n++) {
        SDL_Gamepad *pad = s->pad;
        __atomic_store_n(&s->pad, NULL, __ATOMIC_RELEASE);   // hid's threads may still send it values (hd_vibrate)
        SD(SDL_CloseGamepad, pad);
    }
    g.closed = n;
}

// With no pad there is no reading to publish until scan() can open one. In a 14.6 s keyboard
// run the old 2 ms timer woke 5970 times without a device. Keep the same discovery deadline.
// doc: docs/dev/reference/input.md#gamepads
static void wait_next_poll(uint64_t start) {
    if (g.slots && __atomic_load_n(&npad_on_read, __ATOMIC_ACQUIRE)) {
        // The same 2 ms, cut short by a read of the game. Windows ends a timed wait on a condition at a tick of the
        // system's timer, 1 ms while SDL is up (it asks for that: SDL_InitTicks).
        plat_mutex_lock(&g.idle_lock);
        for (uint64_t now; !gp_ask_waits(&g.ask) && !__atomic_load_n(&g.stop, __ATOMIC_ACQUIRE) &&
                           (now = plat_now_ns()) < start + POLL_NS;)
            plat_cond_wait_ns(&g.idle, &g.idle_lock, start + POLL_NS - now);
        plat_mutex_unlock(&g.idle_lock);
        return;
    }
    if (g.slots) {
        uint64_t spent = plat_now_ns() - start;
        if (spent < POLL_NS) plat_sleep_ns(POLL_NS - spent);
        return;
    }
    plat_mutex_lock(&g.idle_lock);
    uint64_t now = plat_now_ns();
    if (now < g.next_scan_ns && !__atomic_load_n(&g.stop, __ATOMIC_ACQUIRE))
        plat_cond_wait_ns(&g.idle, &g.idle_lock, g.next_scan_ns - now);
    plat_mutex_unlock(&g.idle_lock);
}

static void gamepads_thread(void *arg) {
    (void)arg;
    start();
    if (g.state < 0) {
        npad_choices_settle();   // no gamepads: a player option naming one falls back now
        __atomic_store_n(&g.done, 1, __ATOMIC_RELEASE);
        return;
    }
    const int on_read = __atomic_load_n(&npad_on_read, __ATOMIC_ACQUIRE);
    if (on_read) npad_read_source(src_ask);
    while (!__atomic_load_n(&g.stop, __ATOMIC_ACQUIRE)) {
        uint64_t want = __atomic_load_n(&g.ask.want, __ATOMIC_ACQUIRE);   // before the reading that answers them
        uint64_t now = plat_now_ns();
        SD(SDL_UpdateGamepads);
        if (on_read) poll_slots(want, now);   // a read waits for this and not for the scan
        if (now >= g.next_scan_ns) {
            scan();
            g.next_scan_ns = now + SCAN_NS;
            if (!g.settled && now >= g.up_ns + SETTLE_NS) {   // the gamepads present at the start are found
                npad_choices_settle();
                g.settled = 1;
            }
        }
        if (!on_read) poll_slots(want, now);
        __atomic_store_n(&g.open, g.slots != NULL, __ATOMIC_RELEASE);
        TIMED("pad_hd_update (RenHDrum)", pad_hd_update(now));   // RenHDrum follows the players
        TIMED("hit_triggers_round", hit_triggers_round(now));
        TIMED("pad_speaker_round (RenHDrum)", pad_speaker_round(now));
        TIMED("pad_hd_volume_pump (Windows' audio)", pad_hd_volume_pump(now));
        // HD rumble's page: the menu's changes, the test vibration
        TIMED("pad_hd_page_pump (RenHDrum)", pad_hd_page_pump(now));
        if (now >= g.next_flush_ns) {
            SD(SDL_FlushEvents, SDL_EVENT_FIRST, SDL_EVENT_LAST);
            g.next_flush_ns = now + FLUSH_NS;
        }
        wait_next_poll(now);
        static CaSite site;
        if (!site) site = ca_site("gamepads: SDL read 2 ms, idle scan 50 ms");
        ca_wake(site, g.slots != NULL);
    }
    npad_read_source(NULL);
    __atomic_store_n(&g.open, 0, __ATOMIC_RELEASE);
    quiet();
    __atomic_store_n(&g.done, 1, __ATOMIC_RELEASE);
}

int pad_sdl_start(void) {
    if (!cfg_bool("gamepads")) {
        rt_log("input: gamepads=0: the computer's gamepads are not used");
        return 0;
    }
    if (!pad_map_face(cfg_str("face-buttons"), &g.face)) {
        rt_say("input: face-buttons=\"%s\" is neither label nor position: by label", cfg_str("face-buttons"));
        g.face = GP_FACE_LABEL;
    }
    cfg_capability_provide(CFG_CAP_GAMEPAD, cap_gamepad, NULL);
    cfg_capability_provide(CFG_CAP_HD_RUMBLE, cap_hd_rumble, NULL);
    cfg_list_provide(CFG_LIST_CONTROLLERS, list_controllers, NULL);
    g.thread = plat_thread_start(gamepads_thread, NULL, 0, "gamepads");
    if (!g.thread) rt_say("input: the gamepads thread did not start: no gamepads");
    return g.thread != NULL;
}

// The gamepads thread ends its round, then quiet() runs on it. RenHDrum's shutdown joins its own threads (each up to
// 2 s in the bridge, normally at once) and closing a gamepad writes to it, so the wait is longer than a round: 1.5 s,
// after which the process ends anyway (a thread still starting SDL, which has taken up to 5 s, is left to the exit).
#define STOP_WAIT_NS 1500000000ull
void pad_sdl_stop(void) {
    if (!g.thread) return;
    uint64_t t0 = plat_now_ns();
    __atomic_store_n(&g.stop, 1, __ATOMIC_RELEASE);
    // Never block on a potentially crashed worker. A missed signal costs at most one idle interval.
    if (plat_mutex_trylock(&g.idle_lock)) {
        plat_cond_signal(&g.idle);
        plat_mutex_unlock(&g.idle_lock);
    }
    while (!__atomic_load_n(&g.done, __ATOMIC_ACQUIRE) && plat_now_ns() - t0 < STOP_WAIT_NS)
        plat_sleep_ns(1000000);
    int done = __atomic_load_n(&g.done, __ATOMIC_ACQUIRE);
    if (done && g.state > 0)
        rt_log("input: %d gamepad%s closed at exit, %.0f ms after the stop was asked", g.closed, g.closed == 1 ? "" : "s",
               (double)(plat_now_ns() - t0) / 1e6);
    else if (!done)
        rt_say("input: the gamepads thread did not stop within %.1f s: its gamepads are left to the process's exit",
               STOP_WAIT_NS / 1e9);
}

// ---- --list-controllers (input_list_controllers): on the calling thread
static void clean(char *s) {
    for (; *s; s++)
        if (*s == '\t' || *s == '\r' || *s == '\n') *s = ' ';
}

void pad_sdl_list(FILE *out) {
    if (!cfg_bool("gamepads")) {
        fprintf(out, "# gamepads=0: the computer's gamepads are not used\n");
        return;
    }
    char why[256];
    if (!init_sdl(why, sizeof why)) {
        clean(why);
        fprintf(out, "# no gamepads: %s\n", why);
        return;
    }
    for (uint64_t end = plat_now_ns() + SETTLE_NS; plat_now_ns() < end;) {   // as at a run's start
        SD(SDL_UpdateGamepads);
        map_unknown_joysticks();
        plat_sleep_ns(10000000);
    }
    load_renhdrum(1);
    int n = 0;
    SDL_JoystickID *ids = SD(SDL_GetGamepads, &n);
    SDL_Gamepad *pads[MAX_OPEN];
    GpDesc desc[MAX_OPEN];
    const GpFamily *fam[MAX_OPEN];
    char taken[MAX_OPEN][PAD_ID_MAX];
    int np = 0;
    for (int i = 0; ids && i < n && np < MAX_OPEN; i++) {
        SDL_Gamepad *p = SD(SDL_OpenGamepad, ids[i]);
        if (!p) {
            say_unopened(ids[i]);
            continue;
        }
        fam[np] = describe(p, &desc[np]);
        identify(p, &desc[np], taken, np, taken[np], PAD_ID_MAX);
        pads[np++] = p;
    }
    SD(SDL_free, ids);
    for (uint64_t end = plat_now_ns() + 250000000ull; plat_now_ns() < end;) {   // battery reports come in
        SD(SDL_UpdateGamepads);
        plat_sleep_ns(10000000);
    }
    for (int i = 0; i < np; i++) {
        SDL_Gamepad *p = pads[i];
        const char *vib = desc[i].rumble ? "rumble" : "none";
#if MTF_RENHDRUM
        if (pad_map_hd_engine(&desc[i]) && g.rh_loaded) {   // what RenHDrum could drive
            rh_attach(p);
            if (rh_is_active(p)) vib = "hd";
            rh_detach(p);
        }
#endif
        char name[160], battery[16];
        snprintf(name, sizeof name, "%s", desc[i].name ? desc[i].name : "gamepad");
        clean(name);
        int pct = battery_percent(p, NULL);
        if (pct >= 0) snprintf(battery, sizeof battery, "%d", pct);
        else snprintf(battery, sizeof battery, "unknown");
        SDL_JoystickConnectionState cs = SD(SDL_GetGamepadConnectionState, p);
        fprintf(out, "%s\t%s\t%s\t%s\t%s\t%s\t%s\n", taken[i], fam[i]->family, name, desc[i].sensors ? "yes" : "no",
                vib, battery,
                cs == SDL_JOYSTICK_CONNECTION_WIRED ? "wired" : cs == SDL_JOYSTICK_CONNECTION_WIRELESS ? "wireless"
                                                                                                        : "unknown");
    }
    for (int i = 0; i < np; i++) SD(SDL_CloseGamepad, pads[i]);
#if MTF_RENHDRUM
    if (g.rh_loaded) rh_shutdown();
#endif
}
