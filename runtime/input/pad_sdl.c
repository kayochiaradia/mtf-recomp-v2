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
#include "pad_hd_page.h"
#include "pad_map.h"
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
    X(SDL_GetGamepadSteamHandle) X(SDL_GetGamepadID)

static struct {
    void *lib;
#define X(f) __typeof__(f) *f;
    SDL_FNS(X)
#undef X
} sdl;

// One gamepad SDL has open: made, read and closed by the gamepads thread; the fields under g.lock are what hid's
// sampler takes and asks (the device's GpSource calls, made with npad.c's lock held: lock order npad, then this).
typedef struct Slot {
    SDL_JoystickID id;
    SDL_Gamepad *pad;
    PadDevice *dev;
    int sensors;        // its motion sensors are read: 0, 1, 2 (a Joy-Con pair's own: ACCEL_L / GYRO_L, _R)
    int hd;             // its family has a RenHDrum engine: pad_hd.c may give it to RenHDrum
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
int hos_sdl_init(uint32_t subsystems) { return sdl.SDL_InitSubSystem(subsystems) ? 1 : 0; }

static void hd_vibrate(void *ctx, int side, const PadVibration *v) {
    (void)ctx;
    rh_vibration(side, v->amp_low, v->freq_low, v->amp_high, v->freq_high);
}

// The bridge behind pad_hd.c's routing, on this thread (rh_attach and rh_detach call SDL).
static int bridge_attach(void *ctx, void *pad) {
    (void)ctx;
    rh_attach(pad);
    return rh_is_active(pad);
}
static void bridge_detach(void *ctx, void *pad) {
    (void)ctx;
    rh_detach(pad);
}
static void bridge_enable(void *ctx, int on) {
    (void)ctx;
    rh_set_enabled(on);
}
static int bridge_active(void *ctx, void *pad) {
    (void)ctx;
    return rh_is_active(pad);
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

static void start_page(void) {
    char path[1024];
    void *lib = plat_exe_dir(path, sizeof path - 16) ? (strcat(path, "\\renhdrum.dll"), plat_lib_open(path)) : NULL;
    uint32_t (*version)(void) = lib ? (uint32_t(*)(void))plat_lib_sym(lib, "renhdrum_version") : NULL;
    g_demo = lib ? (__typeof__(g_demo))plat_lib_sym(lib, "renhdrum_demo_sample") : NULL;
    pad_hd_page_start(&(HdOptionsSource){.count = opt_count, .at = opt_at, .get = opt_get, .set = opt_set,
                                         .reset = opt_reset, .status = opt_status,
                                         .demo = g_demo ? opt_demo : NULL, .version = version ? version() : 0});
}
#endif

// ---- a gamepad's readings
static int16_t axis(SDL_Gamepad *p, SDL_GamepadAxis a) { return sdl.SDL_GetGamepadAxis(p, a); }
static int32_t up(int16_t v) { return v == -32768 ? 32767 : -v; }   // SDL's y axes grow downward

static void read_sensor(SDL_Gamepad *p, SDL_SensorType accel, SDL_SensorType gyro, int k, GpReading *r) {
    if (sdl.SDL_GetGamepadSensorData(p, accel, r->accel[k], 3) && sdl.SDL_GetGamepadSensorData(p, gyro, r->gyro[k], 3))
        r->motion_valid |= 1 << k;
}

static int battery_percent(SDL_Gamepad *p, int *charging) {
    int percent = -1;
    SDL_PowerState ps = sdl.SDL_GetGamepadPowerInfo(p, &percent);
    if (charging) *charging = ps == SDL_POWERSTATE_CHARGING;
    return ps == SDL_POWERSTATE_ON_BATTERY || ps == SDL_POWERSTATE_CHARGING || ps == SDL_POWERSTATE_CHARGED ? percent
                                                                                                           : -1;
}

// What the gamepad shows now (on the gamepads thread, no lock held).
static void read_now(Slot *s, GpReading *r) {
    SDL_Gamepad *p = s->pad;
    *r = (GpReading){.battery_percent = -1};
    r->connected = sdl.SDL_GamepadConnected(p);
    if (!r->connected) return;
    r->battery_percent = battery_percent(p, &r->charging);
    r->wired = sdl.SDL_GetGamepadConnectionState(p) == SDL_JOYSTICK_CONNECTION_WIRED;
    if (!plat_input_focused()) return;   // another program has the focus: nothing held, nothing turning
    for (int b = 0; b < GP_BUTTONS; b++)
        if (sdl.SDL_GetGamepadButton(p, (SDL_GamepadButton)b)) r->raw.buttons |= 1u << b;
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
    if (rumble) sdl.SDL_RumbleGamepad(s->pad, low, high, ms);
    if (lights) sdl.SDL_SetGamepadPlayerIndex(s->pad, player - 1);
}

// ---- what a gamepad is
static int enable_sensors(SDL_Gamepad *p, SDL_SensorType accel, SDL_SensorType gyro) {
    return sdl.SDL_GamepadHasSensor(p, accel) && sdl.SDL_GamepadHasSensor(p, gyro) &&
           sdl.SDL_SetGamepadSensorEnabled(p, accel, true) && sdl.SDL_SetGamepadSensorEnabled(p, gyro, true);
}

static char label_letter(SDL_GamepadButtonLabel l) {
    return l == SDL_GAMEPAD_BUTTON_LABEL_A ? 'A' : l == SDL_GAMEPAD_BUTTON_LABEL_B ? 'B' :
           l == SDL_GAMEPAD_BUTTON_LABEL_X ? 'X' : l == SDL_GAMEPAD_BUTTON_LABEL_Y ? 'Y' : 0;
}

// An open gamepad as SDL reports it: its description (sensors enabled where it has an accelerometer and a gyro both; a
// Joy-Con pair's each Joy-Con's) and its row of the controller table.
static const GpFamily *describe(SDL_Gamepad *p, GpDesc *d) {
    SDL_GamepadType type = sdl.SDL_GetGamepadType(p);
    *d = (GpDesc){.name = sdl.SDL_GetGamepadName(p), .vendor = sdl.SDL_GetGamepadVendor(p),
                  .product = sdl.SDL_GetGamepadProduct(p),
                  .type = type > SDL_GAMEPAD_TYPE_UNKNOWN && type < SDL_GAMEPAD_TYPE_COUNT ? (GpType)type
                                                                                           : GP_TYPE_UNKNOWN};
    for (int b = 0; b < 4; b++) d->labels[b] = label_letter(sdl.SDL_GetGamepadButtonLabel(p, (SDL_GamepadButton)b));
    const GpFamily *f = pad_map_family_of(d);
    if (f->kind == PAD_KIND_JOY_PAIR && enable_sensors(p, SDL_SENSOR_ACCEL_L, SDL_SENSOR_GYRO_L) &&
        enable_sensors(p, SDL_SENSOR_ACCEL_R, SDL_SENSOR_GYRO_R))
        d->sensors = 2;
    else if (enable_sensors(p, SDL_SENSOR_ACCEL, SDL_SENSOR_GYRO))
        d->sensors = 1;
    SDL_PropertiesID props = sdl.SDL_GetGamepadProperties(p);
    d->rumble = sdl.SDL_GetBooleanProperty(props, SDL_PROP_GAMEPAD_CAP_RUMBLE_BOOLEAN, false);
    d->player_lights = sdl.SDL_GetBooleanProperty(props, SDL_PROP_GAMEPAD_CAP_PLAYER_LED_BOOLEAN, false) ||
                       sdl.SDL_GetBooleanProperty(props, SDL_PROP_GAMEPAD_CAP_RGB_LED_BOOLEAN, false);
    // Steam Input's virtual gamepad (a Steam handle) and SDL's own virtual joysticks stand for a real controller.
    // SDL 3.4.22 already shows only one of the two (docs/research/controls-plano-14.md): this keeps RenHDrum off it.
    d->stand_in = sdl.SDL_GetGamepadSteamHandle(p) != 0 || sdl.SDL_IsJoystickVirtual(sdl.SDL_GetGamepadID(p));
    return f;
}

// Its identity (pad_map_identity, input.md#controller-identity): from its serial number or a stable path, or the lowest
// rank no controller in `taken` has; the same identity twice (one controller listed twice, through two connections)
// gets ".2", ".3"..
static void identify(SDL_Gamepad *p, const GpDesc *d, char taken[][PAD_ID_MAX], int ntaken, char *out, size_t cap) {
    const char *serial = sdl.SDL_GetGamepadSerial(p), *path = sdl.SDL_GetGamepadPath(p);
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
           sdl.SDL_GetJoystickNameForID(id) ? sdl.SDL_GetJoystickNameForID(id) : "a gamepad",
           sdl.SDL_GetJoystickVendorForID(id), sdl.SDL_GetJoystickProductForID(id), sdl.SDL_GetError());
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
    SDL_Gamepad *p = sdl.SDL_OpenGamepad(id);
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
    // RenHDrum has an engine for its family: it may play it, while it is player 1's (pad_hd.c)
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
           s->dev->vibration == PAD_VIB_HD ? "HD rumble as player 1 (RenHDrum), else rumble" :
           s->dev->vibration == PAD_VIB_RUMBLE ? "rumble" : "no vibration",
           s->dev->set_player ? "player lights" : "no player lights");
    s->next = g.slots, g.slots = s;
    npad_device_add(s->dev, NPAD_JOIN_OWN);
    if (s->hd) pad_hd_add(s->dev, p);
    listed_update();
}

static void close_slot(Slot *s) {
    npad_device_remove(s->dev);   // hid's sampler no longer calls it once this returns
    listed_remove(s);
    if (s->hd) pad_hd_remove(s->dev);   // RenHDrum lets it go if it played it
    sdl.SDL_CloseGamepad(s->pad);
    pad_gamepad_free(s->dev);
    free(s);
}

// A joystick SDL has no mapping for gets the fallback one (pad_map_fallback), said in the log with its GUID so the
// player can put a corrected line in the gamepad-mappings file.
static void map_unknown_joysticks(void) {
    int n = 0;
    SDL_JoystickID *ids = sdl.SDL_GetJoysticks(&n);
    for (int i = 0; ids && i < n; i++) {
        if (sdl.SDL_IsGamepad(ids[i]) || sdl.SDL_IsJoystickVirtual(ids[i])) continue;
        char guid[40];
        sdl.SDL_GUIDToString(sdl.SDL_GetJoystickGUIDForID(ids[i]), guid, sizeof guid);
        int seen = 0;
        for (int k = 0; k < g.ntried && !seen; k++) seen = !strcmp(g.tried[k], guid);
        if (seen || g.ntried == MAX_TRIED) continue;
        snprintf(g.tried[g.ntried++], sizeof g.tried[0], "%s", guid);
        SDL_Joystick *j = sdl.SDL_OpenJoystick(ids[i]);
        if (!j) continue;
        int nb = sdl.SDL_GetNumJoystickButtons(j), na = sdl.SDL_GetNumJoystickAxes(j),
            nh = sdl.SDL_GetNumJoystickHats(j);
        sdl.SDL_CloseJoystick(j);
        const char *name = sdl.SDL_GetJoystickNameForID(ids[i]);
        char m[512];
        if (!pad_map_fallback(guid, name ? name : "joystick", nb, na, nh, m, sizeof m)) {
            rt_log("input: %s (%s): %d buttons, %d axes: not a gamepad, left alone", name ? name : "a joystick", guid,
                   nb, na);
            continue;
        }
        if (sdl.SDL_AddGamepadMapping(m) < 0) {
            rt_say("input: the fallback mapping of %s was refused (%s)", guid, sdl.SDL_GetError());
            continue;
        }
        rt_say("input: %s has no mapping in SDL's database: it gets the fallback one; if its buttons are wrong, put a "
               "corrected copy of this line in the gamepad-mappings file (docs/user/controllers.md#other-gamepads): %s",
               name ? name : "a joystick", m);
    }
    sdl.SDL_free(ids);
}

static void scan(void) {
    map_unknown_joysticks();
    int n = 0;
    SDL_JoystickID *ids = sdl.SDL_GetGamepads(&n);
    for (Slot **pp = &g.slots; *pp;) {   // gone: no longer listed, or listed but disconnected
        Slot *s = *pp;
        int listed = 0;
        for (int i = 0; ids && i < n && !listed; i++) listed = ids[i] == s->id;
        if (listed && sdl.SDL_GamepadConnected(s->pad)) {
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
    sdl.SDL_free(ids);
}

static void list_joysticks(void) {
    int n = 0;
    SDL_JoystickID *ids = sdl.SDL_GetJoysticks(&n);
    rt_log("input: SDL sees %d joystick%s", n, n == 1 ? "" : "s");
    for (int i = 0; ids && i < n; i++) {
        char guid[40];
        sdl.SDL_GUIDToString(sdl.SDL_GetJoystickGUIDForID(ids[i]), guid, sizeof guid);
        const char *name = sdl.SDL_GetJoystickNameForID(ids[i]);
        rt_log("input:   %s, %04x:%04x, GUID %s%s%s", name ? name : "(no name)", sdl.SDL_GetJoystickVendorForID(ids[i]),
               sdl.SDL_GetJoystickProductForID(ids[i]), guid, sdl.SDL_IsGamepad(ids[i]) ? ", a gamepad" : ", no mapping",
               sdl.SDL_IsJoystickVirtual(ids[i]) ? ", virtual" : "");
    }
    sdl.SDL_free(ids);
}

// ---- start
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
    int v = sdl.SDL_GetVersion();
    if (SDL_VERSIONNUM_MAJOR(v) != 3 || SDL_VERSIONNUM_MINOR(v) < 2)
        return snprintf(why, cap, "%s is SDL %d.%d.%d, 3.2 or later is needed", path, SDL_VERSIONNUM_MAJOR(v),
                        SDL_VERSIONNUM_MINOR(v), SDL_VERSIONNUM_MICRO(v)), 0;
    return 1;
}

// SDL3 loaded and its gamepad layer up (on the calling thread, which SDL takes as its main thread); 0 and why not.
static int init_sdl(char *why, size_t cap) {
    if (!load(why, cap)) return 0;
    // A single Joy-Con reports in its own upright frame, as a console's does (the game turns it for the way it is
    // held); a left and a right Joy-Con together are one controller, as on the console in the dual assignment mode.
    sdl.SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_VERTICAL_JOY_CONS, "1");
    sdl.SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_COMBINE_JOY_CONS, "1");
    // A DualShock 3 on Windows reads through Sony's sixaxis.sys when the player has it (or DsHidMini's mode that
    // copies it); SDL leaves that off by default. Nothing is installed by the game.
    sdl.SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_PS3_SIXAXIS_DRIVER, "1");
    // Sensors at their full rate where the controller has a richer report for them (DualShock 4, DualSense)
    sdl.SDL_SetHint(SDL_HINT_JOYSTICK_ENHANCED_REPORTS, "1");
    uint64_t t0 = plat_now_ns();
    if (!sdl.SDL_InitSubSystem(SDL_INIT_GAMEPAD))
        return snprintf(why, cap, "SDL's gamepad layer did not start: %s", sdl.SDL_GetError()), 0;
    sdl.SDL_SetGamepadEventsEnabled(false);   // state is read directly; nothing would pump the events
    sdl.SDL_SetJoystickEventsEnabled(false);
    int v = sdl.SDL_GetVersion();
    rt_log("input: SDL %d.%d.%d's gamepad layer is up (%.2f s to start)", SDL_VERSIONNUM_MAJOR(v),
           SDL_VERSIONNUM_MINOR(v), SDL_VERSIONNUM_MICRO(v), (double)(plat_now_ns() - t0) / 1e9);
    const char *maps = cfg_str("gamepad-mappings");
    if (maps[0]) {
        int n = sdl.SDL_AddGamepadMappingsFromFile(maps);
        if (n < 0) rt_say("input: the gamepad-mappings file %s was not read (%s)", maps, sdl.SDL_GetError());
        else rt_log("input: %d gamepad mappings from %s", n, maps);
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
    int up = rh_load();
    __atomic_store_n(&g.rh_loaded, up, __ATOMIC_RELEASE);
    if (!up) rt_say("input: HD rumble is off (renhdrum.dll did not load): controllers rumble plainly");
    else if (!listing) {
        pad_hd_start(&(HdBridge){.attach = bridge_attach, .detach = bridge_detach, .enable = bridge_enable,
                                 .active = bridge_active});
        start_page();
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
        return;
    }
    load_renhdrum(0);
    g.state = 1;
    g.up_ns = plat_now_ns();
    list_joysticks();
}

// At exit, on this thread (SDL's gamepads are this thread's): every motor stops; RenHDrum shuts down (a neutral packet
// to its controller, a DualSense's speaker and triggers released, its threads ended); then every gamepad is closed.
// Closing is what makes SDL take a wired Switch Pro Controller out of its full-report mode (0x30): left open, the
// controller stays in it after the program ends and Windows reads a stick held and buttons pressed until it is
// unplugged (RenHDrum 0.7.2 docs/integration/recomp-games.md section 10.2 and lesson 1 of section 11, in that order:
// rh_shutdown first). The slots stay allocated: hid's sampler may still read their last readings (no SDL call).
// doc: docs/dev/reference/input.md#at-exit
static void quiet(void) {
    for (Slot *s = g.slots; s; s = s->next) sdl.SDL_RumbleGamepad(s->pad, 0, 0, 0);
    pad_hd_page_stop();
    pad_hd_stop();   // the controller RenHDrum plays goes back to its motors (still: the game's values stop here)
#if MTF_RENHDRUM
    if (g.rh_loaded) rh_shutdown();
#endif
    int n = 0;
    for (Slot *s = g.slots; s; s = s->next, n++) {
        sdl.SDL_CloseGamepad(s->pad);
        s->pad = NULL;
    }
    g.closed = n;
}

// With no pad there is no reading to publish until scan() can open one. In a 14.6 s keyboard
// run the old 2 ms timer woke 5970 times without a device. Keep the same discovery deadline.
// doc: docs/dev/reference/input.md#gamepads
static void wait_next_poll(uint64_t start) {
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
        npad_choices_settle(0);   // no gamepads: a player option naming one falls back now
        __atomic_store_n(&g.done, 1, __ATOMIC_RELEASE);
        return;
    }
    while (!__atomic_load_n(&g.stop, __ATOMIC_ACQUIRE)) {
        uint64_t now = plat_now_ns();
        sdl.SDL_UpdateGamepads();
        if (now >= g.next_scan_ns) {
            scan();
            g.next_scan_ns = now + SCAN_NS;
            if (!g.settled && now >= g.up_ns + SETTLE_NS) {   // the gamepads present at the start are found
                npad_choices_settle(1);
                g.settled = 1;
            }
        }
        for (Slot *s = g.slots; s; s = s->next) poll_slot(s);
        pad_hd_update();   // RenHDrum follows player 1's controller
        pad_hd_page_pump(now);   // HD rumble's page: the menu's changes, the test vibration
        if (now >= g.next_flush_ns) {
            sdl.SDL_FlushEvents(SDL_EVENT_FIRST, SDL_EVENT_LAST);
            g.next_flush_ns = now + FLUSH_NS;
        }
        wait_next_poll(now);
        static CaSite site;
        if (!site) site = ca_site("gamepads: SDL read 2 ms, idle scan 50 ms");
        ca_wake(site, g.slots != NULL);
    }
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
        sdl.SDL_UpdateGamepads();
        map_unknown_joysticks();
        plat_sleep_ns(10000000);
    }
    load_renhdrum(1);
    int n = 0;
    SDL_JoystickID *ids = sdl.SDL_GetGamepads(&n);
    SDL_Gamepad *pads[MAX_OPEN];
    GpDesc desc[MAX_OPEN];
    const GpFamily *fam[MAX_OPEN];
    char taken[MAX_OPEN][PAD_ID_MAX];
    int np = 0;
    for (int i = 0; ids && i < n && np < MAX_OPEN; i++) {
        SDL_Gamepad *p = sdl.SDL_OpenGamepad(ids[i]);
        if (!p) {
            say_unopened(ids[i]);
            continue;
        }
        fam[np] = describe(p, &desc[np]);
        identify(p, &desc[np], taken, np, taken[np], PAD_ID_MAX);
        pads[np++] = p;
    }
    sdl.SDL_free(ids);
    for (uint64_t end = plat_now_ns() + 250000000ull; plat_now_ns() < end;) {   // battery reports come in
        sdl.SDL_UpdateGamepads();
        plat_sleep_ns(10000000);
    }
    for (int i = 0; i < np; i++) {
        SDL_Gamepad *p = pads[i];
        const char *vib = desc[i].rumble ? "rumble" : "none";
#if MTF_RENHDRUM
        if (pad_map_hd_engine(&desc[i]) && g.rh_loaded) {   // what RenHDrum could drive (player 1's in a run)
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
        SDL_JoystickConnectionState cs = sdl.SDL_GetGamepadConnectionState(p);
        fprintf(out, "%s\t%s\t%s\t%s\t%s\t%s\t%s\n", taken[i], fam[i]->family, name, desc[i].sensors ? "yes" : "no",
                vib, battery,
                cs == SDL_JOYSTICK_CONNECTION_WIRED ? "wired" : cs == SDL_JOYSTICK_CONNECTION_WIRELESS ? "wireless"
                                                                                                        : "unknown");
    }
    for (int i = 0; i < np; i++) sdl.SDL_CloseGamepad(pads[i]);
#if MTF_RENHDRUM
    if (g.rh_loaded) rh_shutdown();
#endif
}
