// The SDK's font engine (iType) looks a button icon up in the font every time, so the icons can change while the game
// runs. doc: docs/dev/reference/fonts.md#changed-while-the-game-runs
#include "overrides.h"
#include "boot/boot.h"
#include "dispatch.h"

// iType keeps the glyph of each character it has looked up: a table a font, one place a character (its number times
// 0x41A7, masked), {u16 character, u16 glyph}. Offsets read in map_char (sdk+0x3AB480, SDK of 1.1.1).
enum {
    STATE_FONT_SET = 0x10, STATE_FONTS = 0x20,         // the set in use; its fonts
    SET_COUNT = 0x20, FONT_STRIDE = 0x18,              // u16; bytes a font of the set
    FONT_LOADED = 0x38,                                // 0: not loaded yet
    LOADED_GLYPHS = 0x28, LOADED_MASK = 0x30,          // the table (0: none) and its u16 mask
};
enum { ICON_FIRST = 0xE000, ICON_LAST = 0xE1FF };   // buttons.ttf's icons (docs/dev/reference/fonts.md#button-glyphs)

void font_forget_icon(uint64_t state, uint32_t character) {
    if (character < ICON_FIRST || character > ICON_LAST) return;
    uint64_t set = LD64(state + STATE_FONT_SET), fonts = LD64(state + STATE_FONTS);
    if (!set || !fonts) return;
    for (uint32_t i = 0, n = LD16(set + SET_COUNT); i < n; i++) {
        uint64_t loaded = LD64(LD64(fonts + i * FONT_STRIDE) + FONT_LOADED);
        uint64_t glyphs = loaded ? LD64(loaded + LOADED_GLYPHS) : 0;
        if (!glyphs) continue;
        uint64_t place = glyphs + 4 * (character * 0x41A7u & LD16(loaded + LOADED_MASK));
        if (LD16(place) == character) ST32(place, 0);   // character 0's own place says no glyph too
    }
}

// map_char(FS_STATE *, character, variant): the glyph of a character, on the thread that uses this engine.
static void map_char(Cpu *c) {
    static uint64_t original;   // resolved at first use: the modules' symbol tables exist only after the link step
    uint64_t fn = __atomic_load_n(&original, __ATOMIC_RELAXED);
    if (!fn) {
        fn = boot_symbol("map_char");
        if (!fn) rt_fatal("fonts: the SDK's map_char is missing; check the SDK version");
        __atomic_store_n(&original, fn, __ATOMIC_RELAXED);
    }
    font_forget_icon(c->x[0], (uint32_t)c->x[1]);
    c->pc = fn;
    GuestFn lifted = rt_dispatch_lookup(c->pc);
    if (!lifted) rt_fatal("fonts: map_char missing from the dispatch table");
    lifted(c);
}

const OvrEntry ov_font_entries[] = {
    {"map_char", map_char, "the button icons follow the controller while the game runs", "test_services.c"},
};
const int ov_font_count = sizeof ov_font_entries / sizeof ov_font_entries[0];
