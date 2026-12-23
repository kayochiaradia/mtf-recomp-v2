// What this PC has (the settings table's capabilities and its graphics cards), saved beside the settings file for the
// launcher's window: it offers DLSS, FSR, XeSS or a second card as the game's own menu does, without a graphics
// driver of its own.
// doc: docs/dev/reference/settings.md#the-facts-file
#pragma once
#include "cfg_store.h"

#define CFG_FACTS_FILE "pc-facts.tsv"   // launcher/core/src/facts.rs FILE (its test reads this line)

// Writes the facts as the hooks give them now into <the settings file's folder>/pc-facts.tsv, unless the file already
// says the same. 1 when the file holds them. Called once the window is open (app/desktop.c): every module has provided
// its hooks and the engines' probes have run.
int cfg_facts_save(CfgStore *s);
