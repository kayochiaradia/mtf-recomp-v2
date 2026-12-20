// The boot: load and link the ExeFS modules, start the main thread. doc: docs/dev/reference/loader.md#boot-sequence
#pragma once
#include <stdint.h>

#include "game.h"
#include "loader/module.h"

// The caller reserves the guest addresses with mem_init before setting up graphics.
// Creates the process from build/game/<version> (game_dir) and runs it; never returns (the process ends through
// kern_exit_process).
void boot_game(const GameGlue *g, const char *game_dir) __attribute__((noreturn));
// The same process, whose main thread runs entry_fn (a host function registered as entry_name) instead of rtld's
// start: the modules loaded, linked and sealed, the overrides the registrars gave bound, no module initializer run.
// The NVN driver probe runs this way (docs/dev/reference/nvn-objects.md#the-probe). Never returns.
void boot_run(const GameGlue *g, const char *game_dir, const char *entry_name, GuestFn entry_fn)
    __attribute__((noreturn));
int boot_module_count(void);
const Module *boot_module(int i);
const char *boot_symbol_at(uint64_t addr, uint64_t *start);   // the symbol whose function holds addr, or NULL
uint64_t boot_symbol(const char *name);   // a loaded module's defined symbol (mangled name), 0 when none has it

// The NRO slots, for ldr:ro (docs/dev/reference/nro-module.md#mapping). boot_nro_slot: the slot whose lifted NRO has
// this SHA-256 (64 hex digits), or -1; *lifted is the SHA-256 of the first NRO this build lifted (NULL: none, so ldr:ro
// captures the NRO instead). boot_map_nro: moves the NRO and its .bss buffer into the slot, adds it to the loaded
// modules and its lifted functions to the dispatch table; returns the slot's address, 0 on failure (logged).
int boot_nro_slot(const char *sha, const char **lifted);
uint64_t boot_map_nro(int slot, uint64_t nro, uint64_t nro_size, uint64_t bss, uint64_t bss_size);
