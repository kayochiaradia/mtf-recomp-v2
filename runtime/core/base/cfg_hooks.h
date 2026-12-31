// What a module that owns a player setting gives the settings: an applier called when its setting changes (Observer:
// no module reads a setting every frame to notice a change), its own check of a value, and the facts of this PC the
// menu's rules ask about.
// doc: docs/dev/reference/settings.md#appliers-and-capabilities
#pragma once
#include <stddef.h>

// The facts of this PC a row's visibility, or one of a row's values (CfgChoice.needs), can depend on (cfg_table.toml's
// [[capability]]; the generator checks the two lists agree). Each is answered by a hook its owner module provides; one
// nobody provides counts as absent. A new one
// is a line here, a [[capability]] in cfg_table.toml and its owner's cfg_capability_provide call: never a test of a
// vendor or a device in the middle of the code.
typedef enum {
    CFG_CAP_SEVERAL_GPUS,   // more than one GPU can draw the game (owner: runtime/gfx/vk)
    CFG_CAP_GAMEPAD,        // a gamepad is connected (owner: runtime/input)
    CFG_CAP_HD_RUMBLE,      // RenHDrum's library is up: HD rumble can play (owner: runtime/input)
    CFG_CAP_KEEP_AWAKE,     // this system can keep the display awake (owner: runtime/app/desktop.c)
    CFG_CAP_DESKTOP_WINDOW, // the desktop lets the game size its window: not gamescope (owner: runtime/app/desktop.c)
    CFG_CAP_DLSS,           // DLSS's own probe says it can run here (owner: runtime/gfx/vk, vk_upscale.c)
    CFG_CAP_FSR,            // FSR's own probe says it can run here (owner: runtime/gfx/vk, vk_upscale.c)
    CFG_CAP_XESS,           // optional Intel XeSS-SR Vulkan runtime
    CFG_CAP_UPSCALE_AUTO,   // the GPU maker's temporal engine is ready
    CFG_CAP_SEVERAL_DISPLAYS,   // more than one monitor is on (runtime/gfx/vk, vk_display_choice.c)
    CFG_CAP_DISPLAY_MODES,  // full screen can change the monitor's mode: Windows (the same)
    CFG_CAP_REFLEX_BOOST,   // Reflex available on the current swapchain
    CFG_CAP_DLSS5,          // NGX offers the player's neural rendering model (owner: runtime/gfx/vk, vk_neural.c)
    CFG_CAP_HIT_VIBRATION,  // the generated code tells of a match's steps (owner: runtime/input, hit_vibration.c)
    CFG_CAP_DUALSENSE,      // RenHDrum plays a DualSense now (owner: runtime/input, hit_triggers.c)
    CFG_CAP_COUNT
} CfgCapability;
extern const char *const CFG_CAPABILITY_NAMES[CFG_CAP_COUNT];   // the table's names, in this order (cfg_table.c)

// Lists of values only this PC knows, offered after a row's own choices (cfg_table.toml's [[list]]).
typedef enum {
    CFG_LIST_GPUS,          // the GPUs that can draw the game: value their number, name the device's (runtime/gfx/vk)
    CFG_LIST_CONTROLLERS,   // the controllers connected: value their identity, name the device's (runtime/input)
    CFG_LIST_WINDOW_SIZE_NOW, // the window's size when it is none of the row's (a drag's): "WxH" (runtime/gfx/vk)
    CFG_LIST_DISPLAYS,      // the monitors on: value and name the maker's name (runtime/gfx/vk, vk_display_choice.c)
    CFG_LIST_DISPLAY_MODES, // the modes of the monitor the game is on: "WxH@Hz" (the same)
    CFG_LIST_COUNT
} CfgList;

// Called with the new value when the setting's value for this run changes (the menu, restore defaults), on the
// changing thread, with no settings lock held; never for a set that leaves the value as it was.
typedef void (*CfgApplier)(void *ctx, const char *key, const char *value);
// 1 when this PC has the capability now. Called from the menu's thread; keep it cheap and lock-free or short.
typedef int (*CfgCapabilityFn)(void *ctx);
// Item i of the list: its value and the name to show; 0 past the last one.
typedef int (*CfgListFn)(void *ctx, int i, char *value, size_t vcap, char *name, size_t ncap);

typedef struct CfgStore CfgStore;
// The owner module's own check of a value the menu or the settings file gives, for what the table's rules cannot
// say: the value read the module's way, or against the module's other settings (two players naming one controller,
// which would make the next start refuse to begin). cfg_next gives another setting as the next start will have it.
// 0 refuses, with the reason in why. Called on the changing thread, with no settings lock held.
typedef int (*CfgCheckFn)(void *ctx, const CfgStore *s, const char *key, const char *value, char *why, size_t cap);
const char *cfg_next(const CfgStore *s, const char *key, char *out, size_t cap);   // "" for an unknown key

// On the run's settings (cfg.h). cfg_watch, cfg_check_provide: 1 when registered, 0 (said in the log) for an unknown
// key or a full table. Register before the settings file is read (main.c): its values are checked, and the appliers
// hear of the values it changes.
int cfg_watch(const char *key, CfgApplier fn, void *ctx);
int cfg_check_provide(const char *key, CfgCheckFn fn, void *ctx);
void cfg_capability_provide(CfgCapability cap, CfgCapabilityFn fn, void *ctx);
void cfg_list_provide(CfgList list, CfgListFn fn, void *ctx);
