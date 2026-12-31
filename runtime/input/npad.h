// The npads and the players on them: which controller sits on which npad, as the console's hid assigns them; what the
// application asked for (supported styles and ids); the style-set events; the six-axis sensors; vibration; the sampling
// that writes them into the shared memory. doc: docs/dev/reference/input.md#players
#pragma once
#include <stdint.h>

#include "kernel/kernel.h"
#include "pad.h"

int hid_npad_index(uint32_t npad_id);   // the shared-memory npad index (No1..No8 0..7, Handheld 8, Other 9), -1 none
uint32_t hid_npad_id(int index);        // the npad id of an index (0x20 Handheld, 0x10 Other)

// ---- what the application sets (IHidServer). Each re-checks which npads have a controller and signals the
// style-set update event of an npad whose style changed.
void hid_npad_set_styles(uint32_t styles);
uint32_t hid_npad_styles(void);
void hid_npad_set_ids(const uint32_t *ids, int n);
void hid_npad_activate(void);
uint32_t hid_npad_style(uint32_t npad_id);    // the style the npad shows (0: no controller)
// The readable side of npad id's style-set update event (a new reference); NULL for an id hid has no npad for.
KObject *hid_npad_style_event(uint32_t npad_id);
// DisconnectNpad: the npad's controller goes off, as a console turns it off; it comes back at its next button press.
// 1 when the npad had one.
int hid_npad_disconnect(uint32_t npad_id);
uint32_t hid_npad_swap(uint32_t a, uint32_t b);    // SwapNpadAssignment: the two npads' controllers change places
// MergeSingleJoyAsDualJoy: a single left and a single right Joy-Con on the two npads become one JoyDual player on the
// first; its result (2202-0601 / 0602 when they are not two single Joy-Cons of opposite sides).
uint32_t hid_npad_merge(uint32_t a, uint32_t b);
// SetNpadJoyAssignmentModeSingle(ByDefault, WithDestination): the npad's Joy-Cons are assigned one per npad. A pair on
// it splits: the left Joy-Con stays (the right one when keep_right), the other takes the lowest free supported npad,
// whose id goes to *moved_to (1 returned); a single Joy-Con shows sideways (JoyLeft, JoyRight).
int hid_npad_joy_single(uint32_t npad_id, int keep_right, uint32_t *moved_to);
void hid_npad_joy_dual(uint32_t npad_id);   // SetNpadJoyAssignmentModeDual: a single Joy-Con shows as half a pair
// Start/StopSixAxisSensor and vibration: handles are {u8 style index 3..7, u8 npad id, u8 device 0..2, u8 0}.
void hid_npad_six_axis(uint32_t handle, int started);
// SendVibrationValue(s): plays v on the actuator the handle names when its npad has a controller with one and the
// vibration setting is on; 1 when a device took it.
int hid_npad_vibrate(uint32_t handle, const PadVibration *v);
// The vibration setting is npad's own copy: taken from the settings here and changed by npad's applier when the
// setting changes (the menu, the settings file), not read from the settings on every rumble. Called at the start.
// doc: docs/dev/reference/settings.md#appliers-and-capabilities
void hid_npad_settings(void);
int hid_npad_vibration_on(void);   // npad's copy of the vibration setting

// ---- players: what the controller applet needs (runtime/sdk/services/applet_controller.c)
int hid_npad_players(uint32_t *ids, int cap);   // the npad ids that show a controller, No1 first; how many
// The controller applet left out the players past `max` (the highest first): their npads read as not connected
// until the applet asks for more, the game sets its npad ids again, or the controller comes back; with a maximum of
// one their controllers feed player 1. 0 lifts it.
void hid_npad_keep_players(int max);
int hid_npad_waiting(void);   // controllers connected that no npad holds (benched or no free supported npad)
// The players and the buttons as the controller applet reads them, under one lock (a join and a press of the same
// round are seen together): how many of the npads No1..No<max> show a controller, the lowest one's npad id (0 when
// none), which of No1..No8 show one (bit i: No<i+1>) and its family (PadDevice.family, static storage, may be NULL),
// and the buttons any connected controller holds now, players or not (what the menu's hold leaves: nothing while the
// menu is open).
typedef struct {
    int count;
    uint32_t first;
    uint32_t present;
    const char *family[8];
    uint64_t buttons;
} NpadPlayersNow;
void npad_players_now(int max, NpadPlayersNow *out);
// While a library applet is in front (the controller applet), the game reads no button and no stick from any npad,
// as the console gives the controllers to the applet; its controllers stay connected. The applet reads them through
// npad_players_now, which this does not touch.
void npad_applet_hold(int on);

// ---- the devices (pad_*.c). How a controller joins: as a player of its own (the lowest free supported npad, as a
// console assigns a controller that connects), or feeding player 1 (the keyboard by default: its keys add to No1's
// controller, or are No1's controller when it has none).
typedef enum { NPAD_JOIN_OWN, NPAD_JOIN_PLAYER1 } NpadJoin;
void npad_device_add(PadDevice *d, NpadJoin how);
void npad_device_remove(PadDevice *d);   // the controller went away; the device is not touched after this returns
// ---- the players' controllers chosen in the options (input.c, from player1..player4; input.md#choosing-the-players).
// Player p (1..4) is npad No<p>: automatic (the console's order of connection), none (no controller is given that npad)
// or the device whose PadDevice.id is `id`: it takes that npad whenever it connects and the npad is free, and the
// automatic controllers leave the npad to it. Chosen before the devices are added.
typedef enum { NPAD_CHOICE_AUTO, NPAD_CHOICE_NONE, NPAD_CHOICE_DEVICE } NpadChoice;
#define NPAD_CHOICE_PLAYERS 4
void npad_choose(int player, NpadChoice choice, const char *id);
// The devices present at the start have been found (the gamepads' first scans): a chosen device not connected is said
// in the log and its player is automatic until it connects; the automatic controllers seated meanwhile take the lowest
// free npads again. Once per run; the later calls do nothing.
void npad_choices_settle(void);

// ---- player 1's controller, for the button icons (input.c, input_player1_look; input.md#for-button-icons)
typedef struct {
    const char *family;   // PadDevice.family of npad No1's controller, or of the feeder used since (NULL: No1 has none)
    int half;             // 0: the whole device; 1, 2: the left, right Joy-Con of a pair the game split
    int sideways;         // No1 shows JoyLeft or JoyRight (one Joy-Con held sideways)
    uint32_t generation;  // counted up at each change of the fields above
} NpadLook;
#define NPAD_LOOK_OBSERVERS 4
void npad_player1_look(NpadLook *out);
// fn(ctx) runs after player 1's look changed, on the sampling thread at the end of its round (within 4 ms), outside
// npad.c's lock: it may read the look; it must not block. 0 when NPAD_LOOK_OBSERVERS are registered already.
int npad_look_observe(void (*fn)(void *ctx), void *ctx);
#define PLAYER_NPADS 8   // No1..No8: the npads a controller can be given (Handheld and Other are not)
// The device on each of No1..No8 (its whole controller, or the Joy-Con of a split pair the game left there; NULL:
// none), for HD rumble's routing (pad_hd.c), and a count that moves whenever one changes, read without the lock to
// notice a change cheaply. Any thread; the devices are only compared, never called, by such a reader.
void npad_player_devices(const PadDevice *out[PLAYER_NPADS]);
int npad_player_of(const PadDevice *d);                          // the player's npad it is on (0: No1), -1 none
uint32_t npad_player_changes(void);
// Plays v[0] and v[1] on the left and right of player 1's controller, as the game's values for No1 would be played
// (RenHDrum or the motors), unless the vibration setting is off: HD rumble's test vibration (pad_hd_page.c).
void npad_player1_vibrate(const PadVibration v[2]);

// How long the controllers have been left alone: the sampling rounds' time since a round found a button held or a stick
// tilted on any connected controller (before the menu's hold), UINT64_MAX when none ever was. The desktop's
// pointer rule reads it (docs/dev/reference/window.md#the-pointer). Any thread.
uint64_t npad_idle_ns(void);

// ---- a sample when the game reads (the option input-on-read; input.md#a-sample-when-the-game-reads)
// The generated GetNpadState calls npad_read(its npad id) at its entry while npad_on_read is set, on the game's thread:
// the gamepads are asked for a reading, bounded (npad_read_source), and a sampling round is made, so the lifted reader
// that runs next finds it as the newest sample. Other reads within 0.5 ms share that round.
extern int npad_on_read;            // atomic: the option as the run started
void npad_read(uint32_t npad_id);
// What asks a source with a thread of its own (pad_sdl.c) for a reading as of now; NULL: none. Called with no lock of
// ours held; it must return within a small bound whatever its library does.
void npad_read_source(void (*ask)(void));
// npad_read without the source, at now_ns since the run started, for npad index i: 1 when it made a round, 0 when it
// shares the last one.
int npad_read_at(uint64_t now_ns, int i);

// ---- sampling
void npad_start(void);           // the sampling thread (the game run; the self-tests sample by hand)
void npad_tick(uint64_t now_ns); // one sampling round at now_ns since the run started (what the thread runs)
void hid_report(void);           // stops the thread (at exit) and logs what was sampled
void npad_test_reset(void);      // the self-tests: every device and setting dropped, as at the start of a run
const char *npad_test_holder(int index);   // the self-tests: the name of the controller on npad index (NULL: none)
