// Self-tests of the driver latency interface (runtime/core/base/latency.c, frame_link.c, vk/vk_latency.c) on a fake
// provider that records every call: the order and ids of the markers for a normal, a skipped, a repeated and a
// paused sequence, a swapchain made again, a mode changed live, what yields when the provider paces, and which
// provider each GPU vendor gets. No GPU and no game. doc: docs/dev/reference/latency.md#how-to-test-it
#include <string.h>

#include "base/frame_link.h"
#include "base/latency.h"
#include "kernel/kernel.h"
#include "selftest.h"
#include "vk/vk_latency.h"

enum { CALLS = 512 };
typedef struct { char kind; int a; uint64_t frame; } Call;   // m mode, s sleep, k marker
static Call calls[CALLS];
static unsigned ncalls;
static int sleep_result = 1, mode_result = 1;

static void note(char kind, int a, uint64_t frame) {
    if (ncalls < CALLS) calls[ncalls++] = (Call){kind, a, frame};
}
static int fake_mode(int on, int boost) { note('m', on | boost << 1, 0); return mode_result; }
static int fake_sleep(uint64_t frame) { note('s', 0, frame); return sleep_result; }
static void fake_mark(LatencyMarker marker, uint64_t frame) { note('k', (int)marker, frame); }

static const LatencyProvider fake = {"Fake", 1, fake_mode, fake_sleep, fake_mark};
static const LatencyProvider fake_no_sleep = {"Fake input", 0, fake_mode, NULL, fake_mark};   // Anti-Lag shaped

static void reset(void) {
    ncalls = 0;
    sleep_result = mode_result = 1;
}

static void shut(void) {
    latency_display_interval(1);
    latency_mode(0, 0);
    latency_bind(&latency_own);
    frame_link_leave();
    reset();
}

// One simulated step the way the game's loop and the recorder drive the hooks: step, pad read, draw, then the
// recorder's render-submit markers and the presenter's present markers for the picture the draw made.
static void play(int draw, int presents) {
    frame_link_step();
    frame_link_input();
    if (!draw) return;
    frame_link_draw();
    FrameLink l = frame_link_context();
    latency_mark(l.latency, LAT_SUBMIT_START, l.frame);
    latency_mark(l.latency, LAT_SUBMIT_END, l.frame);
    for (int i = 0; i < presents; i++) {
        latency_mark(l.latency, LAT_PRESENT_START, l.frame);
        latency_mark(l.latency, LAT_PRESENT_END, l.frame);
    }
}

static int is(unsigned i, char kind, int a, uint64_t frame) {
    return i < ncalls && calls[i].kind == kind && calls[i].a == a && calls[i].frame == frame;
}

static void t_off(Cpu *c) {
    (void)c;
    reset();
    latency_bind(&fake);   // bound, but nobody asked: off drives nothing
    CHECK_EQ(latency_session(), 0);
    CHECK(!latency_requested());
    for (int i = 0; i < 5; i++) play(i != 2, 1);
    CHECK_EQ(ncalls, 0);                   // not a mode call, not a sleep, not a marker
    FrameLink l = frame_link_context();
    CHECK_EQ(l.latency, 0);
    CHECK(!l.paced);
    CHECK(!FRAME_CONTEXT_ON());
    CHECK(!RT_FRAME_LINK_ON());
    CHECK(!FRAME_LINK_ON());
    // the ids are taken at the draw exactly as before: the skipped step costs none
    frame_link_step(); frame_link_draw();
    uint64_t a = frame_link_context().frame;
    frame_link_step();   // skipped
    frame_link_step(); frame_link_draw();
    CHECK_EQ(frame_link_context().frame, a + 1);
    shut();
}

static void t_normal(Cpu *c) {
    (void)c;
    reset();
    latency_mode(1, 0);
    latency_bind(&fake);
    CHECK(latency_session() != 0);
    CHECK(is(0, 'm', 1, 0));
    CHECK(FRAME_CONTEXT_ON());
    CHECK(!FRAME_LINK_ON());   // the diagnostic stays an observer: its own flag is not the driver's
    ncalls = 0;
    play(1, 1);
    FrameLink l = frame_link_context();
    uint64_t f = l.frame;
    CHECK(f != 0);
    CHECK_EQ(l.paced, LAT_DISPLAY_SLOT);
    CHECK(latency_paced(l.latency, l.paced));
    CHECK(RT_FRAME_LINK_ON());   // emitted guest hooks run with the TSV writer off
    CHECK(is(0, 'k', LAT_SIM_START, f));
    CHECK(is(1, 'k', LAT_INPUT, f));
    CHECK(is(2, 'k', LAT_SUBMIT_START, f));
    CHECK(is(3, 'k', LAT_SUBMIT_END, f));
    CHECK(is(4, 'k', LAT_PRESENT_START, f));
    CHECK(is(5, 'k', LAT_PRESENT_END, f));
    CHECK_EQ(ncalls, 6);
    ncalls = 0;
    frame_link_step();
    CHECK(is(0, 'k', LAT_SIM_END, f));
    CHECK(is(1, 'k', LAT_SIM_START, f + 1));
    CHECK_EQ(ncalls, 2);
    frame_link_input();
    frame_link_input();
    CHECK(is(2, 'k', LAT_INPUT, f + 1));
    CHECK_EQ(ncalls, 3);
    shut();
}

static void t_skipped_and_repeated(Cpu *c) {
    (void)c;
    reset();
    latency_mode(1, 0);
    latency_bind(&fake);
    ncalls = 0;
    play(1, 1);
    uint64_t first = frame_link_context().frame;
    play(0, 0);   // a step that draws nothing keeps its id: no later picture reuses it
    frame_link_step(); frame_link_draw();
    uint64_t third = frame_link_context().frame;
    CHECK_EQ(third, first + 2);
    unsigned simstart = 0, present = 0;
    uint64_t last_start = 0;
    int rising = 1;
    for (unsigned i = 0; i < ncalls; i++) {
        if (calls[i].kind == 'k' && calls[i].a == LAT_SIM_START) {
            simstart++;
            rising &= calls[i].frame > last_start;
            last_start = calls[i].frame;
        }
        present += calls[i].kind == 'k' && calls[i].a == LAT_PRESENT_START;
    }
    CHECK_EQ(simstart, 3);   // the skipped step still has its simulation markers
    CHECK_EQ(present, 1);    // and no present
    CHECK(rising);
    // the presenter shows one picture twice (a repeated flip): the id rises on the swapchain only once
    FrameLink l = {.step = 1, .frame = 7, .latency = latency_session()};
    CHECK(vk_latency_fresh(l, 6));
    CHECK(!vk_latency_fresh(l, 7));
    CHECK(!vk_latency_fresh(l, 9));
    l.uncertain = 1;
    CHECK(!vk_latency_fresh(l, 0));
    l = (FrameLink){.step = 1, .frame = 7};   // a picture without a session (made while off)
    CHECK(!vk_latency_fresh(l, 0));
    shut();
}

static void t_swapchain_and_pause(Cpu *c) {
    (void)c;
    reset();
    latency_mode(1, 0);
    latency_bind(&fake);
    play(1, 1);
    FrameLink old = frame_link_context();
    uint64_t session = latency_session();
    ncalls = 0;
    latency_bind(&latency_own);   // the swapchain is made again: the provider is retired first, its mode switched off
    CHECK(is(0, 'm', 0, 0));
    CHECK_EQ(latency_session(), 0);
    CHECK(!latency_mark(old.latency, LAT_PRESENT_START, old.frame));   // a picture of the old session marks nothing
    CHECK(!latency_paced(old.latency, old.paced));                   // and its slot wait is the console's again
    latency_bind(&fake);
    CHECK(latency_session() != 0 && latency_session() != session);   // a new session: stale pictures stay stale
    CHECK(!latency_mark(old.latency, LAT_PRESENT_START, old.frame));
    CHECK(!latency_paced(old.latency, old.paced));
    ncalls = 0;
    // Pause and resume in interval zero: the next step owns the driver sleep.
    latency_display_interval(0);
    play(1, 1);
    CHECK(is(0, 's', 0, old.frame + 1));   // the stale session's SIM_END is dropped
    // a sleep the driver cannot do falls back to the runtime's own pacing, once, with nothing paced
    sleep_result = -1;
    ncalls = 0;
    frame_link_step();
    CHECK_EQ(latency_session(), 0);
    CHECK(latency_provider() == &latency_own);
    CHECK(!frame_link_context().paced);
    ncalls = 0;
    play(1, 1);
    CHECK_EQ(ncalls, 0);
    shut();
}

static void t_live_mode(Cpu *c) {
    (void)c;
    reset();
    latency_bind(&fake);
    ncalls = 0;
    latency_mode(1, 0);
    CHECK(is(0, 'm', 1, 0));
    CHECK(latency_session() != 0);
    latency_mode(1, 1);   // boost while the mode runs: the provider is told, the session goes on
    CHECK(is(1, 'm', 1 | 2, 0));
    ncalls = 0;
    latency_mode(1, 1);   // nothing changed: no call
    CHECK_EQ(ncalls, 0);
    latency_mode(0, 0);
    CHECK(is(0, 'm', 0, 0));
    CHECK_EQ(latency_session(), 0);
    CHECK(!FRAME_CONTEXT_ON());
    ncalls = 0;
    play(1, 1);
    CHECK_EQ(ncalls, 0);   // off again: untouched
    latency_bind(&fake_no_sleep);   // a provider without Boost never gets it
    latency_mode(1, 1);
    CHECK(is(0, 'm', 1, 0));
    ncalls = 0;
    frame_link_step();
    CHECK_EQ(ncalls, 1);   // live enable: SIM_START only
    frame_link_input();
    CHECK_EQ(ncalls, 2);
    CHECK(is(1, 'k', LAT_INPUT, calls[0].frame));
    // a driver that refuses the mode: own pacing, nothing in flight
    latency_mode(0, 0);
    mode_result = 0;
    ncalls = 0;
    latency_mode(1, 0);
    CHECK(latency_provider() == &latency_own);
    CHECK_EQ(latency_session(), 0);
    shut();
}

static void t_one_pacer(Cpu *c) {
    (void)c;
    // Each timed picture owns the display wait before the first read. Untimed steps may sleep at the driver.
    reset();
    latency_mode(1, 0);
    latency_bind(&fake);
    play(1, 1);
    FrameLink l = frame_link_context();
    CHECK_EQ(l.paced, LAT_DISPLAY_SLOT);
    for (unsigned i = 0; i < ncalls; i++) CHECK(calls[i].kind != 's');
    latency_display_interval(0);
    ncalls = 0;
    play(0, 0);   // two logic steps, one picture
    play(1, 1);
    CHECK_EQ(frame_link_context().paced, LAT_DRIVER_WAIT);
    unsigned sleeps = 0;
    for (unsigned i = 0; i < ncalls; i++) sleeps += calls[i].kind == 's';
    CHECK_EQ(sleeps, 2);
    latency_display_interval(1);
    latency_bind(&fake_no_sleep);   // Anti-Lag shaped: its input update is the wait
    play(1, 1);
    l = frame_link_context();
    CHECK_EQ(l.paced, LAT_DRIVER_WAIT);   // its input update paces and the display slot yields: still one pacer
    CHECK(latency_paced(l.latency, l.paced));
    latency_bind(&latency_own);
    play(1, 1);
    l = frame_link_context();
    CHECK(!latency_paced(l.latency, l.paced));   // own pacing: the slot wait stays, as without the feature
    CHECK(!latency_paced(0, 1));
    shut();
}

static void t_pick(Cpu *c) {
    (void)c;
    CHECK_EQ(vk_latency_pick(0x10de, 3, 1, 0), VK_LAT_REFLEX);   // NVIDIA, revision 3, present ids
    CHECK_EQ(vk_latency_pick(0x10de, 2, 1, 0), VK_LAT_OWN);      // an older Reflex revision lacks explicit ids
    CHECK_EQ(vk_latency_pick(0x10de, 0, 1, 0), VK_LAT_OWN);      // the extension absent
    CHECK_EQ(vk_latency_pick(0x10de, 3, 0, 0), VK_LAT_OWN);      // no present ids or no surface query
    CHECK_EQ(vk_latency_pick(0x1002, 0, 0, 1), VK_LAT_ANTI);     // AMD with the device feature
    CHECK_EQ(vk_latency_pick(0x1002, 0, 0, 0), VK_LAT_OWN);      // AMD without it
    CHECK_EQ(vk_latency_pick(0x8086, 3, 1, 1), VK_LAT_OWN);      // Intel: no provider, whatever the flags say
    CHECK_EQ(vk_latency_pick(0x10de, 0, 0, 1), VK_LAT_OWN);      // a feature of another vendor is no use
}

const SelfTest st_latency[] = {
    {"latency-off", NULL, t_off},
    {"latency-markers", NULL, t_normal},
    {"latency-skipped-repeated", NULL, t_skipped_and_repeated},
    {"latency-swapchain-pause", NULL, t_swapchain_and_pause},
    {"latency-live-mode", NULL, t_live_mode},
    {"latency-one-pacer", NULL, t_one_pacer},
    {"latency-capability", NULL, t_pick},
    {NULL, NULL, NULL},
};
