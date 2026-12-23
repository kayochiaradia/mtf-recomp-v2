// The controllers of a run. doc: docs/dev/reference/input.md#devices
//
// Players come in this order: the pad scripts (one Pro Controller each), then the computer's gamepads as they
// connect; the keyboard feeds player 1 by default (keyboard option). The player options (player1..player4) choose a
// player's controller instead (input.md#choosing-the-players).
#include "input.h"

#include <stdio.h>
#include <string.h>

#include "base/cfg.h"
#include "base/cfg_hooks.h"
#include "base/log.h"
#include "dispatch.h"
#include "npad.h"
#include "pad_buttons.h"
#include "pad_dsu.h"
#include "pad_switch2.h"
#include "pad_map.h"
#include "platform/platform.h"
#include "pad_hd.h"
#include "rumble.h"

static const char *const PLAYER_OPTIONS[INPUT_PLAYERS] = {"player1", "player2", "player3", "player4"};

int input_parse_players(const char *const values[INPUT_PLAYERS], InputChoice out[INPUT_PLAYERS], char *why,
                        size_t cap) {
    for (int p = 0; p < INPUT_PLAYERS; p++) {
        const char *v = values[p] ? values[p] : "auto";
        out[p] = (InputChoice){0};
        if (!pad_map_choice_valid(v)) {
            rt_say("input: player%d=\"%s\" is not auto, none, keyboard or a controller's identity (--list-controllers "
                   "lists them): player %d is automatic", p + 1, v, p + 1);
        } else if (!strcmp(v, "none")) {
            out[p].none = 1;
        } else if (strcmp(v, "auto")) {
            snprintf(out[p].id, sizeof out[p].id, "%s", v);
        }
    }
    for (int p = 0; p < INPUT_PLAYERS; p++)
        for (int q = p + 1; q < INPUT_PLAYERS; q++)
            if (out[p].id[0] && !strcmp(out[p].id, out[q].id)) {
                snprintf(why, cap,
                         "player%d and player%d both name the controller %s: a controller is one player. Give one of "
                         "them another controller (--list-controllers lists them), auto or none",
                         p + 1, q + 1, out[p].id);
                return 0;
            }
    return 1;
}

static int read_players(InputChoice out[INPUT_PLAYERS], char *why, size_t cap) {
    const char *v[INPUT_PLAYERS];
    for (int p = 0; p < INPUT_PLAYERS; p++) v[p] = cfg_str(PLAYER_OPTIONS[p]);
    return input_parse_players(v, out, why, cap);
}

int input_check_options(void) {
    InputChoice c[INPUT_PLAYERS];
    char why[256];
    if (read_players(c, why, sizeof why)) return 1;
    rt_say("input: refused: %s", why);
    return 0;
}

void input_start(void) {
    InputChoice c[INPUT_PLAYERS];
    char why[256];
    if (!read_players(c, why, sizeof why)) rt_fatal("input: %s", why);   // input_check_options refused it already
    int kb_player = 0;
    for (int p = 0; p < INPUT_PLAYERS; p++) {
        npad_choose(p + 1, c[p].none ? NPAD_CHOICE_NONE : c[p].id[0] ? NPAD_CHOICE_DEVICE : NPAD_CHOICE_AUTO, c[p].id);
        if (!strcmp(c[p].id, "keyboard")) kb_player = p + 1;
    }
    char scripts[1024];
    snprintf(scripts, sizeof scripts, "%s", cfg_str("pad-script"));
    int k = 0;
    for (char *save = NULL, *s = strtok_r(scripts, ";", &save); s; s = strtok_r(NULL, ";", &save)) {
        PadDevice *d = pad_script_new(s);
        snprintf(d->id, sizeof d->id, "script%d", ++k);
        npad_device_add(d, NPAD_JOIN_OWN);
    }
    const char *kb = cfg_str("keyboard");
    if (kb_player) {
        if (strcmp(kb, "own")) rt_log("input: player%d=keyboard: the keyboard is that player (keyboard=%s is not used)",
                                      kb_player, kb);
        npad_device_add(pad_keyboard_new(cfg_str("keyboard-map")), NPAD_JOIN_OWN);
    } else if (!strcmp(kb, "player1") || !strcmp(kb, "own")) {
        if (kb[0] == 'p' && c[0].none)
            rt_say("input: player1=none: the keyboard (keyboard=player1) feeds no player; name it for a player "
                   "(player2=keyboard) or set keyboard=own");
        npad_device_add(pad_keyboard_new(cfg_str("keyboard-map")), kb[0] == 'p' ? NPAD_JOIN_PLAYER1 : NPAD_JOIN_OWN);
    } else if (strcmp(kb, "off")) {
        rt_say("input: keyboard=\"%s\" is none of player1, own, off: the keyboard is off", kb);
    }
    if (!pad_sdl_start()) npad_choices_settle(0);   // no gamepads to wait for
    npad_start();
}

void input_stop(void) {
    hid_report();
    pad_sdl_stop();
    dsu_stop();
    switch2_stop();
}

// One line per controller, tab-separated: identity, family, name, gyro, vibration, battery, connection
// (input.md#for-a-launcher). The keyboard is always one.
int input_list_controllers(FILE *out) {
    fprintf(out, "# mtf-recomp controllers 1: identity\tfamily\tname\tgyro\tvibration\tbattery\tconnection\n");
    fprintf(out, "keyboard\t%s\tKeyboard\tno\tnone\tunknown\twired\n", PAD_FAMILY_KEYBOARD);
    pad_sdl_list(out);
    fflush(out);
    return 0;
}

// A player's value from the menu or the settings file, read as input_check_options reads the four at the start: a
// value that is not a player's choice, or a controller another player already names (with the others as the next
// start will have them), is refused before it is saved, so no setting makes the next start refuse to begin.
// The reason starts with its code in brackets: the menu shows its own text for it (ui.refused.<code>, ui_menu.c).
static int check_player(void *ctx, const CfgStore *s, const char *key, const char *value, char *why, size_t cap) {
    (void)ctx;
    if (!pad_map_choice_valid(value))
        return snprintf(why, cap, "[not-a-player-choice] not auto, none, keyboard or a controller's identity"), 0;
    char held[INPUT_PLAYERS][256], text[256];
    const char *v[INPUT_PLAYERS];
    for (int p = 0; p < INPUT_PLAYERS; p++)
        v[p] = strcmp(PLAYER_OPTIONS[p], key) ? cfg_next(s, PLAYER_OPTIONS[p], held[p], sizeof held[p]) : value;
    InputChoice c[INPUT_PLAYERS];
    if (input_parse_players(v, c, text, sizeof text)) return 1;
    return snprintf(why, cap, "[controller-taken] %s", text), 0;
}

// The keyboard's keys, read as pad_keyboard_new and the button icons read them (pad_map_keyboard).
static int check_keys(void *ctx, const CfgStore *s, const char *key, const char *value, char *why, size_t cap) {
    (void)ctx, (void)s, (void)key;
    KeyMap km;
    char text[256];
    if (pad_map_keyboard(value, &km, text, sizeof text)) return 1;
    return snprintf(why, cap, "[keys] %s", text), 0;
}

static int check_layout(void *ctx, const CfgStore *s, const char *key, const char *value, char *why, size_t cap) {
    (void)ctx, (void)s, (void)key;
    PadLayout l;
    char text[256];
    if (pad_layout_parse(value, &l, text, sizeof text)) return 1;
    return snprintf(why, cap, "[buttons] %s", text), 0;
}

static void on_layout(void *ctx, const char *key, const char *value) {
    (void)ctx, (void)key;
    PadLayout l;
    char why[256];
    if (!pad_layout_parse(value, &l, why, sizeof why))
        rt_say("input: gamepad-map: %s: every button stays where it is", why);
    pad_layout_set(l);
}

static void on_dead_zone(void *ctx, const char *key, const char *value) {
    (void)ctx, (void)key;
    pad_map_set_dead_zone(strcmp(value, "auto") ? (int)strtol(value, NULL, 10) : -1);
}

void input_settings(void) {
    cfg_watch("stick-deadzone", on_dead_zone, NULL);
    on_dead_zone(NULL, NULL, cfg_str("stick-deadzone"));
    for (int p = 0; p < INPUT_PLAYERS; p++) cfg_check_provide(PLAYER_OPTIONS[p], check_player, NULL);
    cfg_check_provide("keyboard-map", check_keys, NULL);
    cfg_check_provide("gamepad-map", check_layout, NULL);
    cfg_watch("gamepad-map", on_layout, NULL);
    on_layout(NULL, NULL, cfg_str("gamepad-map"));
    hid_npad_settings();
    rumble_settings();
    pad_hd_settings();
    dsu_settings();
    switch2_settings();
}

// Player 1's controller for the button icons (input.md#for-button-icons): npad.c's look and the face-buttons option,
// read as pad_sdl.c reads it (anything but position is by label).
void input_player1_look(InputLook *out) {
    NpadLook l;
    npad_player1_look(&l);
    GpFace f;
    if (!pad_map_face(cfg_str("face-buttons"), &f)) f = GP_FACE_LABEL;
    *out = (InputLook){.family = l.family, .half = l.half, .sideways = l.sideways,
                       .face = f == GP_FACE_POSITION ? INPUT_FACE_POSITION : INPUT_FACE_LABEL,
                       .generation = l.generation};
}

int input_look_observe(void (*fn)(void *ctx), void *ctx) { return npad_look_observe(fn, ctx); }

uint64_t input_idle_ns(void) { return npad_idle_ns(); }

// The font is chosen once. After discovery an idle keyboard feeder leaves time for Bluetooth to reconnect.
int input_wait_start_controllers(unsigned timeout_ms) {
    uint64_t end = plat_now_ns() + (uint64_t)timeout_ms * 1000000u;
    while (!npad_start_look_ready()) {
        if (plat_now_ns() >= end) return 0;
        plat_sleep_ns(2000000u);
    }
    return 1;
}
