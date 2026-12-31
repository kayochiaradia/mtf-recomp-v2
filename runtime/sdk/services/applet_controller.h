// The controller applet as the rest of the runtime sees it: what its screen shows (runtime/ui, ui_applet.c, draws
// it), and whether it is in front (the watchdog does not count its time as a hang). The applet itself is
// applet_controller.c. doc: docs/dev/reference/services.md#the-controller-applet
#pragma once
#include <stdint.h>

#define CONTROLLER_APPLET_PLAYERS 8
#define CONTROLLER_APPLET_EXPLAIN 0x81   // the game's text per player: UTF-8, NUL-terminated in this many bytes

typedef enum {
    APPLET_ERROR_VIEW = 2,
    APPLET_NOTICE_VIEW = 3,             // our own: a title and a text to the player (applet_show_notice)
    CONTROLLER_APPLET_SUPPORT = 0,      // ShowControllerSupport: the players and their controllers
    CONTROLLER_APPLET_STRAP_GUIDE = 1,  // ShowControllerStrapGuide: how to put the straps on the Joy-Cons
} ControllerAppletScreen;

typedef struct {
    int active;                 // the applet is in front
    ControllerAppletScreen screen;
    uint32_t error_code;
    const char *title_key, *body_key;   // the notice's texts (assets/strings), and what {path} is in the second
    char path[512];
    int min, max, single, take_over;   // the game's request, as the applet reads it
    int count, can_confirm;     // players on No1..No<max>; A would confirm now
    uint32_t present;           // bit i: npad No<i+1> holds a controller
    const char *family[CONTROLLER_APPLET_PLAYERS];   // its controller's family (PadDevice.family), NULL for none
    int has_colors;
    uint32_t colors[CONTROLLER_APPLET_PLAYERS];      // the game's identification colours per player (RGBA8)
    int has_explain;
    char explain[CONTROLLER_APPLET_PLAYERS][CONTROLLER_APPLET_EXPLAIN];
    uint32_t generation;        // counted up at each change
} ControllerAppletView;

// Shows a notice over the game until the player presses A or B; the game goes on under it without the controllers. Returns
// at once (a thread of its own waits). 0: no screen to show it on (null graphics), or another applet is in front.
int applet_show_notice(const char *title_key, const char *body_key, const char *path);

void applet_controller_view(ControllerAppletView *out);
int applet_controller_active(void);
// fn(ctx) after each change of the view (the applet opening, a player joining or leaving, the applet closing), on the
// applet's thread, outside its lock; it must not block. Up to 4; 0 when full.
int applet_controller_observe(void (*fn)(void *ctx), void *ctx);
