// HD rumble's settings page, as input offers it to the menu: RenHDrum's own options (its table and its renhdrum.ini
// beside the program), the controller it plays, its status line and the test vibration. The menu (runtime/ui) reads
// it through input.h; nothing here knows the menu. doc: docs/dev/reference/input.md#hd-rumbles-page
//
// RenHDrum 0.7.2's guide says how a host shows these (docs/integration/ui-guidelines.md, recomp-games.md section 11,
// lesson 6): the page is drawn from the core's option list, the values stay in RenHDrum's store and renhdrum.ini, and
// the host keeps no rumble keys of its own. Not shown: the core's enable_hd_rumble (the on/off switch is the host's,
// here the hd-rumble setting), rows this host cannot honour (RENHDRUM_OPT_NEEDS_GAME_LAYER: no game-state layer;
// RENHDRUM_OPT_NEEDS_GAME_AUDIO: no per-sound audio to the controller's speaker), rows a newer one replaced
// (RENHDRUM_OPT_LEGACY, 0.9.0) and rows of families we give RenHDrum no controller of. What this game chooses
// differently from the table (a default, a dependency) is one table in pad_hd_page.c, CHOICES.
//
// The options come through HdOptionsSource (RenHDrum's bridge in pad_sdl.c, a fake in the self-tests). Reads are made
// on the menu's thread; a change, the reset and the test are queued and made on the gamepads thread (pad_hd_page_pump),
// because the bridge calls SDL when an option changes how it drives a controller.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "pad.h"
#include "pad_map.h"

// One of RenHDrum's options, as its table gives it (renhdrum.h RenHdcOption). Texts are the core's English.
typedef struct {
    const char *key, *label, *help, *choices;   // choices: "Detailed (5 ms)|Compatible" for a choice, else ""
    int kind;            // HD_OPT_BOOL, HD_OPT_INT, HD_OPT_CHOICE (the value is the choice's index)
    int min, max, step, def;
    unsigned devices;    // the controller families it concerns (pad_map.h HD_SWITCH, HD_DUALSENSE, ...)
    int tier;            // 0 basic, 1 advanced
    int link;            // 0 any, 1 USB only, 2 Bluetooth only
    int requires;        // the index (in the source's table) of the option that must be on for this one to matter; -1
    unsigned flags;      // HD_OPT_NEEDS_GAME_LAYER, HD_OPT_NEEDS_GAME_AUDIO, HD_OPT_LEGACY
} HdOption;
enum { HD_OPT_BOOL, HD_OPT_INT, HD_OPT_CHOICE };
enum { HD_LINK_ANY, HD_LINK_USB, HD_LINK_BLUETOOTH };
#define HD_OPT_NEEDS_GAME_LAYER 1u
#define HD_OPT_NEEDS_GAME_AUDIO 2u
#define HD_OPT_LEGACY 4u

typedef struct {
    void *ctx;
    int (*count)(void *ctx);
    int (*at)(void *ctx, int i, HdOption *out);              // 0 past the end
    int (*get)(void *ctx, const char *key, int *value);      // 0 for an unknown key
    int (*set)(void *ctx, const char *key, int value);       // the gamepads thread: applied at once, saved
    void (*reset)(void *ctx);                                // the gamepads thread: every option to its recommended value
    void (*status)(void *ctx, char *out, size_t cap);        // the core's one-line status
    // The test vibration (RenHDrum's renhdrum_demo_sample, RENHDRUM_DEMO_QUICK_PING: a tap on the left, then on the
    // right): both sides at t_ms since the start; 1 while it runs. NULL: the library has none.
    int (*demo)(void *ctx, uint32_t t_ms, PadVibration *left, PadVibration *right);
    // The test's own pulse on the adaptive triggers held at that moment (rh_trigger_test_start); NULL: none.
    void (*test)(void *ctx);
    uint32_t version;    // the library's version, 0xMMmmpp
    int fresh;           // no renhdrum.ini before the library loaded: this game's defaults are written at the start
} HdOptionsSource;

void pad_hd_page_start(const HdOptionsSource *s);   // RenHDrum is up (the gamepads thread; copied)
void pad_hd_page_pump(uint64_t now_ns);             // each round of the gamepads thread: the queued changes, the test
void pad_hd_page_stop(void);                        // RenHDrum goes away: nothing more is shown or changed

// ---- the menu's side (any thread; input.h passes them on)
int pad_hd_page_count(void);                         // the options this host shows (0: RenHDrum is not up)
int pad_hd_page_option(int i, HdOption *out);        // option i of those; 0 past the end
int pad_hd_page_index(const char *key);              // the shown index of an option, -1 when not shown
int pad_hd_page_get(int i, int *value);              // its value now (RenHDrum's store)
void pad_hd_page_set(int i, int value);              // queued: clamped to the option's range by the core
void pad_hd_page_reset(void);                        // queued: every option to its recommended value (`def`)
int pad_hd_page_test(void);                          // queued: the test vibration on player 1's controller; 0: none
void pad_hd_page_status(char *out, size_t cap);
// The controller RenHDrum plays (pad_hd.c), as of the gamepads thread's last round: its family's bit (HD_SWITCH...) (the
// controller table's hd_rumble) and its link; 0 when it plays none.
int pad_hd_page_in_use(unsigned *device, int *link);
uint32_t pad_hd_page_version(void);                  // 0 when RenHDrum is not up
