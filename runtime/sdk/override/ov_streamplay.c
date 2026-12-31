// nn::streamplay, GameShare's streaming of the picture to consoles nearby: answered as not available, overridden by
// name. doc: docs/dev/reference/services.md#gameshare
//
// What the console does: CreateIndividualDisplays makes a virtual display for each guest (a second display service) and
// Initialize starts the video encoder and the local radio's stream. What we do: nothing of that exists here, and the
// SDK's own code ended the program at its first system call (exit 74 or 79). The game makes its windows before it asks
// Initialize, and closes GameShare with the error viewer when that answers an error, so the displays are handles the
// game only passes back and Initialize answers one, which applet_error.c shows as a text.
#include "overrides.h"

#include "abi.h"
#include "base/log.h"
#include "base/result.h"
#include "dispatch.h"

#define GUESTS 3

typedef struct { uint32_t magic, guest; } GuestWindow;
static GuestWindow g_windows[GUESTS] = {{0x4e574753u, 0}, {0x4e574753u, 1}, {0x4e574753u, 2}};   // "SGWN"

// void nn::streamplay::CreateIndividualDisplays(int count), DestroyIndividualDisplays()
static void create_displays(Cpu *c) { rt_log("streamplay: %d guest displays asked for, none made", (int)arg_x(c, 0)); }
static void destroy_displays(Cpu *c) { (void)c; }

// void *nn::streamplay::GetNativeWindowHandle(GuestId guest)
static void guest_window(Cpu *c) {
    uint32_t guest = (uint8_t)arg_x(c, 0);
    if (guest >= GUESTS) rt_fatal("nn::streamplay::GetNativeWindowHandle: guest %u", guest);
    ret_x(c, (uint64_t)(uintptr_t)&g_windows[guest]);
}

// size_t nn::streamplay::GetRequiredMemorySize(StreamPlayType, StreamingMode, int guests): one page, which the game
// allocates, gives to Initialize and frees again.
static void required_memory(Cpu *c) { ret_x(c, 0x1000); }

// nn::Result nn::streamplay::Initialize(StreamPlayType, StreamingMode, void *memory, size_t size)
static void initialize(Cpu *c) {
    rt_say("streamplay: the game asked for GameShare, which this program does not have");
    ret_x(c, STREAMPLAY_UNAVAILABLE);
}

#define WHY "the virtual displays, the video encoder and the radio stream of GameShare do not exist here"
const OvrEntry ov_streamplay_entries[] = {
    {"_ZN2nn10streamplay24CreateIndividualDisplaysEi", create_displays, WHY, "test_gfx"},
    {"_ZN2nn10streamplay25DestroyIndividualDisplaysEv", destroy_displays, WHY, "test_gfx"},
    {"_ZN2nn10streamplay21GetNativeWindowHandleENS0_7GuestIdE", guest_window, WHY, "test_gfx"},
    {"_ZN2nn10streamplay21GetRequiredMemorySizeENS0_14StreamPlayTypeENS0_13StreamingModeEi", required_memory, WHY,
     "test_gfx"},
    {"_ZN2nn10streamplay10InitializeENS0_14StreamPlayTypeENS0_13StreamingModeEPvm", initialize, WHY, "test_gfx"},
};
const int ov_streamplay_count = (int)(sizeof ov_streamplay_entries / sizeof *ov_streamplay_entries);
