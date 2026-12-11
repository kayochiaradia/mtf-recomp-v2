// The NVN driver probe (mtf-recomp --nvn-probe): the driver's procedure table and its device answers, made by
// running the game's own lifted driver code, without the tables the front end needs to start.
// doc: docs/dev/reference/nvn-objects.md#the-probe
#pragma once

#include "boot/game.h"

// Boots the game's modules without the NVN front end (its tables are what this makes), runs the probe on the main
// guest thread and writes procs.tsv and devinfo.tsv into out_dir. Never returns: exit 0 when both files are written
// and every check holds, else 70 with the reason in the log (a fatal runtime error, build.md#running).
void nvn_probe_main(const GameGlue *g, const char *game_dir, const char *out_dir) __attribute__((noreturn));
