// The runtime's options. doc: docs/dev/reference/build.md#options
// One row per option. Precedence, highest first: command line, environment, default (ARCHITECTURE.md section 7; the
// ini file and device profiles come with the settings table of a later phase). A bad value warns and keeps the
// default: it never changes meaning silently.
#include "cfg.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "log.h"

typedef enum { CFG_INT, CFG_BOOL, CFG_STR } CfgType;
typedef struct {
    const char *key, *env;
    CfgType type;
    const char *def;          // for CFG_STR a default starting with '@' is relative to the project folder
    long long min, max;
    const char *help;
} CfgRow;

static const CfgRow ROWS[] = {
    {"timeout", "MTF_TIMEOUT", CFG_INT, "30", 1, 86400,
     "seconds before the watchdog ends the run (exit code 3), with each guest thread's state in the log"},
    {"log-dir", "MTF_LOG_DIR", CFG_STR, "@build/logs", 0, 0, "folder of the run's log"},
    {"game-dir", "MTF_GAME_DIR", CFG_STR, "@build/game/1.1.1", 0, 0,
     "the prepared game folder: exefs/, romfs/ (tools/prepare), nro/ (written here)"},
    {"save-dir", "MTF_SAVE_DIR", CFG_STR, "@build/save", 0, 0,
     "the console's own storage: the user account (account/) and the game's save data (saves.md)"},
    {"language", "MTF_LANGUAGE", CFG_STR, "auto", 0, 0,
     "the console's system language: a LanguageCode (en-US, pt-BR, ja...) or auto, the computer's (services.md)"},
    {"trace-svc", "MTF_TRACE_SVC", CFG_BOOL, "0", 0, 1, "log every SVC with its arguments and result"},
    {"trace-ipc", "MTF_TRACE_IPC", CFG_BOOL, "0", 0, 1,
     "log every IPC request, RomFS reads with their offset and size (the first of each service and command is always "
     "logged; tools/survey/cra.py reads names the files read)"},
    {"fnprof", "MTF_FNPROF", CFG_BOOL, "0", 0, 1,
     "record every guest function entered, in first-entry order with counts (build/logs/<run>-calls.tsv)"},
    {"ipc-yield", "MTF_IPC_YIELD", CFG_BOOL, "1", 0, 1,
     "a guest thread waiting for a system service gives its core up, as on the console (threads.md)"},
    {"frames", "MTF_FRAMES", CFG_INT, "0", 0, 100000000,
     "end the run (exit 0) after this many presented frames; 0: no limit (frame-pipeline.md)"},
    {"seconds", "MTF_SECONDS", CFG_INT, "0", 0, 86400,
     "end the run (exit 0) at the first present this many seconds after the start; 0: no limit"},
    {"mem-report", "MTF_MEM_REPORT", CFG_INT, "0", 0, 86400,
     "write the memory account to the log every this many seconds, besides the one at the end of a run; 0: only at "
     "the end (memory-budget.md)"},
    {"mem-scan-pools", "MTF_MEM_SCAN_POOLS", CFG_BOOL, "0", 0, 1,
     "measuring: the memory account also counts the pages of CPU-inaccessible pools that hold data (it reads every "
     "such page at each report; memory-budget.md)"},
    {"hid-batch", "MTF_HID_BATCH", CFG_BOOL, "1", 0, 1,
     "hid writes a sampling round into the game's read-only shared memory as one run (0: each write changes the "
     "pages' protection twice, as before; input.md)"},
    {"gpu", "MTF_GPU", CFG_STR, "null", 0, 0,
     "the graphics back end: null (no GPU; gfx-backend.md) or vulkan (vk-backend.md; docs/user/graphics.md)"},
    {"vk-device", "MTF_VK_DEVICE", CFG_INT, "-1", -1, 63,
     "the GPU to draw with: its number in --vk-devices' list; -1: automatic (a discrete GPU first)"},
    {"vk-mem-trim", "MTF_VK_MEM_TRIM", CFG_BOOL, "1", 0, 1,
     "give Vulkan memory back during a run: empty 64 MiB blocks and upload arena chunks idle for 10 s (0: kept until "
     "the end of the run; vk-memory.md)"},
    {"vk-validation", "MTF_VK_VALIDATION", CFG_BOOL, "0", 0, 1,
     "the Khronos validation layer checks every Vulkan call (slow; the Vulkan SDK or its layer must be installed)"},
    {"window", "MTF_WINDOW", CFG_BOOL, "1", 0, 1, "show the picture in a window (0: drawn off-screen, for screenshots)"},
    {"vsync", "MTF_VSYNC", CFG_BOOL, "1", 0, 1,
     "V-Sync: frames shown at the console's 60 Hz display times, FIFO presents (0: shown as soon as drawn)"},
    {"shots", "MTF_SHOTS", CFG_STR, "", 0, 0,
     "frames to save as PNG in <shot-dir>: \"120,300\", \"100-200\" or \"100-600/100\" (empty: none)"},
    {"shot-dir", "MTF_SHOT_DIR", CFG_STR, "@build/screens", 0, 0, "folder of the screenshots"},
    {"vk-shaders", "MTF_VK_SHADERS", CFG_STR, "@build/sm86/out/shaders;@build/sm86/out/shaders-static", 0, 0,
     "';'-separated folders of translated shaders (<key>.spv and .json), searched in order"},
    {"vk-translate", "MTF_VK_TRANSLATE", CFG_INT, "1", 0, 2,
     "a shader not translated yet: 0 its draws are skipped (logged), 1 translated on a worker (a development PC with "
     "the tools), 2 translated before the draw"},
    {"vk-trace", "MTF_VK_TRACE", CFG_INT, "0", 0, 100000000,
     "log what the Vulkan back end did with each command of this frame and save every texture it used as PNG "
     "(vk-backend.md#the-frame-trace); 0: none"},
    {"vk-serial", "MTF_VK_SERIAL", CFG_BOOL, "0", 0, 1,
     "debugging a lost GPU: each GPU job is waited for after its submission, and one the GPU fails is named with the "
     "programs it drew with (vk-backend.md#a-lost-gpu); slow"},
    {"vk-trace-pixel", "MTF_VK_TRACE_PIXEL", CFG_STR, "", 0, 0,
     "debugging, with --vk-trace: \"x,y[,key]\", x and y fractions (0..1) of each render target; that pixel's colour "
     "(target 0) and depth are logged after every draw of the traced frame, and the uniform banks of the fragment "
     "shaders whose key starts with key (vk-backend.md#the-frame-trace)"},
    {"vk-skip", "MTF_VK_SKIP", CFG_STR, "", 0, 0,
     "debugging: ','-separated shader key prefixes; draws and dispatches using such a shader are not drawn (logged)"},
    {"vk-pools", "MTF_VK_POOLS", CFG_STR, "auto", 0, 0,
     "how the GPU reads the game's memory pools: auto (a device-local mirror on a discrete GPU, in place otherwise; "
     "copies when the driver cannot import host memory), import (in place), mirror, or copy (vk-memory.md#copy-mode)"},
    {"vk-pools-lazy", "MTF_VK_POOLS_LAZY", CFG_BOOL, "1", 0, 1,
     "a pool the CPU cannot access is imported when a command first addresses it as a buffer (0: when it is made, as "
     "before; vk-memory.md#lazy-import)"},
    {"vk-unwritten-inputs", "MTF_VK_UNWRITTEN_INPUTS", CFG_BOOL, "1", 0, 1,
     "a fragment or passthrough geometry input no earlier stage writes reads (0, 0, 0, 1), as on the console (0: "
     "undefined, as before 2026-12-08; vk-pipelines.md#module-variants)"},
    {"vk-occlusion", "MTF_VK_OCCLUSION", CFG_BOOL, "1", 0, 1,
     "samples-passed counts measured with occlusion queries and render conditions evaluated (0: counts written as 0 "
     "and every draw drawn, as before 2026-12-08; vk-backend.md#counters-and-render-conditions)"},
    {"vk-viewport-fix", "MTF_VK_VIEWPORT_FIX", CFG_BOOL, "1", 0, 1,
     "a viewport past the device's limits drawn by the program that fans out by its viewport mask keeps the game's "
     "projection (0: kept inside the limits, the projection changes, as before 2026-12-08; vk-caps.md#viewport-limits)"},
    {"vk-viewport-max", "MTF_VK_VIEWPORT_MAX", CFG_INT, "0", 0, 32768,
     "debugging: the viewport limit taken as this many pixels when the device's is larger, as on devices with 16,384 "
     "(0: the device's; vk-caps.md#viewport-limits)"},
    {"vk-indirect-draws", "MTF_VK_INDIRECT_DRAWS", CFG_BOOL, "1", 0, 1,
     "indirect draws (the stadium's tessellated grass) drawn with the GPU's own arguments (0: not drawn, as before "
     "2026-12-08; vk-backend.md#indirect-draws)"},
    {"vk-cache-dir", "MTF_VK_CACHE_DIR", CFG_STR, "@build/cache", 0, 0, "folder of the Vulkan pipeline cache"},
    {"replay", "MTF_REPLAY", CFG_STR, "", 0, 0,
     "play a capture file through the Vulkan back end, without the game (replay.md); --frames limits it"},
    {"pad-script", "MTF_PAD_SCRIPT", CFG_STR, "", 0, 0,
     "';'-separated scripts, one Pro Controller each, players 1, 2... in order (input.md#pad-scripts); empty: none"},
    {"amiibo-dir", "MTF_AMIIBO_DIR", CFG_STR, "@build/amiibo", 0, 0,
     "the folder of the player's own amiibo dumps (NTAG215, 532, 540 or 572 bytes); nothing is downloaded "
     "(docs/user/amiibo.md)"},
    {"amiibo", "MTF_AMIIBO", CFG_STR, "", 0, 0,
     "an amiibo dump (a path, or a file name inside amiibo-dir) held to the reader at the first search for a tag; "
     "empty: none (docs/user/amiibo.md)"},
    {"keyboard", "MTF_KEYBOARD", CFG_STR, "player1", 0, 0,
     "the keyboard as a controller: player1 (its keys add to player 1's, or are player 1's controller when none is "
     "connected), own (a player of its own) or off (docs/user/controllers.md)"},
    {"keyboard-map", "MTF_KEYBOARD_MAP", CFG_STR, "default", 0, 0,
     "the keyboard's keys: default, or changes as button=key[/key] pairs joined by ',', e.g. \"A=SPACE,B=X\" "
     "(docs/user/controllers.md#the-keyboard)"},
    {"vibration", "MTF_VIBRATION", CFG_BOOL, "1", 0, 1,
     "controllers vibrate when the game asks, as on the console (0: never)"},
    {"gamepads", "MTF_GAMEPADS", CFG_BOOL, "1", 0, 1,
     "the computer's gamepads (through SDL3) as controllers, each a player as it connects (docs/user/controllers.md)"},
    {"face-buttons", "MTF_FACE_BUTTONS", CFG_STR, "label", 0, 0,
     "a gamepad's A, B, X, Y: label (the button printed with that letter; shapes by position) or position (where the "
     "Switch has it) (docs/user/controllers.md#face-buttons)"},
    {"gamepad-mappings", "MTF_GAMEPAD_MAPPINGS", CFG_STR, "", 0, 0,
     "a file of SDL gamepad mappings (gamecontrollerdb.txt lines) adding to or correcting SDL's own "
     "(docs/user/controllers.md#other-gamepads)"},
    {"hd-rumble", "MTF_HD_RUMBLE", CFG_BOOL, "1", 0, 1,
     "HD rumble through RenHDrum on one controller that takes it (docs/user/controllers.md#vibration); 0: plain rumble"},
    {"player1", "MTF_PLAYER1", CFG_STR, "auto", 0, 0,
     "player 1's controller: auto (the order controllers connect, as on the console), keyboard, none, or an identity "
     "--list-controllers prints (docs/user/controllers.md#choosing-who-plays)"},
    {"player2", "MTF_PLAYER2", CFG_STR, "auto", 0, 0, "player 2's controller, as player1"},
    {"player3", "MTF_PLAYER3", CFG_STR, "auto", 0, 0, "player 3's controller, as player1"},
    {"player4", "MTF_PLAYER4", CFG_STR, "auto", 0, 0, "player 4's controller, as player1"},
    {"tv-lines", "MTF_TV_LINES", CFG_INT, "1440", 720, 2160,
     "the docked console's TV output: 720, 1080, 1440 or 2160 lines "
     "(vi.md; what QueryDisplayBufferMaxResolution says)"},
    {"audio", "MTF_AUDIO", CFG_STR, "device", 0, 0,
     "the audio back end: device (the default output device) or null (no sound, the console's timing kept)"},
    {"audio-output", "MTF_AUDIO_OUTPUT", CFG_STR, "auto", 0, 0,
     "speaker layout: auto (the device's), stereo, 5.1 or mono (docs/user/audio.md)"},
    {"audio-capture", "MTF_AUDIO_CAPTURE", CFG_INT, "0", 0, 3600,
     "seconds of the game's mixed audio to write to <capture-dir>/<run>.wav (0: none)"},
    {"shared-font", "MTF_SHARED_FONT", CFG_STR, "", 0, 0,
     "other fonts in place of the project's for the console's built-in fonts: a TrueType or OpenType file for every "
     "type, system (the system's font), or <type>=<file> items joined by ';' (docs/user/fonts.md#options)"},
    {"font-dir", "MTF_FONT_DIR", CFG_STR, "@build/fonts", 0, 0,
     "folder of the project's fonts (tools/fonts/build_fonts.py); fonts/ beside the executable when it has none"},
    {"button-glyphs", "MTF_BUTTON_GLYPHS", CFG_STR, "auto", 0, 0,
     "the buttons drawn on screen: auto (those of player 1's controller), nintendo, xbox, xbox360, playstation, "
     "dualshock3, steam, generic or keyboard (docs/user/fonts.md#button-icons)"},
    {"capture", "MTF_CAPTURE", CFG_INT, "0", 0, 100000,
     "write the graphics work of the first N presented frames to <capture-dir>/<run>.nvncap; 0: off"},
    {"capture-dir", "MTF_CAPTURE_DIR", CFG_STR, "@build/captures", 0, 0, "folder of the graphics captures"},
    {"shader-dump", "MTF_SHADER_DUMP", CFG_BOOL, "1", 0, 1,
     "write each new shader's control section and code to <shader-dir>/<key>.ctl and .code"},
    {"shader-dir", "MTF_SHADER_DIR", CFG_STR, "@build/shaders", 0, 0, "folder of the dumped shaders"},
};
#define NROWS ((int)(sizeof ROWS / sizeof ROWS[0]))

typedef struct { char value[1024]; const char *from; } CfgVal;
static CfgVal vals[NROWS];

static int find(const char *key) {
    for (int i = 0; i < NROWS; i++)
        if (!strcmp(ROWS[i].key, key)) return i;
    return -1;
}

static int valid(const CfgRow *r, const char *v) {
    if (r->type == CFG_STR) return v[0] != 0;
    char *end;
    long long n = strtoll(v, &end, 0);
    return *v && !*end && n >= r->min && n <= r->max;
}

static void set(int i, const char *v, const char *from) {
    if (!valid(&ROWS[i], v)) {
        rt_say("cfg: %s=\"%s\" from %s is not valid (%s); keeping %s", ROWS[i].key, v, from,
               ROWS[i].type == CFG_STR ? "empty" : "out of range or not a number", vals[i].value);
        return;
    }
    snprintf(vals[i].value, sizeof vals[i].value, "%s", v);
    vals[i].from = from;
}

static int key_of(const char *arg) {
    if (strncmp(arg, "--", 2)) return -1;
    char key[64];
    const char *eq = strchr(arg, '=');
    size_t n = eq ? (size_t)(eq - arg - 2) : strlen(arg + 2);
    if (n >= sizeof key) return -1;
    memcpy(key, arg + 2, n);
    key[n] = 0;
    return find(key);
}

int cfg_option_words(const char *arg, const char *next) {
    int i = key_of(arg);
    if (i < 0) return 0;
    if (strchr(arg, '=')) return 1;
    if (ROWS[i].type == CFG_BOOL) return next && (!strcmp(next, "0") || !strcmp(next, "1")) ? 2 : 1;
    return next ? 2 : 1;
}

void cfg_init(int argc, char **argv, const char *root) {
    for (int i = 0; i < NROWS; i++) {
        const char *d = ROWS[i].def;
        if (d[0] == '@') snprintf(vals[i].value, sizeof vals[i].value, "%s/%s", root, d + 1);
        else snprintf(vals[i].value, sizeof vals[i].value, "%s", d);
        vals[i].from = "default";
        const char *e = getenv(ROWS[i].env);
        if (e && *e) set(i, e, ROWS[i].env);
    }
    for (int a = 1; a < argc; a++) {
        int i = key_of(argv[a]), words = cfg_option_words(argv[a], a + 1 < argc ? argv[a + 1] : NULL);
        if (i < 0) continue;
        const char *eq = strchr(argv[a], '=');
        if (eq) set(i, eq + 1, "command line");
        else if (words == 2) set(i, argv[++a], "command line");
        else if (ROWS[i].type == CFG_BOOL) set(i, "1", "command line");   // --name alone is 1
    }
}

int cfg_is_option(const char *arg) { return key_of(arg) >= 0; }

static int must(const char *key) {
    int i = find(key);
    if (i < 0) {
        rt_say("cfg: no option named %s (a bug: add its row to cfg.c)", key);
        abort();
    }
    return i;
}

long long cfg_int(const char *key) { return strtoll(vals[must(key)].value, NULL, 0); }
int cfg_bool(const char *key) { return strtoll(vals[must(key)].value, NULL, 0) != 0; }
const char *cfg_str(const char *key) { return vals[must(key)].value; }

void cfg_set(const char *key, const char *value, const char *from) {
    int i = must(key);
    set(i, value, from);
    rt_log("cfg: %s = %s (%s)", key, vals[i].value, vals[i].from);
}

void cfg_log(void) {
    for (int i = 0; i < NROWS; i++) rt_log("cfg: %s = %s (%s)", ROWS[i].key, vals[i].value, vals[i].from);
}

void cfg_print_help(void) {
    for (int i = 0; i < NROWS; i++)
        printf("  --%-10s %-14s default %-20s %s\n", ROWS[i].key, ROWS[i].env, ROWS[i].def, ROWS[i].help);
}
