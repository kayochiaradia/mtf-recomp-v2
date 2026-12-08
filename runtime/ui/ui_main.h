// The settings menu over the game: its thread, which sleeps while the menu is closed and draws it while it is open;
// what opens it (F1, Plus and Minus together on a controller); the game's focus while it is open (the console's
// HOME); the controllers held from the game meanwhile; F11's full screen; "restart now". The composition root
// (app/main.c) starts it after the graphics and the controllers. doc: docs/dev/reference/ui.md
#pragma once
#include "ui_menu.h"

typedef struct {
    UiAbout about;
    int argc;
    char **argv;              // the run's command line: "restart now" starts the same again
    void (*exit_run)(void);   // ends this run once the new one started (the kernel's exit, with its report)
} UiStart;

// The menu's own settings (menu-language, menu-size): their appliers registered and their copies taken. Before the
// settings file is read, like the other modules' (app/main.c).
void ui_settings(void);
int ui_size_percent(void);   // the menu size the menu-size applier set: 85, 100 or 125 (the self-tests)
// Starts the menu over the overlay of the run (gfx_overlay.h); 0 (said in the log) when there is no overlay to draw
// on (null graphics, no window) or the fonts cannot be read.
int ui_start(const UiStart *s);
// At exit: the end-of-run counters (how often it opened, frames drawn, and that it cost nothing while closed).
void ui_stop(void);
int ui_is_open(void);
// The menu opened or closed as F1 does (the self-tests, a route's script uses the controller's buttons instead).
void ui_request_open(void);
