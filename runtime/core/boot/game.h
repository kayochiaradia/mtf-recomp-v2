// The game's generated code as the boot sees it: the version, the module layout and the lifted function tables.
// game_glue.c (built with the generated code) answers it; game_none.c (the no-game build: --selftest only) answers
// NULL. doc: docs/dev/reference/loader.md#the-game-glue
#pragma once
#include <stdint.h>

#include "dispatch.h"

typedef struct {
    const char *version;          // "1.1.1": the folder under build/game and build/generated
    const RtModule *mods;         // every layout slot in load order; an NRO slot has no functions yet
    const int *is_nro;
    const char *const *nro_sha;   // per slot: SHA-256 (hex) of the NRO lifted into it, or NULL
    int nmods;
    uint64_t lo, hi;              // the window the slots fill (memory/mem.h mem_init)
    int match_step_sites;         // the generated code's calls at the end of a match's step (0: this version has none)
} GameGlue;

const GameGlue *game_glue(void);
