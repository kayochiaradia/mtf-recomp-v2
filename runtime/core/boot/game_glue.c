// The generated code's tables, gathered for the boot: built only with a game's generated code (layout.h of
// build/generated/<version>, and game_lifted.h, which tools/build/link_game.py writes from layout.json: the modules
// with a function table, as X(name, NAME)). Linked beside the runtime library, never in it, and shipped in the runtime
// kit with the headers it includes (build.md#the-runtime-kit). doc: docs/dev/reference/loader.md#the-game-glue
#include "game.h"
#include "game_lifted.h"
#include "layout.h"
#include "patches.h"

uint8_t rt_patch_on[RT_PATCH_COUNT + 1];   // recomp/gen.py's patch switches; none are defined for 1.1.1

#define DECL(m, M)                                                                                                     \
    extern const uint64_t m##_fn_addrs[];                                                                           \
    extern const GuestFn m##_fn_ptrs[];                                                                             \
    extern const uint64_t m##_fn_count;
MOD_LIFTED(DECL)

#define ROW(m, M) {#m, MOD_##M##_BASE, MOD_##M##_SIZE, 0, 0, 0},
static RtModule mods[] = {MOD_LIST(ROW)};
#define NRO(m, M) MOD_##M##_IS_NRO,
static const int is_nro[] = {MOD_LIST(NRO)};

#define SHA(m, M, h)                                                                                                   \
    for (int k = 0; k < MOD_COUNT; k++)                                                                             \
        if (mods[k].base == MOD_##M##_BASE) nro_sha[k] = h;
static const char *nro_sha[MOD_COUNT];

#define FILL(m, M)                                                                                                     \
    for (int k = 0; k < MOD_COUNT; k++)                                                                             \
        if (mods[k].base == MOD_##M##_BASE) {                                                                       \
            mods[k].addrs = m##_fn_addrs;                                                                           \
            mods[k].fns = m##_fn_ptrs;                                                                              \
            mods[k].count = m##_fn_count;                                                                           \
        }

const GameGlue *game_glue(void) {
    static GameGlue g;
    if (!g.version) {
        MOD_LIFTED(FILL)
        NRO_LIFTED(SHA)
        g = (GameGlue){GAME_VERSION, mods, is_nro, nro_sha, MOD_COUNT, mods[0].base, 0, GAME_MATCH_STEP_SITES};
        for (int k = 0; k < MOD_COUNT; k++) {
            if (mods[k].base < g.lo) g.lo = mods[k].base;
            if (mods[k].base + mods[k].size > g.hi) g.hi = mods[k].base + mods[k].size;
        }
    }
    return &g;
}
