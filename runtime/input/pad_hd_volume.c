// When to look for a wired DualSense's audio output and hold its volume (see pad_hd_volume.h).
// doc: docs/dev/reference/input.md#a-wired-dualsenses-volume
//
// State: the gamepads thread's alone. Looking costs a walk over the PC's audio outputs, so it is done each second and
// only until there is one for each wired DualSense played; then one read of each every 2 s says whether they are still
// there (the cable, a driver restart). Which output is which controller's is not asked: every one found is held, until
// the last controller is let go.
#include "pad_hd_volume.h"

#include "base/log.h"

#define LOOK_NS 1000000000ull
#define CHECK_NS 2000000000ull
#define TRIES 30   // Windows shows the output up to some seconds after the controller; past this it has none

static const HdVolume PLATFORM = {plat_haptics_hold, plat_haptics_held, plat_haptics_release};
static struct {
    const HdVolume *v;
    int wanted;          // the wired DualSenses played
    int held, tries;     // the outputs held; the looks since the last change
    int own;             // 1: one of them is the player's own output, left alone
    uint64_t next_ns;
} g;

static void look_again(void) { g.tries = 0, g.next_ns = 0; }

void pad_hd_volume_start(const HdVolume *v) {
    if (!g.wanted++) g.v = v ? v : &PLATFORM, g.held = g.own = 0;
    look_again();
}

void pad_hd_volume_pump(uint64_t now_ns) {
    if (!g.wanted || now_ns < g.next_ns) return;
    g.next_ns = now_ns + CHECK_NS;
    int held = g.v->held();
    if (held < g.held) look_again(), g.own = 0;   // one is gone: looked for again now
    g.held = held;
    if (held + g.own >= g.wanted || g.tries >= TRIES) return;
    char said[64] = "";
    PlatHaptics r = g.v->hold(said, sizeof said);
    g.next_ns = now_ns + LOOK_NS;
    if (r == PLAT_HAPTICS_HELD) {
        g.held = g.v->held();
        rt_log("input: the DualSense's Windows volume raised %s to 100%% for HD rumble by cable; put back when it is "
               "let go", said);
    } else if (r == PLAT_HAPTICS_DEFAULT && !g.own) {
        g.own = 1;
        rt_log("input: the DualSense is Windows' default audio output: its volume is the player's and scales HD rumble "
               "too");
    } else if (++g.tries == TRIES) {
        rt_log("input: Windows shows no audio output of %s DualSense: HD rumble by cable may stay silent",
               g.held + g.own ? "one" : "the");
    }
}

int pad_hd_volume_own(void) { return g.wanted && g.own; }

void pad_hd_volume_stop(void) {
    if (!g.wanted || --g.wanted) return;
    if (g.held) g.v->release();
    g.held = 0;
}
