// The light replay of steps without a picture (frame-pipeline.md#light-replay):
//   light-window     the steps in a row a target was drawn, counted before the step: drawn in each of the 16 steps
//                    before is "every step"; a gap, a target new after a load, and a long pause
//   light-draws      which draws of a step without a picture run: a target occasional (alone or with one drawn every
//                    step), programs that write storage, the window's pictures, a target drawn every other step
//   light-dispatch   which textures a dispatch may read: a target drawn every step, an occasional target the step
//                    kept (the prototype took it as stale), a write left out, an output of a dispatch left out
//   light-scope      game-speed per-frame with the frame-rate cap at 30 through the menu's path: a picture every 2nd
//                    step, a present the step's bypass does not cover ends the step's "no picture" (the count starts
//                    again from that step), a step's second present follows a picture
// doc: docs/dev/reference/frame-pipeline.md#how-to-test-steps-without-a-picture
#include <string.h>

#include "base/cfg.h"
#include "base/cfg_menu.h"
#include "base/cfg_store.h"
#include "base/draw_skip.h"
#include "base/step_settings.h"
#include "selftest.h"
#include "vk/vk_light_rule.h"

// a target drawn in steps from..to (inclusive)
static LightTarget drawn(uint64_t from, uint64_t to) {
    LightTarget t = {0};
    for (uint64_t s = from; s <= to; s++) light_drawn(&t, s);
    return t;
}

// ---- light-window

static void t_window(Cpu *c) {
    (void)c;
    LightTarget t = drawn(1, 16);
    CHECK_EQ(light_run_before(&t, 17), 16);   // drawn in each of the 16 steps before 17
    CHECK(light_steady(&t, 17));
    CHECK_EQ(light_run_before(&t, 16), 15);   // asked in step 16, after its own draw: the 15 before it
    CHECK(!light_steady(&t, 16));
    light_drawn(&t, 17);
    light_drawn(&t, 17);   // more draws in one step count once
    CHECK_EQ(t.run, 17);
    CHECK(light_steady(&t, 17));   // the same step's draw does not count for it
    // a step without a draw ends the run: the next step's target is new again and runs (in doubt, run)
    CHECK_EQ(light_run_before(&t, 19), 0);
    CHECK(!light_steady(&t, 19));
    light_drawn(&t, 19);
    CHECK_EQ(t.run, 1);
    // after a load: targets new then are kept for their first 16 steps, then left out
    LightTarget n = drawn(500, 515);
    CHECK(!light_steady(&n, 515));
    CHECK(light_steady(&n, 516));
    // steps, not time: a pause of the game (no step) changes nothing, the run goes on at the next step
    LightTarget p = drawn(1, 20);
    CHECK(light_steady(&p, 21));
    // step 0 (a capture's job, steps not known) is never counted
    LightTarget z = {0};
    light_drawn(&z, 0);
    CHECK_EQ(z.drawn, 0);
    CHECK_EQ(light_run_before(&z, 0), 0);
    // a picture the window showed is never "every step": its draws are the window's (left out by light_leave_draw)
    LightTarget w = drawn(1, 40);
    w.shown = 1;
    CHECK(!light_steady(&w, 41));
}

// ---- light-draws

static void t_draws(Cpu *c) {
    (void)c;
    int mixed = -1;
    LightTarget steady = drawn(1, 40), hud = drawn(40, 40), shown = drawn(1, 40);
    shown.shown = 1;
    // 128x128 targets the game draws every other step only (41 one of them): a run of 1, never "every step"
    LightTarget alt = {0};
    for (uint64_t s = 1; s <= 41; s += 2) light_drawn(&alt, s);
    CHECK_EQ(alt.run, 1);
    light_drawn(&steady, 41);
    light_drawn(&hud, 41);
    light_drawn(&shown, 41);
    const LightTarget *only_steady[] = {&steady}, *only_hud[] = {&hud}, *both[] = {&steady, &hud},
                      *hud_and_shown[] = {&hud, &shown}, *only_shown[] = {&shown}, *only_alt[] = {&alt};
    CHECK_EQ(light_leave_draw(only_steady, 1, 41, 0, &mixed), 1);   // the next picture draws it again
    CHECK_EQ(mixed, 0);
    CHECK_EQ(light_leave_draw(only_hud, 1, 41, 0, &mixed), 0);   // the score digits: drawn once, kept
    CHECK_EQ(light_leave_draw(only_alt, 1, 41, 0, &mixed), 0);   // the every-other-step job: kept
    CHECK_EQ(light_leave_draw(hud_and_shown, 2, 41, 0, &mixed), 0);   // the window's picture does not count
    CHECK_EQ(light_leave_draw(only_shown, 1, 41, 0, &mixed), 1);   // into the window's picture alone: left out
    CHECK_EQ(light_leave_draw(both, 2, 41, 0, &mixed), 0);   // both kinds: runs for the occasional one, counted
    CHECK_EQ(mixed, 1);
    CHECK_EQ(light_leave_draw(only_hud, 1, 41, 0, &mixed), 0);
    CHECK_EQ(mixed, 0);
    CHECK_EQ(light_leave_draw(NULL, 0, 41, 0, &mixed), 1);   // no target: left out
    // a program that writes storage, or one not known yet: runs whatever its targets
    CHECK_EQ(light_leave_draw(only_steady, 1, 41, 1, &mixed), 0);
    CHECK_EQ(light_leave_draw(only_steady, 1, 41, -1, &mixed), 0);
    // clears: left out for targets drawn every step and the window's pictures; kept for the others
    LightTarget next = drawn(1, 40);   // job 3's clears come before the step's draws into the target
    CHECK(light_leave_clear(&next, 41));
    CHECK(light_leave_clear(&shown, 41));
    CHECK(!light_leave_clear(&hud, 41));
    CHECK(!light_leave_clear(&alt, 41));
    CHECK(!light_leave_clear(NULL, 41));
    // Back from the settings menu, over which the game drew only into the first target: until the others have their 16
    // steps, half the scene's draws would be left out and half run. Not for a one-shot target or an every-other-step
    // one, which would keep the steps whole for good.
    LightTarget back = drawn(38, 41);
    const LightTarget *scene[] = {&steady, &back}, *with_alt[] = {&steady, &alt}, *window[] = {&shown, &back};
    CHECK_EQ(light_settling(scene, 2, 41), 1);
    CHECK_EQ(light_settling(scene + 1, 1, 41), 0);   // all of them new: nothing is left out
    CHECK_EQ(light_settling(only_steady, 1, 41), 0);
    CHECK_EQ(light_settling(with_alt, 2, 41), 0);
    CHECK_EQ(light_settling(window, 2, 41), 0);
    back = drawn(25, 41);
    CHECK_EQ(light_settling(scene, 2, 41), 0);   // its 16 steps are over
}

// ---- light-dispatch

static void t_dispatch(Cpu *c) {
    (void)c;
    // a target drawn every step: its draws in this step are (or will be) left out, so a dispatch reading it is stale
    LightTarget depth = drawn(1, 40);
    CHECK(light_frozen(&depth, 41));
    // an occasional target whose draws the step kept: not stale (the prototype's flaw took any target drawn in this
    // step or the one before as stale)
    LightTarget hud = drawn(40, 41);
    light_wrote(&hud, 41);
    CHECK(!light_frozen(&hud, 41));
    // a write left out (a draw into a target drawn every step, a clear, a dispatch's output): stale until a later
    // write runs
    LightTarget out = {0};
    light_wrote(&out, 39);
    light_left(&out, 41);
    CHECK(light_frozen(&out, 41));
    CHECK(light_frozen(&out, 45));   // never written since
    light_wrote(&out, 41);   // a later write of the same step runs: partial, still stale
    CHECK(light_frozen(&out, 41));
    light_wrote(&out, 42);   // the next picture's step writes it whole
    CHECK(!light_frozen(&out, 42));
    // a texture nobody wrote yet, and no texture at all
    LightTarget none = {0};
    CHECK(!light_frozen(&none, 41));
    CHECK(!light_frozen(NULL, 41));
    // a target the game stopped drawing, whose last draws ran: what it holds is what the whole replay left in it
    LightTarget old = drawn(1, 30);
    light_wrote(&old, 30);
    CHECK(!light_frozen(&old, 41));
}

// ---- light-scope

static const char *no_env(void *ctx, const char *name) {
    (void)ctx, (void)name;
    return NULL;
}

static void t_scope(Cpu *c) {
    (void)c;
    char *argv[] = {"mtf-recomp"}, why[256];
    CfgSources src = {1, argv, ".", no_env, NULL, NULL, NULL};
    CfgStore *s = cfg_store_new(&CFG_TABLE, &src), *was = cfg_main_swap(s);
    step_settings_watch();
    CHECK_EQ(cfg_menu_set(s, cfg_menu_row(s, "frame-rate-cap"), "30", why, sizeof why), CFG_SET_DONE);
    // a picture every 2nd step: find the step without one
    draw_skip_point();
    if (!draw_skip_now()) draw_skip_point();
    CHECK_EQ(draw_skip_now(), 1);
    draw_skip_point();
    CHECK_EQ(draw_skip_now(), 0);
    draw_skip_point();
    CHECK_EQ(draw_skip_now(), 1);
    // the stage load's loop presents inside a step without a picture: the rest of the step is replayed whole
    CHECK_EQ(draw_skip_presented(1), 1);
    CHECK_EQ(draw_skip_now(), 0);
    CHECK_EQ(draw_skip_presented(1), 1);   // its next presents: already ended
    CHECK_EQ(draw_skip_now(), 0);
    // that step showed pictures: the next is the one without, and nothing before it went without one
    draw_skip_point();
    CHECK_EQ(draw_skip_now(), 1);
    CHECK_EQ(draw_skip_unpictured_before(), 0);
    draw_skip_point();
    CHECK_EQ(draw_skip_now(), 0);
    // a step with a picture after one without: its first present follows that step, its next ones follow a picture
    CHECK_EQ(draw_skip_unpictured_before(), 1);
    draw_skip_presented(1);
    CHECK_EQ(draw_skip_unpictured_before(), 1);
    draw_skip_presented(1);
    CHECK_EQ(draw_skip_unpictured_before(), 0);
    // The high caps are live settings, including the highest one and the common 165 Hz display.
    CHECK_EQ(cfg_menu_set(s, cfg_menu_row(s, "frame-rate-cap"), "165", why, sizeof why), CFG_SET_DONE);
    CHECK_EQ(step_settings_cap(), 165);
    CHECK_EQ(cfg_menu_set(s, cfg_menu_row(s, "frame-rate-cap"), "240", why, sizeof why), CFG_SET_DONE);
    CHECK_EQ(step_settings_cap(), 240);
    // With V-Sync the match runs no faster than the display shows, in whole pictures; 0: no limit.
    step_settings_display(164550);
    CHECK_EQ(step_settings_cap(), 164);
    step_settings_display(50000);
    CHECK_EQ(step_settings_cap(), 60);
    step_settings_display(0);
    CHECK_EQ(step_settings_cap(), 240);
    // Frame generation leaves its pictures refreshes: a whole part of the display's rate, never under 60.
    CHECK_EQ(step_settings_share(164550, 2), 82);
    CHECK_EQ(step_settings_share(164550, 4), 82);   // three do not fit at 60: the two that do
    CHECK_EQ(step_settings_share(240000, 3), 80);
    CHECK_EQ(step_settings_share(240000, 4), 60);
    CHECK_EQ(step_settings_share(119880, 2), 60);
    CHECK_EQ(step_settings_share(100000, 4), 0);    // no room at 60: the game keeps its own rate
    CHECK_EQ(step_settings_share(0, 4), 0);
    CHECK_EQ(step_settings_share(240000, 0), 0);
    step_settings_framegen(164550, 2);
    CHECK_EQ(step_settings_cap(), 82);
    step_settings_framegen(164550, 0);
    CHECK_EQ(step_settings_cap(), 240);
    // background-30: a cap of 30 while a window is open without the focus, nothing else
    CHECK_EQ(cfg_menu_set(s, cfg_menu_row(s, "background-30"), "1", why, sizeof why), CFG_SET_DONE);
    CHECK_EQ(step_settings_cap(), 240);   // no window here
    CHECK_EQ(cfg_menu_set(s, cfg_menu_row(s, "background-30"), "0", why, sizeof why), CFG_SET_DONE);
    CHECK_EQ(step_settings_away(165, 1, 1, 0), 30);
    CHECK_EQ(step_settings_away(165, 1, 1, 1), 165);
    CHECK_EQ(step_settings_away(165, 0, 1, 0), 165);
    CHECK_EQ(step_settings_away(165, 1, 0, 0), 165);
    CHECK_EQ(step_settings_limited(30, 25), 30);
    CHECK_EQ(step_settings_limited(120, 164), 120);
    CHECK_EQ(cfg_menu_set(s, cfg_menu_row(s, "frame-rate-cap"), "241", why, sizeof why), CFG_SET_BAD_VALUE);
    // a cap the menu does not list: refused by the menu; set past it (the command line, an environment variable, the
    // diagnostic's flip) it warns and reads as the default, 60: every step a picture
    CHECK_EQ(cfg_menu_set(s, cfg_menu_row(s, "frame-rate-cap"), "75", why, sizeof why), CFG_SET_BAD_VALUE);
    cfg_set("frame-rate-cap", "75", "test");
    for (int i = 0; i < 4; i++) {
        draw_skip_point();
        CHECK_EQ(draw_skip_now(), 0);
    }
    // a step without a picture again at 30, then back at 60 through the menu: every step a picture
    CHECK_EQ(cfg_menu_set(s, cfg_menu_row(s, "frame-rate-cap"), "30", why, sizeof why), CFG_SET_DONE);
    draw_skip_point();
    if (!draw_skip_now()) draw_skip_point();
    CHECK_EQ(draw_skip_now(), 1);
    CHECK_EQ(cfg_menu_set(s, cfg_menu_row(s, "frame-rate-cap"), "60", why, sizeof why), CFG_SET_DONE);
    for (int i = 0; i < 4; i++) {
        draw_skip_point();
        CHECK_EQ(draw_skip_now(), 0);
    }
    cfg_main_swap(was);   // the test's store is kept: a module may still hold one of its strings
}

const SelfTest st_light[] = {
    {"light-window", NULL, t_window},
    {"light-draws", NULL, t_draws},
    {"light-dispatch", NULL, t_dispatch},
    {"light-scope", NULL, t_scope},
    {NULL, NULL, NULL},
};
