// The no-game build (tools/build/build.py --no-game): no generated code, only --selftest runs.
// doc: docs/dev/reference/loader.md#the-game-glue
#include "game.h"

uint8_t rt_patch_on[1];

const GameGlue *game_glue(void) { return 0; }
